#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void save_ppm(const char *path, const FramePixels *px) {
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[sunbeam] failed to write %s\n", path); return; }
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
    printf("[sunbeam] saved capture to %s (%ux%u)\n", path, px->width, px->height);
}

static void handle_hotbar_click(SvGame *g, float mx, float my, uint32_t w, uint32_t h) {
    float max_bw = (float)w - 20.0f;
    float btn_step = fminf(92.0f, (max_bw - 14.0f) / (float)TOOL_COUNT);
    float bar_w = btn_step * (float)TOOL_COUNT + 12.0f;
    float bar_x = ((float)w - bar_w) * 0.5f;
    float bar_y = (float)h - 68.0f;
    if (my >= bar_y && my <= bar_y + 54.0f && mx >= bar_x && mx <= bar_x + bar_w) {
        int idx = (int)((mx - (bar_x + 8.5f)) / btn_step);
        if (idx >= 0 && idx < TOOL_COUNT) {
            g->tool = (SvTool)idx;
            sv_push_sfx(g, SFX_PLACE);
        }
    }
}

static bool mouse_over_hud(float mx, float my, uint32_t w, uint32_t h) {
    float max_bw = (float)w - 20.0f;
    float btn_step = fminf(92.0f, (max_bw - 14.0f) / (float)TOOL_COUNT);
    float bar_w = btn_step * (float)TOOL_COUNT + 12.0f;
    float bar_x = ((float)w - bar_w) * 0.5f;
    float bar_y = (float)h - 68.0f;
    if (my >= bar_y && mx >= bar_x && mx <= bar_x + bar_w) return true;
    if (my <= 60.0f && (mx <= (float)w * 0.64f || mx >= (float)w * 0.66f)) return true;
    return false;
}

static void focus_next_hotel(SvGame *g) {
    if (g->hotel_count <= 0) return;
    g->focus_hotel = (g->focus_hotel + 1) % g->hotel_count;
    SvHotel *h = &g->hotels[g->focus_hotel];
    float wx, wz;
    sv_tile_to_world(h->tx, h->ty, &wx, &wz);
    g->cam_tx = wx + 1.0f;
    g->cam_tz = wz + 1.0f;
    g->selected_hotel = g->focus_hotel;
    char buf[64];
    snprintf(buf, sizeof(buf), "Viewing %s (%d stars)", h->name, h->stars);
    sv_toast(g, buf);
}

static void update_controls(SvGame *g, Platform *plat, float dt) {
    MuInputState *in = &plat->input;

    /* Tool selection 1..9 */
    static const MuKey kToolKeys[TOOL_COUNT] = {
        MU_KEY_1, MU_KEY_2, MU_KEY_3, MU_KEY_4, MU_KEY_5,
        MU_KEY_6, MU_KEY_7, MU_KEY_8, MU_KEY_9
    };
    for (int i = 0; i < TOOL_COUNT; ++i) {
        if (mu_input_key_pressed(in, kToolKeys[i])) g->tool = (SvTool)i;
    }

    if (mu_input_key_pressed(in, MU_KEY_R)) {
        g->build_dir = (SvDir)((g->build_dir + 1) & 3);
    }
    if (mu_input_key_pressed(in, MU_KEY_SPACE)) g->paused = !g->paused;
    if (mu_input_key_pressed(in, MU_KEY_EQUAL)) {
        if (g->speed_mul < 3) g->speed_mul++;
    }
    if (mu_input_key_pressed(in, MU_KEY_MINUS)) {
        if (g->speed_mul > 1) g->speed_mul--;
    }
    if (mu_input_key_pressed(in, MU_KEY_F)) focus_next_hotel(g);
    if (mu_input_key_pressed(in, MU_KEY_T)) {
        g->day_time = fmodf(g->day_time + 0.16f, 1.0f);
        sv_toast(g, g->day_time > 0.55f ? "Golden dusk lanterns lit" : "Bright morning sunshine");
    }
    if (mu_input_key_pressed(in, MU_KEY_M)) {
        g->muted = !g->muted;
        sv_toast(g, g->muted ? "Audio muted" : "Cozy audio enabled");
    }
    if (mu_input_key_pressed(in, MU_KEY_F5)) {
        sv_toast(g, sv_save_game(g, SV_SAVE_PATH) ? "Saved valley to sunbeam_vale.sav" : "Save failed");
    }
    if (mu_input_key_pressed(in, MU_KEY_F9)) {
        sv_toast(g, sv_load_game(g, SV_SAVE_PATH) ? "Loaded valley save!" : "No save found");
    }

    /* Camera pan (WASD / arrows) */
    float pan_speed = (16.0f + g->cam_dist * 0.45f) * dt;
    float fwd_x = -sinf(g->cam_yaw), fwd_z = -cosf(g->cam_yaw);
    float rgt_x =  cosf(g->cam_yaw), rgt_z = -sinf(g->cam_yaw);
    if (mu_input_key_down(in, MU_KEY_W) || mu_input_key_down(in, MU_KEY_UP))    { g->cam_tx += fwd_x * pan_speed; g->cam_tz += fwd_z * pan_speed; }
    if (mu_input_key_down(in, MU_KEY_S) || mu_input_key_down(in, MU_KEY_DOWN))  { g->cam_tx -= fwd_x * pan_speed; g->cam_tz -= fwd_z * pan_speed; }
    if (mu_input_key_down(in, MU_KEY_A) || mu_input_key_down(in, MU_KEY_LEFT))  { g->cam_tx -= rgt_x * pan_speed; g->cam_tz -= rgt_z * pan_speed; }
    if (mu_input_key_down(in, MU_KEY_D) || mu_input_key_down(in, MU_KEY_RIGHT)) { g->cam_tx += rgt_x * pan_speed; g->cam_tz += rgt_z * pan_speed; }

    /* Camera orbit (Q/E or middle-mouse drag) */
    if (mu_input_key_down(in, MU_KEY_Q)) g->cam_yaw += 1.4f * dt;
    if (mu_input_key_down(in, MU_KEY_E)) g->cam_yaw -= 1.4f * dt;
    if (mu_input_mouse_down(in, MU_MOUSE_MIDDLE)) {
        g->cam_yaw -= in->mouse_dx * 0.006f;
        g->cam_pitch = fmaxf(0.32f, fminf(1.22f, g->cam_pitch + in->mouse_dy * 0.005f));
    }

    float wx = 0.0f, wy = 0.0f;
    mu_input_wheel_consume(in, &wx, &wy);
    if (fabsf(wy) > 0.01f) {
        g->cam_dist = fmaxf(14.0f, fminf(78.0f, g->cam_dist - wy * 3.2f));
    }

    g->cam_tx = fmaxf(6.0f, fminf(SV_WORLD_W - 6.0f, g->cam_tx));
    g->cam_tz = fmaxf(6.0f, fminf(SV_WORLD_H - 6.0f, g->cam_tz));

    /* Tile pick */
    g->hover_valid = sv_render_pick_tile(g, in->mouse_x, in->mouse_y, plat->width, plat->height,
                                         &g->hover_tx, &g->hover_ty);

    bool over_hud = mouse_over_hud(in->mouse_x, in->mouse_y, plat->width, plat->height);
    if (mu_input_mouse_pressed(in, MU_MOUSE_LEFT) && over_hud) {
        handle_hotbar_click(g, in->mouse_x, in->mouse_y, plat->width, plat->height);
        return;
    }

    if (!over_hud && g->hover_valid) {
        if (g->tool == TOOL_BELT && mu_input_mouse_down(in, MU_MOUSE_LEFT)) {
            static int last_tx = -1, last_ty = -1;
            if (g->hover_tx != last_tx || g->hover_ty != last_ty || mu_input_mouse_pressed(in, MU_MOUSE_LEFT)) {
                if (last_tx >= 0 && last_ty >= 0 && !mu_input_mouse_pressed(in, MU_MOUSE_LEFT)) {
                    int dx = g->hover_tx - last_tx;
                    int dy = g->hover_ty - last_ty;
                    if (abs(dx) + abs(dy) == 1) {
                        g->build_dir = (dx > 0) ? DIR_E : (dx < 0) ? DIR_W : (dy > 0) ? DIR_S : DIR_N;
                        /* Also orient previous belt toward drag direction for seamless corners */
                        SvTile *prev = &g->grid[last_ty][last_tx];
                        if (prev->bldg == BLDG_BELT) prev->dir = (uint8_t)g->build_dir;
                    }
                }
                sv_place_tool(g, g->hover_tx, g->hover_ty, TOOL_BELT, g->build_dir);
                last_tx = g->hover_tx;
                last_ty = g->hover_ty;
            }
        } else if (mu_input_mouse_pressed(in, MU_MOUSE_LEFT)) {
            if (g->tool == TOOL_INSPECT) {
                const SvTile *t = &g->grid[g->hover_ty][g->hover_tx];
                g->selected_hotel = (t->hotel_id >= 0) ? t->hotel_id : -1;
                if (g->selected_hotel >= 0) {
                    SvHotel *h = &g->hotels[g->selected_hotel];
                    char buf[64];
                    snprintf(buf, sizeof(buf), "%s: %dM %dP %dT | %d stars | %d served",
                             h->name, h->stock_mezze, h->stock_pastry, h->stock_tea, h->stars, h->served_total);
                    sv_toast(g, buf);
                }
            } else {
                sv_place_tool(g, g->hover_tx, g->hover_ty, g->tool, g->build_dir);
            }
        }

        if (mu_input_mouse_down(in, MU_MOUSE_RIGHT)) {
            sv_remove_at(g, g->hover_tx, g->hover_ty);
        }
    }
}

int main(int argc, char **argv) {
    const char *shot_path = NULL;
    int shot_frames = 0;
    float shot_dusk = -1.0f;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            shot_path = argv[++i];
            shot_frames = 18;
        } else if (strcmp(argv[i], "--dusk") == 0) {
            shot_dusk = 0.78f;
        }
    }

    Platform plat;
    memset(&plat, 0, sizeof(plat));
    PlatformDesc pdesc = {
        .title     = "Sunbeam Vale — Vegan Hotel & Logistics",
        .width     = 1280,
        .height    = 720,
        .resizable = true,
    };
    if (!init_platform(&plat, &pdesc)) {
        fprintf(stderr, "[sunbeam] init_platform failed\n");
        return 1;
    }

    Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    CtxDesc cdesc = {
        .app_name          = "sunbeam_vale",
        .app_version       = 1,
        .enable_validation = false,
    };
    if (init_ctx_platform(&ctx, &plat, &cdesc) != STATUS_OK) {
        fprintf(stderr, "[sunbeam] init_ctx_platform failed: %s\n", status_str(ctx.hot.frame_status));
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
        fprintf(stderr, "[sunbeam] create_swapchain failed: %s\n", status_str(ctx.hot.frame_status));
        shutdown_ctx(&ctx);
        shutdown_platform(&plat);
        return 1;
    }

    static SvGame game;
    sv_sim_init(&game);
    if (shot_dusk >= 0.0f) game.day_time = shot_dusk;
    if (!shot_path) game.audio = sv_audio_start();

    SvRenderer ren;
    if (!sv_render_init(&ren, &ctx, plat.width, plat.height, ctx.swapchain.cold.format, &game)) {
        fprintf(stderr, "[sunbeam] sv_render_init failed\n");
        sv_audio_stop(game.audio);
        shutdown_ctx(&ctx);
        shutdown_platform(&plat);
        return 1;
    }

    int frame_idx = 0;
    while (poll_platform(&plat)) {
        if (mu_input_key_pressed(&plat.input, MU_KEY_ESCAPE)) break;
        if (plat.resized) sv_render_resize(&ren, &ctx, plat.width, plat.height);

        float dt = plat.input.dt;
        if (dt <= 0.0f || dt > 0.1f) dt = 1.0f / 60.0f;

        if (!shot_path) update_controls(&game, &plat, dt);
        sv_sim_tick(&game, shot_path ? (1.0f / 30.0f) : dt);

        if (game.audio) {
            for (int i = 0; i < game.pending_sfx_n; ++i) {
                sv_audio_play(game.audio, game.pending_sfx[i]);
            }
        }
        game.pending_sfx_n = 0;

        bool do_shot = (shot_path && frame_idx == shot_frames);
        if (do_shot) frame_capture_request(&ctx);

        ImageView swap_view = MU_VK_NO_IMAGE_VIEW;
        Cmd *cmd = frame_begin(&ctx, &swap_view);
        if (!cmd) continue;

        uint32_t slot = ctx.hot.frame_slot;
        sv_render_frame(&ren, &ctx, cmd, swap_view, slot, &game);
        frame_end(&ctx);

        if (do_shot && frame_capture_pending(&ctx)) {
            FramePixels px;
            if (frame_capture_read(&ctx, &px) == STATUS_OK) {
                save_ppm(shot_path, &px);
            }
            break;
        }
        frame_idx++;
    }

    ctx_wait_idle(&ctx);
    sv_render_shutdown(&ren, &ctx);
    sv_audio_stop(game.audio);
    shutdown_ctx(&ctx);
    shutdown_platform(&plat);
    return 0;
}
