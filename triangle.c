/*
 * triangle.c -- runnable cross-platform triangle example using mu_vk + mu_platform.
 * Build & run: make run
 */

#include "mu_platform.h"

int main(void) {
    Platform plat = {0};
    if (!init_platform(&plat, &(PlatformDesc){
        .title     = "mu_vk triangle",
        .width     = 1280,
        .height    = 720,
        .resizable = true,
    })) {
        return 1;
    }

    /* 1. Setup: sticky error checked once at the end. */
    Ctx ctx = {0};
    init_ctx_platform(&ctx, &plat, &(CtxDesc){
        .app_name          = "mu_vk_triangle",
        .app_version       = 1,
        .enable_validation = true,
    });

    create_swapchain(&ctx, &(SwapchainDesc){
        .width        = plat.width,
        .height       = plat.height,
        .color_format = FORMAT_UNDEFINED,
        .present_mode = PRESENT_MODE_MAILBOX,
    });

    uint64_t vs_bytes = 0, fs_bytes = 0;
    void *vs_spv = NULL, *fs_spv = NULL;
    mu_files_read_all("build/tri.vert.spv", &vs_spv, &vs_bytes);
    mu_files_read_all("build/tri.frag.spv", &fs_spv, &fs_bytes);
    Shader sh = create_shader(&ctx, &(ShaderDesc){
        .vs_spirv      = vs_spv,
        .vs_size_bytes = vs_bytes,
        .fs_spirv      = fs_spv,
        .fs_size_bytes = fs_bytes,
        .debug_name    = "tri_shader",
    });
    MU_FREE(vs_spv);
    MU_FREE(fs_spv);

    Pipeline pipe = create_pipeline(&ctx, &(PipelineDesc){
        .shader           = sh,
        .num_colors       = 1,
        .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format     = FORMAT_UNDEFINED,
        .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name       = "tri_pipe",
    });

    if (ctx.hot.frame_status != STATUS_OK) {
        shutdown_ctx(&ctx);
        shutdown_platform(&plat);
        return 1;
    }

    /* 2. Frame loop. */
    while (poll_platform(&plat)) {
        ImageView view;
        Cmd *cmd = frame_begin(&ctx, &view);
        if (!cmd) {
            if (ctx.hot.frame_status != STATUS_OK || ctx.hot.device_lost) break;
            continue;
        }

        PassDesc pass = {
            .num_colors = 1,
            .colors[0] = {
                .view         = view,
                .load         = LOAD_OP_CLEAR,
                .store        = STORE_OP_STORE,
                .final_layout = LAYOUT_UNDEFINED, /* default: PRESENT_SRC for swapchain */
                .clear        = { 0.1f, 0.1f, 0.12f, 1.0f },
            },
        };
        pass_begin(cmd, &pass);
        cmd_bind_pipeline(cmd, pipe);
        cmd_draw(cmd, 3, 1, 0, 0);
        pass_end(cmd);

        frame_end(&ctx);
    }

    /* 3. Shutdown: auto-reaps pipe, sh, and remaining live handles. */
    shutdown_ctx(&ctx);
    shutdown_platform(&plat);
    return 0;
}
