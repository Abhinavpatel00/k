/*
 * mu_platform_mobile.h -- thin mobile/headless platform seam for mu_vk_mobile.
 *
 * Mirrors desktop/mu_platform.h shape. Swap backend .c TU without changing games:
 *   - mu_platform_android_game.c   (GameActivity prefab; preferred for new apps)
 *   - mu_platform_android_native.c (legacy NativeActivity)
 *   - mu_platform_headless.c       (Linux Vulkan / lavapipe host test backend)
 */
#ifndef MU_PLATFORM_MOBILE_H
#define MU_PLATFORM_MOBILE_H

#include "mu_vk_mobile.h"
#include "mu/mu_input.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PlatformDesc {
    const char *title;
    uint32_t    width;
    uint32_t    height;
    void       *native_app;    /* struct android_app* on Android; NULL on headless */
    const char *files_dir;     /* optional override for writable cache dir */
    const char *asset_root;    /* optional override for headless asset root */
    bool        enable_validation;
} PlatformDesc;

typedef struct Platform {
    void         *native;      /* backend handle (struct android_app* on Android) */
    Ctx          *ctx;         /* bound by init_ctx_platform for lifecycle hooks */
    MuInputState  input;       /* updated every poll_platform */
    const char   *files_dir;   /* writable dir (VkPipelineCache persistence) */
    const char   *asset_root;  /* headless asset search prefix */
    uint32_t      width;
    uint32_t      height;
    bool          should_close;
    bool          resized;     /* cleared on poll_platform */
    bool          suspended;   /* true while surface is detached */
    bool          resumed;     /* edge-triggered on resume */
    bool          save_state;  /* edge-triggered on APP_CMD_SAVE_STATE */
} Platform;

bool      init_platform(Platform *p, const PlatformDesc *desc);
void      shutdown_platform(Platform *p);
bool      poll_platform(Platform *p);

/* Wires instance extensions, validation, optional pipeline cache load, and
 * lifecycle swapchain_attach / swapchain_detach automatically. */
GpuStatus init_ctx_platform(Ctx *c, Platform *p, const CtxDesc *desc);

const char *const *platform_instance_extensions(const Platform *p, uint32_t *out_count);
bool               platform_asset_read(const Platform *p, const char *path,
                                       void **out_data, size_t *out_bytes);
void               platform_asset_free(void *data);
const char        *platform_files_dir(const Platform *p);

#ifdef __cplusplus
}
#endif

#endif /* MU_PLATFORM_MOBILE_H */
