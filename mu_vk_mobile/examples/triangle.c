/*
 * triangle.c -- Android NativeActivity triangle example for mu_vk_mobile.
 *
 * Build, install & launch on a connected device:
 *   make -C mu_vk_mobile run-android
 */
#include "mu_platform_mobile.h"

#include <android/log.h>
#include <android_native_app_glue.h>
#include <stdio.h>

#define TAG "mu_vk_triangle"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

static Shader load_shader(Ctx *ctx, Platform *plat, const char *path)
{
    void *data = NULL;
    size_t bytes = 0u;
    if (!platform_asset_read(plat, path, &data, &bytes)) {
        LOGE("failed to read asset: %s", path);
        return SHADER_NULL;
    }
    Shader sh = shader_create(ctx, data, bytes);
    platform_asset_free(data);
    if (!shader_valid(sh)) LOGE("failed to create shader: %s", path);
    return sh;
}

void android_main(struct android_app *app)
{
    Platform plat = { 0 };
    PlatformDesc pd = {
        .title           = "mu_vk triangle",
        .native_app      = app,
        .enable_validation = true,
    };
    if (!init_platform(&plat, &pd)) {
        LOGE("init_platform failed");
        return;
    }

    Ctx ctx = { 0 };
    GpuStatus st = init_ctx_platform(&ctx, &plat, &(CtxDesc){
        .app_name          = "mu_vk_triangle",
        .enable_validation = true,
    });
    if (st != GPU_OK) {
        LOGE("init_ctx_platform failed: %d", (int)st);
        shutdown_platform(&plat);
        return;
    }
    LOGI("device: %s | API %u.%u", ctx.caps.device_name,
         VK_VERSION_MAJOR(ctx.caps.api_version),
         VK_VERSION_MINOR(ctx.caps.api_version));

    Shader vs = load_shader(&ctx, &plat, "shaders/triangle.vert.spv");
    Shader fs = load_shader(&ctx, &plat, "shaders/triangle.frag.spv");

    Pass pass = PASS_NULL;
    Pipe pipe = PIPE_NULL;
    Format pipe_format = FORMAT_UNDEFINED;
    uint64_t frames = 0u;

    while (vs.mod && fs.mod && poll_platform(&plat)) {
        if (plat.suspended || ctx.swapchain == VK_NULL_HANDLE) continue;

        /* (Re)build pass/pipeline lazily once the swapchain exists. */
        if (!pipe_valid(pipe) || pipe_format != (Format)ctx.swap_format) {
            if (pipe_valid(pipe)) {
                pipe_destroy(&ctx, pipe);
                pipe = PIPE_NULL;
            }
            PassDesc pass_desc = { 0 };
            pass_desc.att_count = 1u;
            pass_desc.atts[0] = (AttDesc){
                .format        = (Format)ctx.swap_format,
                .samples       = 1u,
                .load_op       = LOAD_OP_CLEAR,
                .store_op      = STORE_OP_STORE,
                .stencil_load  = LOAD_OP_DONT_CARE,
                .stencil_store = STORE_OP_DONT_CARE,
                .initial_layout = LAYOUT_UNDEFINED,
                .final_layout   = LAYOUT_PRESENT,
            };
            pass = pass_get(&ctx, &pass_desc);
            pipe = pipe_create(&ctx, &(PipeDesc){
                .vs            = vs,
                .fs            = fs,
                .pass          = pass,
                .subpass       = 0u,
                .color_count   = 1u,
                .samples       = 1u,
                .vertex_layout = VERTEX_LAYOUT_NONE,
                .topology      = TOPO_TRI_LIST,
                .cull          = CULL_NONE,
                .blend         = BLEND_NONE,
            });
            if (!pass_valid(pass) || !pipe_valid(pipe)) {
                LOGE("pipeline creation failed (format=%d)", (int)ctx.swap_format);
                break;
            }
            pipe_format = (Format)ctx.swap_format;
        }

        st = frame_begin(&ctx);
        if (st == GPU_OUT_OF_DATE) {
            swapchain_resize(&ctx, plat.width, plat.height);
            continue;
        }
        if (st != GPU_OK) {
            LOGE("frame_begin failed: %d", (int)st);
            continue;
        }

        ImgView view = swapchain_current_view(&ctx);
        Fb fb = fb_get(&ctx, pass, &view, 1u,
                       ctx.swap_extent.width, ctx.swap_extent.height, 1u);
        if (!view_valid(view) || !fb_valid(fb)) {
            LOGE("invalid swapchain view/framebuffer");
            frame_end(&ctx);
            continue;
        }

        ClearValue clear = { 0 };
        clear.color[0] = 0.1f;
        clear.color[1] = 0.1f;
        clear.color[2] = 0.12f;
        clear.color[3] = 1.0f;

        pass_begin(&ctx.cmd, pass, fb, &clear, 1u);
        cmd_bind_pipe(&ctx.cmd, pipe);
        draw_n(&ctx.cmd, 3u);
        pass_end(&ctx.cmd);

        st = frame_end(&ctx);
        if (st == GPU_OUT_OF_DATE || st == GPU_SUBOPTIMAL) {
            swapchain_resize(&ctx, plat.width, plat.height);
        } else if (st != GPU_OK) {
            LOGE("frame_end failed: %d", (int)st);
            break;
        }

        ++frames;
        if (frames == 1u || (frames % 300u) == 0u)
            LOGI("frame %llu (%ux%u)", (unsigned long long)frames,
                 ctx.swap_extent.width, ctx.swap_extent.height);
    }

    if (pipe_valid(pipe)) pipe_destroy(&ctx, pipe);
    shader_destroy(&ctx, vs);
    shader_destroy(&ctx, fs);
    shutdown_ctx(&ctx);
    shutdown_platform(&plat);
}
