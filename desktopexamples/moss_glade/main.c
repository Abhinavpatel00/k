#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void save_ppm(const char *path, const FramePixels *px) {
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[mossglade] failed to write %s\n", path); return; }
    fprintf(f, "P6\n%u %u\n255\n", px->width, px->height);
    bool bgr = (px->format == FORMAT_B8G8R8A8_SRGB || px->format == FORMAT_B8G8R8A8_UNORM);
    uint8_t *row = (uint8_t *)malloc((size_t)px->width * 3u);
    if (!row) { fclose(f); return; }
    for (uint32_t y = 0; y < px->height; ++y) {
        const uint8_t *src = px->data + (size_t)y * px->row_pitch_bytes;
        for (uint32_t x = 0; x < px->width; ++x) {
            if (bgr) {
                row[x * 3 + 0] = src[x * 4 + 2];
                row[x * 3 + 1] = src[x * 4 + 1];
                row[x * 3 + 2] = src[x * 4 + 0];
            } else {
                row[x * 3 + 0] = src[x * 4 + 0];
                row[x * 3 + 1] = src[x * 4 + 1];
                row[x * 3 + 2] = src[x * 4 + 2];
            }
        }
        fwrite(row, 1, (size_t)px->width * 3u, f);
    }
    free(row);
    fclose(f);
    printf("[mossglade] saved capture to %s (%ux%u)\n", path, px->width, px->height);
}

static bool handle_hud_click(MgGame *g, float mx, float my, uint32_t w, uint32_t h) {
    float sw = (float)w, sh = (float)h;
    /* Top-right mood badge */
    if (my >= 14.0f && my <= 50.0f && mx >= sw - 216.0f && mx <= sw - 16.0f) {
        g->mood = (uint8_t)((g->mood + 1) % MG_MOOD_COUNT);
        mg_push_sfx(g, SFX_CHIME, 1.15f);
        mg_toast(g, g_mg_moods[g->mood].name);
        return true;
    }
    /* Bottom dock */
    float bar_pad = 10.0f;
    float btn_step = fminf(84.0f, (sw - 40.0f) / (float)(TOOL_COUNT + 2));
    float bar_w = btn_step * (float)(TOOL_COUNT + 2) + bar_pad * 2.0f;
    float bar_x = (sw - bar_w) * 0.5f;
    float bar_y = sh - 66.0f;
    if (my >= bar_y && my <= bar_y + 52.0f && mx >= bar_x && mx <= bar_x + bar_w) {
        int idx = (int)((mx - (bar_x + bar_pad)) / btn_step);
        if (idx >= 0 && idx < TOOL_COUNT) {
            if ((int)g->tool == idx) {
                /* Re-clicking Garden or Props cycles brush variety! */
                if (idx == TOOL_GARDEN) {
                    g->garden_brush = (uint8_t)((g->garden_brush + 1) & 3);
                    static const char *gn[4] = {"Oak Tree", "Cypress Tree", "Flowering Shrub", "Wildflowers"};
                    mg_toast(g, gn[g->garden_brush]);
                } else if (idx == TOOL_PROPS) {
                    g->prop_brush = (uint8_t)((g->prop_brush + 1) & 3);
                    static const char *pn[4] = {"Garden Lantern", "Wishing Well", "Timber Bench", "Mossy Rocks"};
                    mg_toast(g, pn[g->prop_brush]);
                } else if (idx == TOOL_WINDOW) {
                    g->window_style = (uint8_t)((g->window_style + 1) % 3);
                    static const char *wn[3] = {"Shuttered Flower Box", "Gothic Lancet", "Round Attic Window"};
                    mg_toast(g, wn[g->window_style]);
                }
            } else {
                g->tool = (MgTool)idx;
                static const char *tips[TOOL_COUNT] = {
                    "Wall: drag smooth curved walls (cross paths for stone arches!)",
                    "House: click or drag to size a cozy gabled cottage",
                    "Tower: click to raise a fairytale turret",
                    "Window: click any cottage or tower (click again to cycle style)",
                    "Path: paint cobbles (carves arches under walls!)",
                    "Garden: click/drag to plant (click again to cycle species)",
                    "Props: place lanterns, well, bench, mossy rocks",
                    "Hills: drag to raise hills (Shift lowers)",
                    "Erase: click or drag to pop pieces away"
                };
                mg_toast(g, tips[idx]);
            }
            mg_push_sfx(g, SFX_CHIME, 1.0f + (float)idx * 0.08f);
        } else if (idx == TOOL_COUNT) {
            g->palette = (uint8_t)((g->palette + 1) % MG_PALETTE_COUNT);
            g->roof_palette = g->palette;
            mg_push_sfx(g, SFX_CHIME, 1.25f);
            mg_toast(g, g_mg_palettes[g->palette].name);
        } else if (idx == TOOL_COUNT + 1) {
            mg_game_undo(g);
        }
        return true;
    }
    return false;
}

static bool mouse_over_hud(float mx, float my, uint32_t w, uint32_t h) {
    float sw = (float)w, sh = (float)h;
    if (my >= sh - 74.0f) return true;
    if (my <= 54.0f && (mx <= 210.0f || mx >= sw - 224.0f)) return true;
    return false;
}

static void update_input(MgGame *g, Platform *plat, float dt) {
    MuInputState *in = &plat->input;
    uint32_t w = plat->width, h = plat->height;

    static const MuKey kKeys[TOOL_COUNT] = {
        MU_KEY_1, MU_KEY_2, MU_KEY_3, MU_KEY_4, MU_KEY_5, MU_KEY_6, MU_KEY_7, MU_KEY_8, MU_KEY_9
    };
    for (int i = 0; i < TOOL_COUNT; ++i) {
        if (mu_input_key_pressed(in, kKeys[i])) g->tool = (MgTool)i;
    }
    if (mu_input_key_pressed(in, MU_KEY_T)) {
        g->mood = (uint8_t)((g->mood + 1) % MG_MOOD_COUNT);
        mg_toast(g, g_mg_moods[g->mood].name);
    }
    if (mu_input_key_pressed(in, MU_KEY_C)) {
        g->palette = (uint8_t)((g->palette + 1) % MG_PALETTE_COUNT);
        g->roof_palette = g->palette;
        mg_toast(g, g_mg_palettes[g->palette].name);
    }
    if (mu_input_key_pressed(in, MU_KEY_TAB)) {
        if (g->tool == TOOL_GARDEN) g->garden_brush = (uint8_t)((g->garden_brush + 1) & 3);
        else if (g->tool == TOOL_PROPS) g->prop_brush = (uint8_t)((g->prop_brush + 1) & 3);
        else if (g->tool == TOOL_WINDOW) g->window_style = (uint8_t)((g->window_style + 1) % 3);
    }
    if (mu_input_key_pressed(in, MU_KEY_Z)) mg_game_undo(g);
    if (mu_input_key_pressed(in, MU_KEY_R)) {
        mg_game_load_preset(g);
        mg_toast(g, "Restored starter glade");
    }
    if (mu_input_key_pressed(in, MU_KEY_X)) {
        mg_game_clear(g);
        mg_toast(g, "Cleared meadow — pure creative freedom!");
    }
    if (mu_input_key_pressed(in, MU_KEY_M)) {
        g->muted = !g->muted;
        mg_toast(g, g->muted ? "Audio muted" : "Cozy audio enabled");
    }
    if (mu_input_key_pressed(in, MU_KEY_EQUAL)) mg_game_adjust_drag_height(g,  0.45f);
    if (mu_input_key_pressed(in, MU_KEY_MINUS)) mg_game_adjust_drag_height(g, -0.45f);

    /* Camera pan (WASD / Arrow keys) */
    float pan_spd = (10.0f + g->cam_dist * 0.35f) * dt;
    float fx = -sinf(g->cam_yaw), fz = -cosf(g->cam_yaw);
    float rx =  cosf(g->cam_yaw), rz = -sinf(g->cam_yaw);
    if (mu_input_key_down(in, MU_KEY_W) || mu_input_key_down(in, MU_KEY_UP))    { g->cam_tx_t += fx * pan_spd; g->cam_tz_t += fz * pan_spd; }
    if (mu_input_key_down(in, MU_KEY_S) || mu_input_key_down(in, MU_KEY_DOWN))  { g->cam_tx_t -= fx * pan_spd; g->cam_tz_t -= fz * pan_spd; }
    if (mu_input_key_down(in, MU_KEY_A) || mu_input_key_down(in, MU_KEY_LEFT))  { g->cam_tx_t -= rx * pan_spd; g->cam_tz_t -= rz * pan_spd; }
    if (mu_input_key_down(in, MU_KEY_D) || mu_input_key_down(in, MU_KEY_RIGHT)) { g->cam_tx_t += rx * pan_spd; g->cam_tz_t += rz * pan_spd; }

    /* Clamp camera target inside glade */
    float lim = MG_WORLD_RADIUS - 6.0f;
    if (g->cam_tx_t < -lim) g->cam_tx_t = -lim;
    if (g->cam_tx_t >  lim) g->cam_tx_t =  lim;
    if (g->cam_tz_t < -lim) g->cam_tz_t = -lim;
    if (g->cam_tz_t >  lim) g->cam_tz_t =  lim;

    /* Orbit with Right-drag or Middle-drag */
    float mdx = in->mouse_dx, mdy = in->mouse_dy;
    bool shift = mu_input_key_down(in, MU_KEY_LEFT_SHIFT) || mu_input_key_down(in, MU_KEY_RIGHT_SHIFT);
    if (mu_input_mouse_down(in, MU_MOUSE_RIGHT) || mu_input_mouse_down(in, MU_MOUSE_MIDDLE)) {
        if (shift) {
            float ps = 0.03f * g->cam_dist;
            g->cam_tx_t -= (rx * mdx - fx * mdy) * ps * 0.05f;
            g->cam_tz_t -= (rz * mdx - fz * mdy) * ps * 0.05f;
        } else {
            g->cam_yaw_t   -= mdx * 0.0065f;
            g->cam_pitch_t += mdy * 0.0055f;
            if (g->cam_pitch_t < 0.16f) g->cam_pitch_t = 0.16f;
            if (g->cam_pitch_t > 1.26f) g->cam_pitch_t = 1.26f;
        }
    }

    if (mu_input_key_down(in, MU_KEY_Q)) g->cam_yaw_t += 1.4f * dt;
    if (mu_input_key_down(in, MU_KEY_E)) g->cam_yaw_t -= 1.4f * dt;

    /* Scroll zoom (or drag height while holding left button!) */
    float swx = 0.0f, swy = 0.0f;
    mu_input_wheel_consume(in, &swx, &swy);
    if (fabsf(swy) > 0.01f) {
        if (g->dragging && (g->tool == TOOL_WALL || g->tool == TOOL_COTTAGE || g->tool == TOOL_TOWER)) {
            mg_game_adjust_drag_height(g, swy * 0.45f);
        } else {
            g->cam_dist_t -= swy * 2.2f;
            if (g->cam_dist_t < 8.0f)  g->cam_dist_t = 8.0f;
            if (g->cam_dist_t > 46.0f) g->cam_dist_t = 46.0f;
        }
    }

    /* World cursor raycast */
    float mx = in->mouse_x, my = in->mouse_y;
    bool over_hud = mouse_over_hud(mx, my, w, h);
    if (!over_hud) {
        g->hover_valid = mg_render_screen_to_ground(g, mx, my, w, h, &g->hover_x, &g->hover_y, &g->hover_z);
        g->hover_wall_valid = (g->tool == TOOL_WINDOW)
            ? mg_render_screen_to_wall(g, mx, my, w, h, &g->hover_wall_x, &g->hover_wall_y, &g->hover_wall_z, &g->hover_wall_yaw)
            : false;
    } else {
        g->hover_valid = false;
        g->hover_wall_valid = false;
    }

    /* Left click & drag building */
    if (mu_input_mouse_pressed(in, MU_MOUSE_LEFT)) {
        if (handle_hud_click(g, mx, my, w, h)) return;
        if (g->tool == TOOL_WINDOW) {
            mg_game_place_window(g);
        } else if (g->hover_valid) {
            if (g->tool == TOOL_GARDEN || g->tool == TOOL_PROPS) {
                mg_game_tool_click(g, g->hover_x, g->hover_z, shift);
                if (g->tool == TOOL_GARDEN) mg_game_tool_drag_begin(g, g->hover_x, g->hover_z);
            } else {
                mg_game_tool_drag_begin(g, g->hover_x, g->hover_z);
                if (g->tool == TOOL_PATH || g->tool == TOOL_ERASE) {
                    mg_game_tool_click(g, g->hover_x, g->hover_z, shift);
                }
            }
        }
    } else if (mu_input_mouse_down(in, MU_MOUSE_LEFT) && g->dragging && g->hover_valid) {
        mg_game_tool_drag_move(g, g->hover_x, g->hover_z, shift, dt);
    } else if (mu_input_mouse_released(in, MU_MOUSE_LEFT) && g->dragging) {
        mg_game_tool_drag_end(g);
    }
}

int main(int argc, char **argv) {
    const char *shot_path = NULL;
    int shot_frames = 0;
    int mood_override = -1;
    uint32_t win_w = 1280, win_h = 720;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            shot_path = argv[++i];
            if (shot_frames == 0) shot_frames = 8;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            shot_frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--mood") == 0 && i + 1 < argc) {
            mood_override = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            sscanf(argv[++i], "%ux%u", &win_w, &win_h);
        }
    }

    Platform plat = {0};
    if (!init_platform(&plat, &(PlatformDesc){
        .title = "Mossglade — Cozy Storybook Building",
        .width = win_w, .height = win_h, .resizable = true
    })) {
        fprintf(stderr, "[mossglade] init_platform failed\n");
        return 1;
    }

    Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    CtxDesc cdesc = {
        .app_name          = "Mossglade",
        .app_version       = 1,
        .enable_validation = false,
    };
    if (init_ctx_platform(&ctx, &plat, &cdesc) != STATUS_OK) {
        fprintf(stderr, "[mossglade] init_ctx_platform failed: %s\n", status_str(ctx.hot.frame_status));
        shutdown_platform(&plat);
        return 1;
    }

    SwapchainDesc swd = {
        .width        = plat.width,
        .height       = plat.height,
        .color_format = FORMAT_UNDEFINED,
        .present_mode = PRESENT_MODE_FIFO,
    };
    if (create_swapchain(&ctx, &swd) != STATUS_OK) {
        fprintf(stderr, "[mossglade] create_swapchain failed: %s\n", status_str(ctx.hot.frame_status));
        shutdown_ctx(&ctx);
        shutdown_platform(&plat);
        return 1;
    }

    static MgGame game;
    mg_game_init(&game);
    if (mood_override >= 0 && mood_override < MG_MOOD_COUNT) {
        game.mood = (uint8_t)mood_override;
    }
    game.shot_path = shot_path;
    game.shot_frames = shot_frames;

    MgRenderer *rend = mg_render_create(&ctx, ctx.swapchain.cold.format, plat.width, plat.height);
    if (!rend) {
        fprintf(stderr, "[mossglade] mg_render_create failed\n");
        mg_game_shutdown(&game);
        shutdown_ctx(&ctx);
        shutdown_platform(&plat);
        return 1;
    }

    MgAudio *audio = shot_path ? NULL : mg_audio_create();
    bool captured = false;

    while (poll_platform(&plat)) {
        if (mu_input_key_pressed(&plat.input, MU_KEY_ESCAPE)) break;
        if (plat.resized) mg_render_resize(rend, &ctx, plat.width, plat.height);

        float dt = plat.input.dt;
        if (dt <= 0.0f || dt > 0.1f) dt = 1.0f / 60.0f;

        if (!shot_path) update_input(&game, &plat, dt);
        else dt = 1.0f / 60.0f;
        mg_game_update(&game, dt);
        mg_audio_pump(audio, &game);

        bool do_shot = (shot_path && !captured && game.frame_idx >= shot_frames);
        if (do_shot) frame_capture_request(&ctx);

        ImageView swap_view = MU_VK_NO_IMAGE_VIEW;
        Cmd *cmd = frame_begin(&ctx, &swap_view);
        if (!cmd) continue;

        uint32_t slot = ctx.hot.frame_slot;
        mg_render_frame(rend, &ctx, cmd, &game, swap_view, slot, plat.width, plat.height, shot_path != NULL);
        frame_end(&ctx);

        if (do_shot && frame_capture_pending(&ctx)) {
            FramePixels px;
            if (frame_capture_read(&ctx, &px) == STATUS_OK) {
                save_ppm(shot_path, &px);
            }
            captured = true;
            break;
        }
        game.frame_idx++;
    }

    ctx_wait_idle(&ctx);
    mg_audio_destroy(audio);
    mg_render_destroy(rend, &ctx);
    mg_game_shutdown(&game);
    shutdown_ctx(&ctx);
    shutdown_platform(&plat);
    return 0;
}
