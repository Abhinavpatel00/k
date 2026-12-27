/*
 * mu_platform_android_game.c -- GameActivity prefab backend (preferred on Android).
 *
 * Build on Android NDK with games-activity prefab glue:
 *   #include <game-activity/native_app_glue/android_native_app_glue.h>
 *   link: -landroid -llog -ldl -lm
 *
 * Host builds compile as a harmless stub so syntax checks stay green.
 */
#include "mu_platform_mobile.h"

#if defined(__ANDROID__) && defined(MU_VKM_USE_GAME_ACTIVITY)

#include <android/asset_manager.h>
#include <game-activity/native_app_glue/android_native_app_glue.h>
#include <vulkan/vulkan_android.h>
#include <string.h>

static const char *const kAndroidExts[] = {
    VK_KHR_SURFACE_EXTENSION_NAME,
    VK_KHR_ANDROID_SURFACE_EXTENSION_NAME
};

static void on_app_cmd(struct android_app *app, int32_t cmd)
{
    Platform *p = (Platform *)app->userData;
    if (!p) return;
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        if (app->window) {
            p->width  = (uint32_t)ANativeWindow_getWidth(app->window);
            p->height = (uint32_t)ANativeWindow_getHeight(app->window);
            p->suspended = false;
            p->resumed   = true;
            if (p->ctx && p->ctx->get_instance_proc) {
                PFN_vkCreateAndroidSurfaceKHR create_surf =
                    (PFN_vkCreateAndroidSurfaceKHR)p->ctx->get_instance_proc(
                        p->ctx->instance, "vkCreateAndroidSurfaceKHR");
                VkAndroidSurfaceCreateInfoKHR sci = { 0 };
                sci.sType  = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
                sci.window = app->window;
                VkSurfaceKHR surf = VK_NULL_HANDLE;
                if (create_surf && create_surf(p->ctx->instance, &sci, NULL, &surf) == VK_SUCCESS)
                    swapchain_attach(p->ctx, surf, p->width, p->height);
            }
        }
        break;
    case APP_CMD_TERM_WINDOW:
        p->suspended = true;
        if (p->ctx) {
            VkSurfaceKHR s = p->ctx->surface;
            swapchain_detach(p->ctx);
            if (s != VK_NULL_HANDLE && p->ctx->get_instance_proc) {
                PFN_vkDestroySurfaceKHR destroy_surf =
                    (PFN_vkDestroySurfaceKHR)p->ctx->get_instance_proc(
                        p->ctx->instance, "vkDestroySurfaceKHR");
                if (destroy_surf) destroy_surf(p->ctx->instance, s, NULL);
                p->ctx->surface = VK_NULL_HANDLE;
            }
        }
        break;
    case APP_CMD_SAVE_STATE:
        p->save_state = true;
        break;
    case APP_CMD_DESTROY:
        p->should_close = true;
        break;
    default:
        break;
    }
}

bool init_platform(Platform *p, const PlatformDesc *desc)
{
    if (!p || !desc || !desc->native_app) return false;
    memset(p, 0, sizeof(*p));
    mu_input_init(&p->input);
    struct android_app *app = (struct android_app *)desc->native_app;
    p->native = app;
    p->files_dir = app->activity ? app->activity->internalDataPath : NULL;
    p->suspended = (app->window == NULL);
    app->userData = p;
    app->onAppCmd = on_app_cmd;
    android_app_set_motion_event_filter(app, NULL);
    android_app_set_key_event_filter(app, NULL);
    return true;
}

void shutdown_platform(Platform *p)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
}

bool poll_platform(Platform *p)
{
    if (!p || !p->native) return false;
    p->resized = false;
    p->resumed = false;
    p->save_state = false;
    struct android_app *app = (struct android_app *)p->native;
    int events = 0;
    struct android_poll_source *src = NULL;
    int timeout = p->suspended ? -1 : 0;
    while (ALooper_pollOnce(timeout, NULL, &events, (void **)&src) >= 0) {
        if (src) src->process(app, src);
        if (app->destroyRequested) { p->should_close = true; return false; }
        timeout = 0;
    }
    if (app->window && p->ctx && !p->suspended) {
        uint32_t w = (uint32_t)ANativeWindow_getWidth(app->window);
        uint32_t h = (uint32_t)ANativeWindow_getHeight(app->window);
        if (w != p->width || h != p->height) {
            p->width = w;
            p->height = h;
            p->resized = true;
            swapchain_resize(p->ctx, w, h);
        }
    }
    return !p->should_close;
}

const char *const *platform_instance_extensions(const Platform *p, uint32_t *out_count)
{
    (void)p;
    if (out_count) *out_count = 2u;
    return kAndroidExts;
}

GpuStatus init_ctx_platform(Ctx *c, Platform *p, const CtxDesc *desc)
{
    if (!c || !p) return GPU_ERR_ARGS;
    CtxDesc d = desc ? *desc : (CtxDesc){ 0 };
    uint32_t ec = 0u;
    d.instance_exts = platform_instance_extensions(p, &ec);
    d.instance_ext_count = ec;
    GpuStatus st = init_ctx(c, &d);
    if (st == GPU_OK) p->ctx = c;
    return st;
}

bool platform_asset_read(const Platform *p, const char *path,
                         void **out_data, size_t *out_bytes)
{
    if (!p || !p->native || !path || !out_data || !out_bytes) return false;
    struct android_app *app = (struct android_app *)p->native;
    AAssetManager *mgr = app->activity ? app->activity->assetManager : NULL;
    if (!mgr) return false;
    AAsset *a = AAssetManager_open(mgr, path, AASSET_MODE_BUFFER);
    if (!a) return false;
    off_t sz = AAsset_getLength(a);
    if (sz <= 0) { AAsset_close(a); return false; }
    void *buf = MU_MALLOC((size_t)sz);
    if (!buf) { AAsset_close(a); return false; }
    int got = AAsset_read(a, buf, (size_t)sz);
    AAsset_close(a);
    if (got != sz) { MU_FREE(buf); return false; }
    *out_data = buf;
    *out_bytes = (size_t)sz;
    return true;
}

void platform_asset_free(void *data) { MU_FREE(data); }
const char *platform_files_dir(const Platform *p) { return p ? p->files_dir : NULL; }

#endif /* __ANDROID__ && MU_VKM_USE_GAME_ACTIVITY */
