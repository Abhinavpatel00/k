/*
 * main.c -- Sunleaf Sanctuary entry point, mu_vk + mu_platform loop, input routing.
 */
#include "game.h"
#include "../../desktop/mu_recorder.h"
#include <stdio.h>

static Recorder g_recorder;

static void handle_input(GameState *gs, const Platform *plat, Ctx *ctx, float dt) {
    recorder_handle_input(&g_recorder, ctx, plat);
    float w = (float)(plat->width ? plat->width : 1280u);
    float h = (float)(plat->height ? plat->height : 720u);

    /* Global hotkeys */
    if (mu_input_key_pressed(&plat->input, MU_KEY_N)) {
        gs->muted = !gs->muted;
        audio_set_muted(gs->muted);
    }
    if (mu_input_key_pressed(&plat->input, MU_KEY_F5) && gs->screen != SCREEN_TITLE) {
        save_game(gs);
        gs->save_flash = 2.0f;
        push_toast(gs, "Sanctuary saved!", rgb(255, 232, 138));
        audio_play_sfx(SFX_COIN, 0.0f);
    }

    /* Escape toggles panels/pause cleanly */
    if (mu_input_key_pressed(&plat->input, MU_KEY_ESCAPE)) {
        if (gs->screen == SCREEN_TITLE) { gs->should_quit = true; return; }
        if (gs->screen == SCREEN_CONTROLS) { gs->screen = SCREEN_TITLE; return; }
        if (gs->screen == SCREEN_PLAYING) { gs->screen = SCREEN_PAUSE; audio_play_sfx(SFX_CLICK, 0.0f); return; }
        gs->screen = SCREEN_PLAYING;
        audio_play_sfx(SFX_CLICK, 0.0f);
        return;
    }

    /* Mouse click routing across all screens */
    if (mu_input_mouse_pressed(&plat->input, MU_MOUSE_LEFT)) {
        float sx = plat->input.mouse_x;
        float sy = plat->input.mouse_y;
        if (handle_ui_click(gs, sx, sy, w, h)) {
            if (gs->rec_toggle_requested) {
                gs->rec_toggle_requested = false;
                recorder_toggle(&g_recorder, ctx);
            }
            return;
        }
        if (gs->screen == SCREEN_PLAYING) {
            View v = {w, h, gs->cam_x, gs->cam_y, gs->tile_px};
            smart_interact(gs, to_wx(&v, sx), to_wy(&v, sy));
        }
    }

    /* Title screen gentle pan over Heartwood Village & Lotus Lake */
    if (gs->screen == SCREEN_TITLE) {
        gs->cam_x = 48.0f + sinf(gs->elapsed * 0.12f) * 9.5f;
        gs->cam_y = 31.5f + cosf(gs->elapsed * 0.09f) * 4.2f;
        if (mu_input_key_pressed(&plat->input, MU_KEY_ENTER) || mu_input_key_pressed(&plat->input, MU_KEY_SPACE)) {
            if (gs->has_save_file && load_game(gs)) gs->screen = SCREEN_PLAYING;
            else { init_new_game(gs); gs->screen = SCREEN_PLAYING; }
            audio_play_sfx(SFX_QUEST, 0.1f);
        }
        return;
    }

    /* Dialogue keyboard shortcuts */
    if (gs->screen == SCREEN_DIALOGUE) {
        if (mu_input_key_pressed(&plat->input, MU_KEY_SPACE) || mu_input_key_pressed(&plat->input, MU_KEY_E) ||
            mu_input_key_pressed(&plat->input, MU_KEY_ENTER)) {
            gs->dlg_line = (gs->dlg_line + 1) & 3;
            audio_play_sfx(SFX_TALK, 0.05f);
        }
        if (mu_input_key_pressed(&plat->input, MU_KEY_G)) gift_npc_favorite(gs, gs->dlg_npc);
        return;
    }

    if (gs->screen == SCREEN_QUESTS && mu_input_key_pressed(&plat->input, MU_KEY_Q)) {
        gs->screen = SCREEN_PLAYING; return;
    }
    if (gs->screen == SCREEN_COOKING && mu_input_key_pressed(&plat->input, MU_KEY_C)) {
        gs->screen = SCREEN_PLAYING; return;
    }
    if (mu_input_key_pressed(&plat->input, MU_KEY_TAB)) {
        gs->show_map = !gs->show_map;
        audio_play_sfx(SFX_CLICK, 0.0f);
        return;
    }
    if (gs->screen != SCREEN_PLAYING) return;

    /* Active gameplay shortcuts */
    if (mu_input_key_pressed(&plat->input, MU_KEY_Q)) { gs->screen = SCREEN_QUESTS; audio_play_sfx(SFX_CLICK, 0.0f); return; }
    if (mu_input_key_pressed(&plat->input, MU_KEY_C)) { gs->screen = SCREEN_COOKING; audio_play_sfx(SFX_CLICK, 0.0f); return; }
    if (mu_input_key_pressed(&plat->input, MU_KEY_R)) { gs->raining = !gs->raining; audio_play_sfx(SFX_CLICK, 0.0f); }
    if (mu_input_key_pressed(&plat->input, MU_KEY_T)) { gs->day_time = fmodf(gs->day_time + 0.25f, 1.0f); }
    if (mu_input_key_pressed(&plat->input, MU_KEY_B)) { welcome_new_animal(gs); }
    if (mu_input_key_pressed(&plat->input, MU_KEY_M)) { toggle_music_circle(gs); }
    if (mu_input_key_pressed(&plat->input, MU_KEY_P)) { toggle_parade(gs); }
    if (mu_input_key_pressed(&plat->input, MU_KEY_G)) {
        gs->tool_mode = (gs->tool_mode == TOOL_TREAT) ? TOOL_FARM : TOOL_TREAT;
        push_toast(gs, gs->tool_mode == TOOL_TREAT ? "Treat mode! Click a pal" : "Farm & pet mode", rgb(255, 224, 186));
    }
    if (mu_input_key_pressed(&plat->input, MU_KEY_K)) {
        gs->tool_mode = (gs->tool_mode == TOOL_BRUSH) ? TOOL_FARM : TOOL_BRUSH;
        push_toast(gs, gs->tool_mode == TOOL_BRUSH ? "Brush mode! Click a pal" : "Farm & pet mode", rgb(198, 238, 255));
    }
    if (mu_input_key_pressed(&plat->input, MU_KEY_F)) {
        View v = {w, h, gs->cam_x, gs->cam_y, gs->tile_px};
        float wx = gs->use_mouse_aim ? to_wx(&v, plat->input.mouse_x) : (gs->px + gs->p_facing * 4.5f);
        float wy = gs->use_mouse_aim ? to_wy(&v, plat->input.mouse_y) : gs->py;
        throw_fetch_ball(gs, wx, wy);
    }

    /* Seed selection 1..8 & mouse wheel */
    for (int i = 0; i < CROP_COUNT; ++i) {
        if (mu_input_key_pressed(&plat->input, (MuKey)(MU_KEY_1 + i))) {
            gs->selected_crop = i;
            gs->tool_mode = TOOL_FARM;
        }
    }
    if (fabsf(plat->input.wheel_y) > 0.1f) {
        int dir = plat->input.wheel_y > 0.0f ? -1 : 1;
        gs->selected_crop = (gs->selected_crop + dir + CROP_COUNT) % CROP_COUNT;
        gs->tool_mode = TOOL_FARM;
    }

    /* Zoom */
    if (mu_input_key_pressed(&plat->input, MU_KEY_MINUS)) gs->tile_px = clampf(gs->tile_px - 6.0f, 34.0f, 88.0f);
    if (mu_input_key_pressed(&plat->input, MU_KEY_EQUAL)) gs->tile_px = clampf(gs->tile_px + 6.0f, 34.0f, 88.0f);

    /* Movement */
    float mx = 0.0f, my = 0.0f;
    if (mu_input_key_down(&plat->input, MU_KEY_A) || mu_input_key_down(&plat->input, MU_KEY_LEFT))  mx -= 1.0f;
    if (mu_input_key_down(&plat->input, MU_KEY_D) || mu_input_key_down(&plat->input, MU_KEY_RIGHT)) mx += 1.0f;
    if (mu_input_key_down(&plat->input, MU_KEY_W) || mu_input_key_down(&plat->input, MU_KEY_UP))    my -= 1.0f;
    if (mu_input_key_down(&plat->input, MU_KEY_S) || mu_input_key_down(&plat->input, MU_KEY_DOWN))  my += 1.0f;
    float mlen = sqrtf(mx * mx + my * my);
    if (mlen > 0.001f) {
        mx /= mlen; my /= mlen;
        bool jog = mu_input_key_down(&plat->input, MU_KEY_LEFT_SHIFT) ||
                   mu_input_key_down(&plat->input, MU_KEY_RIGHT_SHIFT);
        float spd = jog ? 8.6f : 5.6f;
        float nx = gs->px + mx * spd * dt;
        float ny = gs->py + my * spd * dt;
        if (!is_world_blocked(nx, gs->py)) gs->px = nx;
        if (!is_world_blocked(gs->px, ny)) gs->py = ny;
        if (fabsf(mx) > 0.05f) gs->p_facing = (mx > 0.0f) ? 1.0f : -1.0f;
        gs->p_walk += dt * (jog ? 16.0f : 11.5f);
        gs->use_mouse_aim = false;
        gs->footstep_timer -= dt;
        if (gs->footstep_timer <= 0.0f) {
            gs->footstep_timer = jog ? 0.21f : 0.28f;
            audio_play_sfx(SFX_STEP, randf(-0.18f, 0.18f));
        }
    } else {
        gs->p_walk = lerpf(gs->p_walk, floorf(gs->p_walk / (float)M_PI + 0.5f) * (float)M_PI, dt * 8.0f);
    }

    /* Smooth clamped camera following farmer */
    float half_w_tiles = (w * 0.5f) / gs->tile_px;
    float half_h_tiles = (h * 0.5f) / gs->tile_px;
    float min_cx = fminf((float)WORLD_W * 0.5f, half_w_tiles);
    float max_cx = fmaxf((float)WORLD_W * 0.5f, (float)WORLD_W - half_w_tiles);
    float min_cy = fminf((float)WORLD_H * 0.5f, half_h_tiles);
    float max_cy = fmaxf((float)WORLD_H * 0.5f, (float)WORLD_H - half_h_tiles);
    gs->cam_x = lerpf(gs->cam_x, clampf(gs->px, min_cx, max_cx), clampf(dt * 5.0f, 0.0f, 1.0f));
    gs->cam_y = lerpf(gs->cam_y, clampf(gs->py, min_cy, max_cy), clampf(dt * 5.0f, 0.0f, 1.0f));

    if (fabsf(plat->input.mouse_x - gs->last_mouse_x) > 1.5f ||
        fabsf(plat->input.mouse_y - gs->last_mouse_y) > 1.5f) {
        gs->use_mouse_aim = true;
        gs->last_mouse_x  = plat->input.mouse_x;
        gs->last_mouse_y  = plat->input.mouse_y;
    }

    View v = {w, h, gs->cam_x, gs->cam_y, gs->tile_px};
    float aim_wx = gs->use_mouse_aim ? to_wx(&v, plat->input.mouse_x) : (gs->px + gs->p_facing * 0.85f);
    float aim_wy = gs->use_mouse_aim ? to_wy(&v, plat->input.mouse_y) : gs->py;
    gs->target_tx    = (int)floorf(aim_wx);
    gs->target_ty    = (int)floorf(aim_wy);
    gs->hover_animal = find_animal_near(gs, aim_wx, aim_wy, 0.90f);
    gs->hover_npc    = find_npc_near(gs, aim_wx, aim_wy, 0.90f);

    if (mu_input_key_pressed(&plat->input, MU_KEY_SPACE) || mu_input_key_pressed(&plat->input, MU_KEY_E)) {
        smart_interact(gs, aim_wx, aim_wy);
    }
}

int main(void) {
    Platform platform = {0};
    if (!init_platform(&platform, &(PlatformDesc){
            .title     = "Sunleaf Sanctuary",
            .width     = 1280,
            .height    = 720,
            .resizable = true,
        })) {
        fprintf(stderr, "failed to init platform\n");
        return 1;
    }

    Ctx ctx = {0};
    GpuStatus st = init_ctx_platform(&ctx, &platform, &(CtxDesc){
        .app_name          = "Sunleaf Sanctuary",
        .app_version       = 1,
        .enable_validation = true,
    });
    if (st != STATUS_OK) {
        fprintf(stderr, "init_ctx_platform failed: %d\n", (int)st);
        shutdown_platform(&platform);
        return 1;
    }

    create_swapchain(&ctx, &(SwapchainDesc){
        .width        = platform.width,
        .height       = platform.height,
        .color_format = FORMAT_UNDEFINED,
        .present_mode = PRESENT_MODE_FIFO,
    });

    Shader shader = create_shader_slang(&ctx, "shaders/cozy_farm.slang");
    Pipeline pipe = create_pipeline(&ctx, &(PipelineDesc){
        .shader           = shader,
        .num_colors       = 1,
        .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format     = FORMAT_UNDEFINED,
        .blend[0]         = blend_preset(BLEND_ALPHA),
        .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name       = "sunleaf_sanctuary_pipeline",
    });

    const uint64_t slot_stride = (uint64_t)MAX_SPRITES * sizeof(SpriteGpu);
    Buffer sprite_buf = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = slot_stride * MU_VK_FRAMES_IN_FLIGHT,
        .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory     = MEM_HOST_UPLOAD,
        .debug_name = "sunleaf_sprites",
    });
    uint8_t *sprite_base_ptr  = (uint8_t *)buffer_map(&ctx, sprite_buf);
    uint64_t sprite_base_addr = buffer_address(&ctx, sprite_buf);

    audio_init();
    recorder_init(&g_recorder, &(RecorderDesc){ .fps = 30u, .quality = 85, .hotkey = MU_KEY_F9 });

    static GameState gs;
    init_new_game(&gs);

    printf("Sunleaf Sanctuary ready! (100%% vegan cozy animal sanctuary)\n");

    while (poll_platform(&platform) && !gs.should_quit) {
        float w  = (float)(platform.width ? platform.width : 1u);
        float h  = (float)(platform.height ? platform.height : 1u);
        float dt = platform.input.dt;
        if (dt <= 0.0f || dt > 0.05f) dt = 1.0f / 60.0f;

        handle_input(&gs, &platform, &ctx, dt);
        update_simulation(&gs, dt);
        recorder_begin_frame(&g_recorder, &ctx, dt);
        gs.recording   = recorder_is_recording(&g_recorder);
        gs.rec_elapsed = (float)g_recorder.elapsed;

        ImageView view;
        Cmd *cmd = frame_begin(&ctx, &view);
        if (!cmd) {
            if (ctx.hot.frame_status != STATUS_OK || ctx.hot.device_lost) break;
            continue;
        }

        uint32_t   slot         = ctx.hot.frame_slot;
        SpriteGpu *sprites      = (SpriteGpu *)(sprite_base_ptr + (uint64_t)slot * slot_stride);
        uint32_t   num_sprites  = emit_game_frame(sprites, &gs, w, h);
        uint64_t   sprites_addr = sprite_base_addr + (uint64_t)slot * slot_stride;

        FrameUboGpu ubo = {
            .resolution = {w, h},
            .shake      = {0.0f, 0.0f},
            .time       = gs.elapsed,
        };
        Slice ubo_slice = {0};
        uniform_push(&ctx, &ubo, sizeof(ubo), &ubo_slice);

        Color bg = rgb(138, 198, 98);
        PassDesc pass = {
            .num_colors = 1,
            .colors[0] = {
                .view         = view,
                .load         = LOAD_OP_CLEAR,
                .store        = STORE_OP_STORE,
                .final_layout = LAYOUT_UNDEFINED,
                .clear        = {bg.r, bg.g, bg.b, 1.0f},
            },
        };

        pass_begin(cmd, &pass);
        cmd_bind_frame_uniform(cmd, ubo_slice);
        cmd_bind_pipeline(cmd, pipe);
        cmd_push_constants(cmd, 0u, &sprites_addr, sizeof(sprites_addr));
        cmd_draw(cmd, num_sprites * 6u, 1, 0, 0);
        pass_end(cmd);

        frame_end(&ctx);
        recorder_end_frame(&g_recorder, &ctx);
        gs.recording   = recorder_is_recording(&g_recorder);
        gs.rec_elapsed = (float)g_recorder.elapsed;
        gs.rec_frames  = g_recorder.frames;
    }

    recorder_shutdown(&g_recorder);
    if (gs.screen != SCREEN_TITLE) save_game(&gs);
    audio_shutdown();
    destroy_buffer(&ctx, sprite_buf);
    destroy_pipeline(&ctx, pipe);
    destroy_shader(&ctx, shader);
    shutdown_ctx(&ctx);
    shutdown_platform(&platform);
    return 0;
}
