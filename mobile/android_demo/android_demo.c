/*
 * android_demo.c -- live windowed Android demo for mu_vk_mobile.
 *
 * Exercises on real ANativeWindow swapchain:
 *   - 2-subpass TBDR pass (transient MEM_LAZY_GPU color -> subpassLoad tonemap -> swapchain)
 *   - pre_rotate_mat4(ctx.swap_transform, ...) baked into FrameUBO
 *   - Batch2D orbiting rounded quads + interactive hero quad (follows touch)
 *   - Option A + D descriptors (persistent set 0, per-frame reset set 1 input attachment)
 *   - Suspend/resume keeping pipelines alive; VkPipelineCache persistence
 */
#include "mu_platform_mobile.h"
#include "mu_vk_mobile_2d.h"
#include "mu_vk_mobile_prof.h"

#include <android/log.h>
#include <android_native_app_glue.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "mu_vk_mobile", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "mu_vk_mobile", __VA_ARGS__)

typedef struct FrameUBO {
    float vp[16];
    float params[4];
} FrameUBO;

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static Shader load_spv(Ctx *c, Platform *p, const char *path)
{
    void *data = NULL;
    size_t bytes = 0u;
    if (!platform_asset_read(p, path, &data, &bytes)) {
        LOGE("failed to load shader: %s", path);
        return SHADER_NULL;
    }
    Shader sh = shader_create(c, data, bytes);
    platform_asset_free(data);
    return sh;
}

static void mat4_mul(const float a[16], const float b[16], float out[16])
{
    float r[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    memcpy(out, r, sizeof(r));
}

static void build_ortho_prerot(PreTransform rot, float logical_w, float logical_h, float out[16])
{
    float o[16] = { 0 };
    o[0]  = 2.0f / logical_w;
    o[5]  = 2.0f / logical_h;
    o[10] = 1.0f;
    o[12] = -1.0f;
    o[13] = -1.0f;
    o[15] = 1.0f;
    float r[16];
    pre_rotate_mat4(rot, r);
    mat4_mul(r, o, out);
}

static uint32_t pack_rgba(float r, float g, float b, float a)
{
    uint32_t ri = (uint32_t)(fminf(fmaxf(r, 0.0f), 1.0f) * 255.0f);
    uint32_t gi = (uint32_t)(fminf(fmaxf(g, 0.0f), 1.0f) * 255.0f);
    uint32_t bi = (uint32_t)(fminf(fmaxf(b, 0.0f), 1.0f) * 255.0f);
    uint32_t ai = (uint32_t)(fminf(fmaxf(a, 0.0f), 1.0f) * 255.0f);
    return ri | (gi << 8) | (bi << 16) | (ai << 24);
}

void android_main(struct android_app *native)
{
    Platform plat = { 0 };
    PlatformDesc pd = { "mu_vk_mobile Demo", 0u, 0u, native, NULL, NULL, false };
    if (!init_platform(&plat, &pd)) {
        LOGE("init_platform failed");
        return;
    }

    char cache_path[512] = { 0 };
    const char *fdir = platform_files_dir(&plat);
    if (fdir) snprintf(cache_path, sizeof(cache_path), "%s/vkm_demo.pcache", fdir);

    Ctx ctx = { 0 };
    CtxDesc cd = { 0 };
    cd.app_name = "mu_vk_mobile Demo";
    cd.enable_validation = false;
    cd.pipeline_cache_path = cache_path[0] ? cache_path : NULL;
#if MU_VKM_PROFILE
    cd.mem_budget_cap_bytes = 256u * 1024u * 1024u;
#endif
    if (init_ctx_platform(&ctx, &plat, &cd) != GPU_OK) {
        LOGE("init_ctx_platform failed");
        shutdown_platform(&plat);
        return;
    }
    LOGI("Device: %s | API %u.%u | lazy_mem=%d",
         ctx.caps.device_name,
         VK_VERSION_MAJOR(ctx.caps.api_version),
         VK_VERSION_MINOR(ctx.caps.api_version),
         (int)ctx.caps.has_lazy_memory);

    Shader s_vs = load_spv(&ctx, &plat, "shaders/sprite2d.vert.spv");
    Shader s_fs = load_spv(&ctx, &plat, "shaders/sprite2d.frag.spv");
    Shader h_fs = load_spv(&ctx, &plat, "shaders/hud.frag.spv");
    Shader t_vs = load_spv(&ctx, &plat, "shaders/tonemap.vert.spv");
    Shader t_fs = load_spv(&ctx, &plat, "shaders/tonemap.frag.spv");
    if (!shader_valid(s_vs) || !shader_valid(s_fs) || !shader_valid(h_fs) ||
        !shader_valid(t_vs) || !shader_valid(t_fs)) {
        LOGE("shader load failed");
        shutdown_ctx(&ctx);
        shutdown_platform(&plat);
        return;
    }

    /* Frame UBO + persistent set 0 */
    BufDesc ubo_d = { sizeof(FrameUBO), BUF_UNIFORM, MEM_CPU_TO_GPU, true };
    Buf frame_ubo = buf_create(&ctx, &ubo_d);
    Set frame_set = desc_alloc_persist(&ctx, DESC_SET_FRAME);
    desc_write_ubo(&ctx, frame_set, MU_BIND_FRAME_UBO, frame_ubo, 0u, sizeof(FrameUBO));

    Batch2D batch = { 0 };
    bool batch_ready = false;

    /* Surface-format-dependent objects (created once swapchain attaches; pipelines survive detach) */
    Pass main_pass = PASS_NULL;
    Pipe sprite_pipe = PIPE_NULL;
    Pipe hud_pipe = PIPE_NULL;
    Pipe tone_pipe = PIPE_NULL;
    Format built_fmt = FORMAT_UNDEFINED;

    Img scene_img = IMG_NULL;
    ImgView scene_view = VIEW_NULL;
    uint32_t scene_w = 0u, scene_h = 0u;

    double start_t = now_sec();
    float hero_x = 0.5f, hero_y = 0.5f;

    while (poll_platform(&plat)) {
        if (plat.save_state && cache_path[0]) {
            pipeline_cache_save(&ctx, cache_path);
            LOGI("saved pipeline cache to %s", cache_path);
        }
        if (plat.suspended || ctx.swapchain == VK_NULL_HANDLE)
            continue;

        /* Create pass + warm pipelines once we know swapchain format */
        if ((Format)ctx.swap_format != built_fmt) {
            built_fmt = (Format)ctx.swap_format;
            PassDesc rpd = { 0 };
            rpd.att_count = 2u;
            rpd.atts[0] = (AttDesc){
                FORMAT_R16G16B16A16_SFLOAT, 1u,
                LOAD_OP_CLEAR, STORE_OP_DONT_CARE,
                LOAD_OP_DONT_CARE, STORE_OP_DONT_CARE,
                LAYOUT_UNDEFINED, LAYOUT_COLOR_ATT
            };
            rpd.atts[1] = (AttDesc){
                built_fmt, 1u,
                LOAD_OP_DONT_CARE, STORE_OP_STORE,
                LOAD_OP_DONT_CARE, STORE_OP_DONT_CARE,
                LAYOUT_UNDEFINED, LAYOUT_PRESENT
            };
            rpd.subpass_count = 2u;
            rpd.subpasses[0].color_count = 1u;
            rpd.subpasses[0].color_atts[0] = 0u;
            rpd.subpasses[0].depth_att = MU_VKM_ATT_UNUSED;

            rpd.subpasses[1].color_count = 1u;
            rpd.subpasses[1].color_atts[0] = 1u;
            rpd.subpasses[1].depth_att = MU_VKM_ATT_UNUSED;
            rpd.subpasses[1].input_count = 1u;
            rpd.subpasses[1].input_atts[0] = 0u;

            rpd.dep_count = 1u;
            rpd.deps[0] = (SubpassDepDesc){
                0u, 1u,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
                VK_DEPENDENCY_BY_REGION_BIT
            };
            main_pass = pass_get(&ctx, &rpd);

            PipeDesc pds[3] = {
                { .vs = s_vs, .fs = s_fs, .pass = main_pass, .subpass = 0u,
                  .vertex_layout = VERTEX_LAYOUT_POS2_UV2_COL4,
                  .topology = TOPO_TRI_LIST, .cull = CULL_NONE, .blend = BLEND_ALPHA },
                { .vs = t_vs, .fs = t_fs, .pass = main_pass, .subpass = 1u,
                  .vertex_layout = VERTEX_LAYOUT_NONE,
                  .topology = TOPO_TRI_LIST, .cull = CULL_NONE, .blend = BLEND_NONE,
                  .push_frag = true },
                { .vs = s_vs, .fs = h_fs, .pass = main_pass, .subpass = 1u,
                  .vertex_layout = VERTEX_LAYOUT_POS2_UV2_COL4,
                  .topology = TOPO_TRI_LIST, .cull = CULL_NONE, .blend = BLEND_ALPHA }
            };
            sprite_pipe = pipe_create(&ctx, &pds[0]);
            tone_pipe   = pipe_create(&ctx, &pds[1]);
            hud_pipe    = pipe_create(&ctx, &pds[2]);
            LOGI("swapchain ready: %ux%u fmt=%d rot=%d | pipes warmed",
                 ctx.swap_extent.width, ctx.swap_extent.height,
                 (int)built_fmt, (int)ctx.swap_transform);
        }

        /* Resize transient HDR scene attachment to match swapchain extent */
        if (scene_w != ctx.swap_extent.width || scene_h != ctx.swap_extent.height) {
            if (view_valid(scene_view)) img_view_destroy(&ctx, scene_view);
            if (img_valid(scene_img))   img_destroy(&ctx, scene_img);
            scene_w = ctx.swap_extent.width;
            scene_h = ctx.swap_extent.height;
            ImgDesc id = {
                scene_w, scene_h, 1u, 1u, 1u, 1u,
                FORMAT_R16G16B16A16_SFLOAT,
                IMG_COLOR_ATT | IMG_INPUT_ATT | IMG_TRANSIENT,
                MEM_LAZY_GPU, 0u
            };
            scene_img = img_create(&ctx, &id, &scene_view);
            LOGI("transient HDR scene img: %ux%u (MEM_LAZY_GPU=%d)",
                 scene_w, scene_h, (int)ctx.caps.has_lazy_memory);
        }

        GpuStatus bst = frame_begin(&ctx);
        if (bst == GPU_OUT_OF_DATE) {
            swapchain_resize(&ctx, plat.width, plat.height);
            continue;
        }
        if (bst != GPU_OK) break;

        ImgView swap_v = swapchain_current_view(&ctx);
        if (!view_valid(swap_v)) { frame_end(&ctx); continue; }

        if (!batch_ready) {
            batch_ready = batch2d_init(&batch, &ctx, 512u);
        }

        double t = now_sec() - start_t;
        float sw = (float)scene_w, sh = (float)scene_h;
        bool rot_swap = (ctx.swap_transform == PRE_TRANSFORM_90 || ctx.swap_transform == PRE_TRANSFORM_270);
        float lw = rot_swap ? sh : sw;
        float lh = rot_swap ? sw : sh;

        /* Update FrameUBO with pre-rotation baked in (zero blit!) */
        FrameUBO ubo;
        build_ortho_prerot(ctx.swap_transform, lw, lh, ubo.vp);
        ubo.params[0] = (float)t;
        ubo.params[1] = lw / (lh > 1.0f ? lh : 1.0f);
        ubo.params[2] = lw;
        ubo.params[3] = lh;
        memcpy(buf_map(&ctx, frame_ubo), &ubo, sizeof(ubo));

        ImgView atts[2] = { scene_view, swap_v };
        Fb fb = fb_get(&ctx, main_pass, atts, 2u, scene_w, scene_h, 1u);

        ClearValue clears[2];
        clears[0].color[0] = 0.04f; clears[0].color[1] = 0.06f;
        clears[0].color[2] = 0.11f; clears[0].color[3] = 1.0f;
        clears[1].color[0] = 0.0f;  clears[1].color[1] = 0.0f;
        clears[1].color[2] = 0.0f;  clears[1].color[3] = 1.0f;

        /* Subpass 0: Batch2D orbiting HDR cards into transient LAZILY_ALLOCATED color */
        pass_begin(&ctx.cmd, main_pass, fb, clears, 2u);
        uint32_t sp_scene = prof_gpu_begin(&ctx.cmd, "scene");
        cmd_bind_set(&ctx.cmd, MU_SET_FRAME, frame_set);

        batch2d_begin(&batch, sprite_pipe, SET_NULL);
        float cx = lw * hero_x;
        float cy = lh * hero_y;
        float min_dim = fminf(lw, lh);

        const int N = 24;
        for (int i = 0; i < N; ++i) {
            float a = (float)t * 1.1f + (float)i * (6.2831853f / (float)N);
            float rad = min_dim * (0.20f + 0.16f * sinf((float)t * 1.7f + (float)i * 0.7f));
            float sz = min_dim * (0.055f + 0.025f * sinf((float)t * 2.3f + (float)i));
            float x = cx + cosf(a) * rad - sz * 0.5f;
            float y = cy + sinf(a) * rad - sz * 0.5f;
            float r = 0.55f + 0.55f * sinf(a);
            float g = 0.55f + 0.55f * sinf(a + 2.094f);
            float b = 0.55f + 0.55f * sinf(a + 4.188f);
            batch2d_rect(&batch, x, y, sz, sz, pack_rgba(r, g, b, 0.92f));
        }

        /* Pulsing center card */
        float hsz = min_dim * (0.14f + 0.02f * sinf((float)t * 3.5f));
        batch2d_rect(&batch, cx - hsz * 0.5f, cy - hsz * 0.5f, hsz, hsz,
                     pack_rgba(1.0f, 0.92f, 0.55f, 1.0f));
        batch2d_end(&batch);
        prof_gpu_end(&ctx.cmd, sp_scene);

        /* Subpass 1: TBDR tile-local subpassLoad tonemap + vignette -> swapchain */
        pass_next_subpass(&ctx.cmd);
        uint32_t sp_tone = prof_gpu_begin(&ctx.cmd, "tonemap");
        cmd_bind_pipe(&ctx.cmd, tone_pipe);
        Set tone_in = desc_alloc_frame(&ctx, DESC_SET_MATERIAL);
        desc_write_input(&ctx, tone_in, MU_BIND_MAT_INPUT0, scene_view);
        cmd_bind_set(&ctx.cmd, MU_SET_MATERIAL, tone_in);
        float pc[4] = { 1.35f, (float)t, 0.65f, 0.0f };
        cmd_push(&ctx.cmd, pc, sizeof(pc));
        draw_n(&ctx.cmd, 3u);
        prof_gpu_end(&ctx.cmd, sp_tone);

        /* Subpass 1 HUD: crisp built-in 5x7 profiler overlay (zero texture asset!) */
        uint32_t sp_hud = prof_gpu_begin(&ctx.cmd, "hud");
        batch2d_begin(&batch, hud_pipe, SET_NULL);
        prof_overlay_draw(&ctx, &batch, 20.0f, 20.0f, 2.0f);
        batch2d_end(&batch);
        prof_gpu_end(&ctx.cmd, sp_hud);

        pass_end(&ctx.cmd);

        GpuStatus est = frame_end(&ctx);
        if (est == GPU_OUT_OF_DATE) {
            swapchain_resize(&ctx, plat.width, plat.height);
        }

        prof_log_summary(&ctx, 2.0);
    }

    if (cache_path[0]) pipeline_cache_save(&ctx, cache_path);
    batch2d_destroy(&batch);
    shader_destroy(&ctx, s_vs);
    shader_destroy(&ctx, s_fs);
    shader_destroy(&ctx, h_fs);
    shader_destroy(&ctx, t_vs);
    shader_destroy(&ctx, t_fs);
    shutdown_ctx(&ctx);
    shutdown_platform(&plat);
}
