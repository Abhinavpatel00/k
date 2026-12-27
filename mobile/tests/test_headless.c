/*
 * test_headless.c -- host verification suite for mu_vk_mobile.
 *
 * NOTE: Runs on host Vulkan (typically lavapipe). Host tests verify API,
 * Vulkan 1.1 validation, subpass wiring, caching, and deferred destruction,
 * NOT Android device performance or hardware TBDR behavior.
 */
#include "mu_platform_mobile.h"
#include "mu_vk_mobile_2d.h"
#include "mu_vk_mobile_prof.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        ++g_failures; \
    } \
} while (0)

static Shader load_shader_asset(Ctx *c, Platform *p, const char *path)
{
    void *data = NULL;
    size_t bytes = 0u;
    if (!platform_asset_read(p, path, &data, &bytes)) return SHADER_NULL;
    Shader sh = shader_create(c, data, bytes);
    platform_asset_free(data);
    return sh;
}

int main(void)
{
    const char *test_dir = getenv("MU_VKM_TEST_DIR");
    if (!test_dir) test_dir = "/tmp";
    Platform plat = { 0 };
    PlatformDesc pd = { "mu_vk_mobile_test", 64u, 64u, NULL, test_dir, ".", true };
    CHECK(init_platform(&plat, &pd), "init_platform");

    Ctx ctx = { 0 };
    CtxDesc cd = { 0 };
    cd.app_name = "mu_vk_mobile_test";
    cd.enable_validation = true;
#if MU_VKM_PROFILE
    cd.mem_budget_cap_bytes = 64u * 1024u * 1024u;
    cd.mem_warn_pct = 75u;
    cd.mem_crit_pct = 90u;
#endif
    GpuStatus st = init_ctx_platform(&ctx, &plat, &cd);
    CHECK(st == GPU_OK, "init_ctx_platform");
    if (st != GPU_OK) return 1;

    printf("Device: %s | API %u.%u | lazy_mem=%d | validation=%d\n",
           ctx.caps.device_name,
           VK_VERSION_MAJOR(ctx.caps.api_version),
           VK_VERSION_MINOR(ctx.caps.api_version),
           (int)ctx.caps.has_lazy_memory,
           (int)ctx.caps.has_validation);

    /* 1. Hash-cache hit check (sampler + render pass) */
    SamplerDesc sd = { FILTER_LINEAR, FILTER_LINEAR, FILTER_LINEAR,
                       ADDR_CLAMP, ADDR_CLAMP, ADDR_CLAMP, false, CMP_ALWAYS, 0.0f, 0.0f };
    Sampler s1 = sampler_get(&ctx, &sd);
    Sampler s2 = sampler_get(&ctx, &sd);
    CHECK(sampler_valid(s1) && s1.h == s2.h, "sampler cache hit");

    /* 2-subpass TBDR pass: att 0 = transient color, att 1 = final RGBA8 */
    PassDesc rpd = { 0 };
    rpd.att_count = 2u;
    rpd.atts[0] = (AttDesc){ FORMAT_R8G8B8A8_UNORM, 1u, LOAD_OP_CLEAR, STORE_OP_DONT_CARE,
                             LOAD_OP_DONT_CARE, STORE_OP_DONT_CARE,
                             LAYOUT_UNDEFINED, LAYOUT_COLOR_ATT };
    rpd.atts[1] = (AttDesc){ FORMAT_R8G8B8A8_UNORM, 1u, LOAD_OP_CLEAR, STORE_OP_STORE,
                             LOAD_OP_DONT_CARE, STORE_OP_DONT_CARE,
                             LAYOUT_UNDEFINED, LAYOUT_TRANSFER_SRC };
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

    Pass rp1 = pass_get(&ctx, &rpd);
    Pass rp2 = pass_get(&ctx, &rpd);
    CHECK(pass_valid(rp1) && rp1.h == rp2.h, "pass cache hit");

    /* 2. Images (att 0 transient MEM_LAZY_GPU, att 1 readback) */
    ImgView v_scene = VIEW_NULL, v_out = VIEW_NULL;
    ImgDesc id_scene = { 64u, 64u, 1u, 1u, 1u, 1u, FORMAT_R8G8B8A8_UNORM,
                         IMG_COLOR_ATT | IMG_INPUT_ATT | IMG_TRANSIENT, MEM_LAZY_GPU, 0u };
    Img img_scene = img_create(&ctx, &id_scene, &v_scene);
    ImgDesc id_out = { 64u, 64u, 1u, 1u, 1u, 1u, FORMAT_R8G8B8A8_UNORM,
                       IMG_COLOR_ATT | IMG_SRC, MEM_GPU_ONLY, 0u };
    Img img_out = img_create(&ctx, &id_out, &v_out);
    CHECK(img_valid(img_scene) && view_valid(v_scene), "transient scene img");
    CHECK(img_valid(img_out) && view_valid(v_out), "output img");

    ImgView fb_atts[2] = { v_scene, v_out };
    Fb fb1 = fb_get(&ctx, rp1, fb_atts, 2u, 64u, 64u, 1u);
    Fb fb2 = fb_get(&ctx, rp1, fb_atts, 2u, 64u, 64u, 1u);
    CHECK(fb_valid(fb1) && fb1.h == fb2.h, "fb cache hit");

    /* 3. Shaders & pipe_warm */
    Shader vs0 = load_shader_asset(&ctx, &plat, "mobile/build/tri_subpass.vert.spv");
    Shader fs0 = load_shader_asset(&ctx, &plat, "mobile/build/tri_subpass.frag.spv");
    Shader vs1 = load_shader_asset(&ctx, &plat, "mobile/build/tonemap_subpass.vert.spv");
    Shader fs1 = load_shader_asset(&ctx, &plat, "mobile/build/tonemap_subpass.frag.spv");
    CHECK(shader_valid(vs0) && shader_valid(fs0) && shader_valid(vs1) && shader_valid(fs1), "shaders loaded");

    PipeDesc pdescs[2] = {
        { .vs = vs0, .fs = fs0, .pass = rp1, .subpass = 0u, .vertex_layout = VERTEX_LAYOUT_NONE,
          .topology = TOPO_TRI_LIST, .cull = CULL_NONE, .blend = BLEND_NONE },
        { .vs = vs1, .fs = fs1, .pass = rp1, .subpass = 1u, .vertex_layout = VERTEX_LAYOUT_NONE,
          .topology = TOPO_TRI_LIST, .cull = CULL_NONE, .blend = BLEND_NONE, .push_frag = true }
    };
    Pipe p_scene = pipe_create(&ctx, &pdescs[0]);
    Pipe p_tone  = pipe_create(&ctx, &pdescs[1]);
    CHECK(pipe_valid(p_scene) && pipe_valid(p_tone), "pipes created");
    CHECK(pipe_warm(&ctx, pdescs, 2u) == 2u, "pipe_warm");

    /* 4. Option A frame UBO + persistent set 0 */
    BufDesc ubod = { 64u, BUF_UNIFORM, MEM_CPU_TO_GPU, true };
    Buf frame_ubo = buf_create(&ctx, &ubod);
    float base_col[4] = { 0.4f, 0.2f, 0.5f, 1.0f };
    memcpy(buf_map(&ctx, frame_ubo), base_col, sizeof(base_col));

    Set frame_set = desc_alloc_persist(&ctx, DESC_SET_FRAME);
    CHECK(set_valid(frame_set), "desc_alloc_persist frame");
    desc_write_ubo(&ctx, frame_set, MU_BIND_FRAME_UBO, frame_ubo, 0u, sizeof(base_col));

    /* 5. Render 2-subpass frame with Option D transient desc_alloc_frame */
    CHECK(frame_begin(&ctx) == GPU_OK, "frame_begin");
    VKM_CPU_SCOPE("test_frame") {
        ClearValue clears[2];
        clears[0].color[0] = 0.0f; clears[0].color[1] = 0.0f; clears[0].color[2] = 0.0f; clears[0].color[3] = 1.0f;
        clears[1].color[0] = 0.0f; clears[1].color[1] = 0.0f; clears[1].color[2] = 0.0f; clears[1].color[3] = 1.0f;

        uint32_t sp_scene = prof_gpu_begin(&ctx.cmd, "scene");
        pass_begin(&ctx.cmd, rp1, fb1, clears, 2u);
        cmd_bind_pipe(&ctx.cmd, p_scene);
        cmd_bind_set(&ctx.cmd, MU_SET_FRAME, frame_set);
        draw_n(&ctx.cmd, 3u);
        prof_gpu_end(&ctx.cmd, sp_scene);

        pass_next_subpass(&ctx.cmd);
        uint32_t sp_tone = prof_gpu_begin(&ctx.cmd, "tonemap");
        cmd_bind_pipe(&ctx.cmd, p_tone);
        Set tone_in = desc_alloc_frame(&ctx, DESC_SET_MATERIAL);
        CHECK(set_valid(tone_in), "desc_alloc_frame");
        desc_write_input(&ctx, tone_in, MU_BIND_MAT_INPUT0, v_scene);
        cmd_bind_set(&ctx.cmd, MU_SET_MATERIAL, tone_in);
        float scale[4] = { 2.0f, 2.0f, 1.0f, 1.0f };
        cmd_push(&ctx.cmd, scale, sizeof(scale));
        draw_n(&ctx.cmd, 3u);
        prof_gpu_end(&ctx.cmd, sp_tone);
        pass_end(&ctx.cmd);
    }
    CHECK(frame_end(&ctx) == GPU_OK, "frame_end");

    /* Verify pixel output: (0.4*2, 0.2*2, 0.5*1, 1.0) -> (~204, ~102, ~128, 255) */
    uint8_t pixels[64u * 64u * 4u];
    memset(pixels, 0, sizeof(pixels));
    CHECK(img_readback(&ctx, img_out, pixels, sizeof(pixels)), "img_readback");
    size_t mid = (32u * 64u + 32u) * 4u;
    printf("Center pixel: R=%u G=%u B=%u A=%u (expected ~204, ~102, ~128, 255)\n",
           pixels[mid + 0], pixels[mid + 1], pixels[mid + 2], pixels[mid + 3]);
    CHECK(abs((int)pixels[mid + 0] - 204) <= 3, "R channel");
    CHECK(abs((int)pixels[mid + 1] - 102) <= 3, "G channel");
    CHECK(abs((int)pixels[mid + 2] - 128) <= 3, "B channel");
    CHECK(pixels[mid + 3] == 255, "A channel");

    /* 6. Deferred destroy stress + transient desc pool reset across 10 frames */
    for (int f = 0; f < 10; ++f) {
        CHECK(frame_begin(&ctx) == GPU_OK, "stress frame_begin");
        for (int i = 0; i < 64; ++i) {
            BufDesc td = { 256u, BUF_VERTEX, MEM_GPU_ONLY, false };
            Buf tb = buf_create(&ctx, &td);
            buf_destroy(&ctx, tb);
            Set ts = desc_alloc_frame(&ctx, DESC_SET_MATERIAL);
            CHECK(set_valid(ts), "stress desc_alloc_frame");
        }
        CHECK(frame_end(&ctx) == GPU_OK, "stress frame_end");
    }

    /* 7. VkPipelineCache round-trip + corrupt CRC fallback */
    char cache_path[512];
    snprintf(cache_path, sizeof(cache_path), "%s/mu_vk_mobile_test.pcache", platform_files_dir(&plat));
    CHECK(pipeline_cache_save(&ctx, cache_path) == GPU_OK, "pipeline_cache_save");
    CHECK(pipeline_cache_load(&ctx, cache_path) == GPU_OK, "pipeline_cache_load");

    FILE *fp = fopen(cache_path, "r+b");
    if (fp) {
        fseek(fp, 24, SEEK_SET);
        fputc(0xFF, fp);
        fclose(fp);
        CHECK(pipeline_cache_load(&ctx, cache_path) != GPU_OK, "corrupt cache rejected");
    }

    /* 8. Pre-rotation helper sanity */
    float m[16];
    pre_rotate_mat4(PRE_TRANSFORM_90, m);
    CHECK(fabsf(m[1] - 1.0f) < 1e-5f && fabsf(m[4] + 1.0f) < 1e-5f, "pre_rotate_mat4 90");

    /* 9. Suspend/detach safety keeps pipelines alive */
    swapchain_detach(&ctx);
    CHECK(pipe_valid(p_scene), "pipe survives detach");

#if MU_VKM_PROFILE
    /* 10. Profiler snapshot, CPU alloc stats, log summary, Chrome/Perfetto trace export */
    void *tracked = prof_cpu_alloc(&ctx, 4096u);
    CHECK(tracked != NULL, "prof_cpu_alloc");
    ProfSnapshot ps;
    prof_snapshot(&ctx, &ps);
    CHECK(ps.mem.total_live_bytes > 0u, "mem total_live > 0");
    CHECK(ps.mem.cat_bytes[MEM_CAT_RINGS] > 0u, "mem rings > 0");
    CHECK(ps.mem.cpu_current_bytes >= 4096u, "cpu heap tracked");
    CHECK(ps.mem.pressure == MEM_OK, "mem pressure ok under 64MB cap");
    prof_cpu_free(&ctx, tracked);
    prof_snapshot(&ctx, &ps);
    CHECK(ps.mem.cpu_current_bytes == 0u, "cpu heap freed");
    CHECK(prof_log_summary(&ctx, 0.0), "prof_log_summary");
    char trace_path[512];
    snprintf(trace_path, sizeof(trace_path), "%s/mu_vk_mobile_trace.json", platform_files_dir(&plat));
    CHECK(prof_export_chrome_trace(&ctx, trace_path), "prof_export_chrome_trace");
    printf("Profiler: spans=%u gpu_valid=%d ext_budget=%d lazy_bytes=%llu heap=%llu/%llu thermal=%d\n",
           ps.gpu_span_count, (int)ps.gpu_timestamps_valid, (int)ps.mem.has_ext_budget,
           (unsigned long long)ps.mem.cat_bytes[MEM_CAT_TRANSIENT_LAZY],
           (unsigned long long)ps.mem.heap_usage_bytes,
           (unsigned long long)ps.mem.heap_budget_bytes,
           (int)ps.thermal_status);
#endif

    shader_destroy(&ctx, vs0);
    shader_destroy(&ctx, fs0);
    shader_destroy(&ctx, vs1);
    shader_destroy(&ctx, fs1);
    shutdown_ctx(&ctx);
    shutdown_platform(&plat);

    printf("mu_vk_mobile host/lavapipe test: %s (%d failures)\n",
           g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
