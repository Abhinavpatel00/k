#include "desktop/mu_platform.h"
#include "desktop/mu_vk.h"
#include <stdio.h>
#include <string.h>

typedef struct Vertex {
    float x, y, pad0, pad1;
    float r, g, b, a;
} Vertex;
typedef struct FrameUbo {
    float offset[2];
    float time;
    float pad;
} FrameUbo;

static float elapsed = 0.0f;
int          main(void) {
    Platform     platform = {0};
    PlatformDesc desc     = {
        .title     = "My First Game",
        .width     = 1280,
        .height    = 720,
        .resizable = true,
    };

    if (!init_platform(&platform, &desc)) {
        fprintf(stderr, "failed to init platform\n");
        return 1;
    }

    Ctx       ctx = {0};
    GpuStatus st  = init_ctx_platform(&ctx, &platform,
                                      &(CtxDesc){
                                          .app_name          = "My First Game",
                                          .app_version       = 1,
                                          .enable_validation = true,
                                      });

    create_swapchain(&ctx, &(SwapchainDesc){
                               .width        = platform.width,
                               .height       = platform.height,
                               .color_format = FORMAT_UNDEFINED,
                               .present_mode = PRESENT_MODE_FIFO,
                           });

    printf("GPU setup OK\n");

    Shader tri_shader = create_shader_slang(&ctx, "shaders/bda_tri.slang");

    Pipeline tri_pipe = create_pipeline(&ctx, &(PipelineDesc){
                                                  .shader           = tri_shader,
                                                  .num_colors       = 1,
                                                  .color_formats[0] = ctx.swapchain.cold.format,
                                                  .depth_format     = FORMAT_UNDEFINED,
                                                  .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
                                                  .debug_name       = "tri_pipeline",
                                              });

    Vertex tri_verts[3] = {
        {-0.5f, -0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f},
        {0.5f, -0.5f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f},
        {0.0f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    };

    Buffer vert_buf = create_buffer(
        &ctx, &(BufferDesc){
                  .size_bytes = sizeof(tri_verts),
                  .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE | BUFFER_USAGE_TRANSFER_DST,
                  .memory     = MEM_DEVICE_LOCAL,
                  .debug_name = "bda_tri_vertices",
              });

    StagingSlice staged;
    staging_alloc(&ctx, sizeof(tri_verts), 0, &staged);
    memcpy(staged.ptr, tri_verts, sizeof(tri_verts));
    buffer_upload_staged(&ctx, vert_buf, 0, staged, NULL);
    printf("device-local map pointer: %p\n", buffer_map(&ctx, vert_buf));
    uint64_t vert_addr = buffer_address(&ctx, vert_buf);
    while (poll_platform(&platform)) {
        /* input and rendering come next */
        ImageView view;
        Cmd      *cmd = frame_begin(&ctx, &view);
        if (!cmd) {
            if (ctx.hot.frame_status != STATUS_OK || ctx.hot.device_lost)
                break;
            continue;
        }
        FrameUbo ubo = {
            .offset = {0.0f, 0.0f},
            .time   = elapsed,
        };
        Slice ubo_slice = {0};
        uniform_push(&ctx, &ubo, sizeof(ubo), &ubo_slice);
        elapsed += 0.016f;
        PassDesc pass = {
            .num_colors = 1,
            .colors[0] =
                {
                    .view         = view,
                    .load         = LOAD_OP_CLEAR,
                    .store        = STORE_OP_STORE,
                    .final_layout = LAYOUT_UNDEFINED, /* default: PRESENT_SRC */
                    .clear        = {0.9f, 0.9f, 0.0f, 0.0f},
                },
        };

        pass_begin(cmd, &pass);
      cmd_bind_frame_uniform(cmd, ubo_slice);
        cmd_bind_pipeline(cmd, tri_pipe);
        cmd_push_constants(cmd, 0u, &vert_addr, sizeof(vert_addr));
        cmd_draw(cmd, 3, 1, 0, 0);
        pass_end(cmd);

        frame_end(&ctx);
    }

    shutdown_platform(&platform);
    return 0;
}
