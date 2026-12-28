/*
 * entities.c -- 12 cruelty-free sanctuary species, 6 friendly NPCs, quests,
 *               vegan recipes, fetch ball, music circle, cozy parade, sim.
 */
#include "game.h"
#include <stdio.h>
#include <string.h>

const SpeciesInfo kSpecies[ANIMAL_COUNT] = {
    {"Sheep",    "baa~",    "Chamomile",  CROP_CHAMOMILE},
    {"Chick",    "peep!",   "Sunflower",  CROP_SUNFLOWER},
    {"Bunny",    "thump!",  "Carrot",     CROP_CARROT},
    {"Calf",     "moo~",    "Strawberry", CROP_STRAWBERRY},
    {"Duck",     "quack!",  "Blueberry",  CROP_BLUEBERRY},
    {"Puppy",    "woof!",   "Carrot",     CROP_CARROT},
    {"Kitten",   "purr~",   "Chamomile",  CROP_CHAMOMILE},
    {"Piglet",   "oink!",   "Mushroom",   CROP_MUSHROOM},
    {"Frog",     "ribbit!", "Blueberry",  CROP_BLUEBERRY},
    {"Fox Kit",  "yip!",    "Strawberry", CROP_STRAWBERRY},
    {"Alpaca",   "hum~",    "Turnip",     CROP_TURNIP},
    {"Hedgehog", "snuffle", "Pumpkin",    CROP_PUMPKIN},
};

static const char *kAnimalNames[] = {
    "Mochi", "Clover", "Pebble", "Biscuit", "Sprout", "Honey",
    "Pip", "Willow", "Miso", "Waffles", "Berry", "Daisy",
    "Marshmallow", "Cinnamon", "Puddle", "Buttercup", "Nutmeg", "Fig",
    "Maple", "Dumpling", "Posy", "Sunny", "Truffle", "Olive",
    "Turnip", "Noodle", "Acorn", "Peaches", "Muffin", "Boba",
    "Star", "Kiki",
};

void push_toast(GameState *gs, const char *text, Color col) {
    /* Shift older toasts down */
    for (int i = MAX_TOASTS - 1; i > 0; --i) {
        gs->toasts[i] = gs->toasts[i - 1];
    }
    memset(&gs->toasts[0], 0, sizeof(Toast));
    snprintf(gs->toasts[0].text, sizeof(gs->toasts[0].text), "%s", text);
    gs->toasts[0].timer    = 3.4f;
    gs->toasts[0].max_time = 3.4f;
    gs->toasts[0].col      = col;
}

void spawn_part(GameState *gs, PartKind kind, float x, float y,
                float vx, float vy, float size, float max_life, Color col) {
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        if (!gs->parts[i].active) {
            gs->parts[i] = (Particle){
                .kind = (uint8_t)kind,
                .x = x, .y = y, .vx = vx, .vy = vy,
                .size = size, .life = max_life, .max_life = max_life,
                .rot = randf(-0.35f, 0.35f), .col = col, .active = true,
            };
            return;
        }
    }
}

void burst_hearts(GameState *gs, float x, float y, int n) {
    for (int i = 0; i < n; ++i) {
        Color c = (i % 2 == 0) ? rgb(255, 110, 148) : rgb(255, 168, 194);
        spawn_part(gs, PART_HEART,
                   x + randf(-0.26f, 0.26f), y + randf(-0.42f, -0.08f),
                   randf(-0.35f, 0.35f), randf(-1.25f, -0.65f),
                   randf(0.16f, 0.24f), randf(0.9f, 1.4f), c);
    }
}

void burst_sparkles(GameState *gs, float x, float y, int n, Color col) {
    for (int i = 0; i < n; ++i) {
        float a = randf(0.0f, 2.0f * (float)M_PI);
        float s = randf(0.45f, 1.35f);
        spawn_part(gs, PART_SPARK, x, y,
                   cosf(a) * s, sinf(a) * s - 0.45f,
                   randf(0.11f, 0.20f), randf(0.45f, 0.85f), col);
    }
}

void burst_notes(GameState *gs, float x, float y, int n) {
    Color nc[3] = {rgb(255, 224, 96), rgb(186, 152, 255), rgb(138, 226, 255)};
    for (int i = 0; i < n; ++i) {
        spawn_part(gs, PART_NOTE,
                   x + randf(-0.22f, 0.22f), y - randf(0.20f, 0.50f),
                   randf(-0.25f, 0.25f), randf(-1.10f, -0.65f),
                   0.18f, randf(1.0f, 1.5f), nc[i % 3]);
    }
}

static void burst_water(GameState *gs, float x, float y) {
    for (int i = 0; i < 8; ++i) {
        spawn_part(gs, PART_DROP,
                   x + randf(-0.32f, 0.32f), y - randf(0.2f, 0.6f),
                   randf(-0.4f, 0.4f), randf(0.8f, 1.8f),
                   randf(0.07f, 0.11f), randf(0.3f, 0.5f), rgb(118, 206, 252));
    }
}

static void burst_dirt(GameState *gs, float x, float y) {
    for (int i = 0; i < 7; ++i) {
        spawn_part(gs, PART_DIRT,
                   x + randf(-0.24f, 0.24f), y + randf(-0.15f, 0.15f),
                   randf(-0.9f, 0.9f), randf(-1.1f, -0.3f),
                   randf(0.06f, 0.11f), randf(0.3f, 0.55f), rgb(146, 100, 66));
    }
}

void add_animal(GameState *gs, AnimalKind kind, uint8_t variant, float x, float y, const char *custom_name) {
    if (gs->animal_count >= MAX_ANIMALS) return;
    int idx = gs->animal_count++;
    Animal *a = &gs->animals[idx];
    memset(a, 0, sizeof(*a));
    const char *nm = custom_name ? custom_name : kAnimalNames[idx % (int)(sizeof(kAnimalNames) / sizeof(kAnimalNames[0]))];
    snprintf(a->name, sizeof(a->name), "%s", nm);
    a->kind        = (uint8_t)kind;
    a->variant     = variant;
    a->personality = (uint8_t)((idx * 3 + kind) % 5);
    a->hearts      = 1;
    a->x           = x;
    a->y           = y;
    a->tx          = x;
    a->ty          = y;
    a->facing      = (randf01() < 0.5f) ? 1.0f : -1.0f;
    a->wait_timer  = randf(0.4f, 2.2f);
    a->blink_timer = randf(1.5f, 4.5f);
    a->note_timer  = randf(2.0f, 6.0f);
    a->active      = 1;
}

static void init_quests(GameState *gs) {
    gs->quests[0] = (Quest){
        "Hello, Friends!", "Pet 4 cute sanctuary animals",
        QGOAL_PET, 0, 0, 4, 35, 0, 0,
    };
    gs->quests[1] = (Quest){
        "Sunlit Harvest", "Harvest 4 ripe plants",
        QGOAL_HARVEST, 1, 0, 4, 40, 0, 0,
    };
    gs->quests[2] = (Quest){
        "Snack Time", "Share 3 plant treats with pals",
        QGOAL_TREAT, 2, 0, 3, 45, 0, 0,
    };
    gs->quests[3] = (Quest){
        "Fetch Champion", "Play fetch (F) twice",
        QGOAL_FETCH, 4, 0, 2, 40, 0, 0,
    };
    gs->quests[4] = (Quest){
        "Meadow Melody", "Start a Music Circle (M)",
        QGOAL_MUSIC, 3, 0, 1, 50, 0, 0,
    };
    gs->quests[5] = (Quest){
        "Plant Kitchen", "Cook a vegan dish (C)",
        QGOAL_COOK, 5, 0, 1, 60, 0, 0,
    };
}

void init_animals_and_npcs(GameState *gs) {
    gs->animal_count = 0;

    /* 24 starting adorable rescued sanctuary animals spread across ALL 6 biomes! */
    /* Heartwood Village */
    add_animal(gs, ANIMAL_PUP,      0, 43.2f, 30.8f, "Sunny");
    add_animal(gs, ANIMAL_CAT,      0, 41.2f, 28.4f, "Miso");
    add_animal(gs, ANIMAL_CHICK,    0, 44.8f, 34.4f, "Pip");
    add_animal(gs, ANIMAL_CHICK,    1, 45.6f, 35.6f, "Honey");
    add_animal(gs, ANIMAL_BUNNY,    0, 39.2f, 38.6f, "Clover");
    /* Sunberry Farms (West) */
    add_animal(gs, ANIMAL_BUNNY,    1, 22.8f, 28.4f, "Mochi");
    add_animal(gs, ANIMAL_PIGLET,   0, 25.4f, 34.8f, "Truffle");
    add_animal(gs, ANIMAL_SHEEP,    0, 27.6f, 26.8f, "Pebble");
    add_animal(gs, ANIMAL_COW,      0, 28.8f, 38.2f, "Daisy");
    add_animal(gs, ANIMAL_CHICK,    2, 18.2f, 24.4f, "Waffles");
    /* Lotus Lake & Creek (East) */
    add_animal(gs, ANIMAL_DUCK,     0, LM_LAKE_X - 1.5f, LM_LAKE_Y, "Puddle");
    add_animal(gs, ANIMAL_DUCK,     1, LM_LAKE_X + 2.2f, LM_LAKE_Y + 0.8f, "Noodle");
    add_animal(gs, ANIMAL_FROG,     0, 66.2f, 32.6f, "Sprout");
    add_animal(gs, ANIMAL_FROG,     0, 73.8f, 32.4f, "Lily");
    /* Sakura Music Ridge (North-East) */
    add_animal(gs, ANIMAL_ALPACA,   0, 65.4f, 16.4f, "Maple");
    add_animal(gs, ANIMAL_ALPACA,   1, 74.6f, 16.0f, "Cotton");
    add_animal(gs, ANIMAL_CAT,      1, 68.4f, 18.2f, "Boba");
    add_animal(gs, ANIMAL_SHEEP,    1, 63.2f, 13.8f, "Cloud");
    /* Whispering Pine Woods (North-West) */
    add_animal(gs, ANIMAL_FOX,      0, 22.4f, 12.6f, "Willow");
    add_animal(gs, ANIMAL_FOX,      1, 16.8f, 15.2f, "Cinnamon");
    add_animal(gs, ANIMAL_HEDGEHOG, 0, 25.2f, 16.4f, "Acorn");
    /* Starlight Camp Meadow (South) */
    add_animal(gs, ANIMAL_PUP,      1, 46.2f, 52.8f, "Biscuit");
    add_animal(gs, ANIMAL_HEDGEHOG, 0, 52.4f, 51.8f, "Nutmeg");
    add_animal(gs, ANIMAL_BUNNY,    0, 41.8f, 51.2f, "Posy");

    /* 6 Friendly Sanctuary NPCs stationed across our cozy biomes! */
    gs->npcs[0] = (Npc){
        .name = "Mira", .role = "Sanctuary Founder", .id = 0, .hearts = 2,
        .fav_crop = CROP_SUNFLOWER, .fav_recipe = RECIPE_TEA,
        .x = 46.8f, .y = 31.4f, .home_x = 46.8f, .home_y = 31.4f, .tx = 46.8f, .ty = 31.4f,
        .facing = -1.0f, .blink_timer = 2.0f,
        .hat_col = rgb(246, 212, 118), .shirt_col = rgb(98, 168, 112),
        .hair_col = rgb(120, 74, 48),  .skin_col = rgb(252, 220, 192),
        .lines = {
            "Every creature here is family! No taking from them, only kindness.",
            "Press TAB anytime for the full Sanctuary Map -- there are 6 cozy biomes!",
            "Sunny the pup zooms so fast if you toss a ball with F!",
            "Hold Shift to jog down the roads to Lotus Lake or Sakura Ridge!",
        },
    };
    gs->npcs[1] = (Npc){
        .name = "Pip", .role = "Seed Botanist", .id = 1, .hearts = 1,
        .fav_crop = CROP_MUSHROOM, .fav_recipe = RECIPE_SOUP,
        .x = 21.8f, .y = 31.2f, .home_x = 21.8f, .home_y = 31.2f, .tx = 21.8f, .ty = 31.2f,
        .facing = 1.0f, .blink_timer = 3.1f,
        .hat_col = rgb(88, 168, 164), .shirt_col = rgb(198, 224, 178),
        .hair_col = rgb(172, 108, 62), .skin_col = rgb(238, 196, 166),
        .lines = {
            "Welcome to Sunberry Farms! So much sunny space to plant berries & veggies!",
            "Glow Mushrooms love cozy rain days. Press R to summon a gentle shower!",
            "Strawberries and blueberries regrow all season! Magic!",
            "Use keys 1-8 or scroll wheel to pick seeds for the garden beds!",
        },
    };
    gs->npcs[2] = (Npc){
        .name = "Bram", .role = "Plant Baker", .id = 2, .hearts = 1,
        .fav_crop = CROP_PUMPKIN, .fav_recipe = RECIPE_PIE,
        .x = LM_STAND_X, .y = LM_STAND_Y + 2.0f, .home_x = LM_STAND_X, .home_y = LM_STAND_Y + 2.0f,
        .tx = LM_STAND_X, .ty = LM_STAND_Y + 2.0f,
        .facing = -1.0f, .blink_timer = 1.8f,
        .hat_col = rgb(252, 248, 242), .shirt_col = rgb(238, 148, 108),
        .hair_col = rgb(92, 62, 46),   .skin_col = rgb(212, 162, 128),
        .lines = {
            "Fresh carrot soup, berry smoothies, warm pumpkin pie -- all 100% plant joy!",
            "Press C anytime to open the Sanctuary Kitchen and cook cozy dishes!",
            "Truffle the piglet loves sniffing flowers out west in Sunberry Farms!",
            "Sharing freshly baked goods with neighbors keeps the whole village smiling.",
        },
    };
    gs->npcs[3] = (Npc){
        .name = "Lulu", .role = "Meadow Bard", .id = 3, .hearts = 2,
        .fav_crop = CROP_STRAWBERRY, .fav_recipe = RECIPE_SMOOTHIE,
        .x = LM_GAZEBO_X, .y = LM_GAZEBO_Y + 1.8f, .home_x = LM_GAZEBO_X, .home_y = LM_GAZEBO_Y + 1.8f,
        .tx = LM_GAZEBO_X, .ty = LM_GAZEBO_Y + 1.8f,
        .facing = -1.0f, .blink_timer = 2.6f,
        .hat_col = rgb(168, 132, 224), .shirt_col = rgb(246, 222, 152),
        .hair_col = rgb(72, 52, 92),   .skin_col = rgb(248, 212, 186),
        .lines = {
            "Welcome to Sakura Music Ridge! Tap M to start a cozy jam session!",
            "When I play kalimba at sunset, fireflies dance above Lotus Lake.",
            "Tap P to lead a Cozy Parade -- your happiest pals will waddle behind you!",
            "Maple and Cotton the alpacas always hum along from the blossom trees.",
        },
    };
    gs->npcs[4] = (Npc){
        .name = "Otis", .role = "Carpenter", .id = 4, .hearts = 1,
        .fav_crop = CROP_CARROT, .fav_recipe = RECIPE_SOUP,
        .x = 64.2f, .y = 32.0f, .home_x = 64.2f, .home_y = 32.0f, .tx = 64.2f, .ty = 32.0f,
        .facing = 1.0f, .blink_timer = 3.5f,
        .hat_col = rgb(198, 92, 74),  .shirt_col = rgb(120, 148, 198),
        .hair_col = rgb(138, 108, 86), .skin_col = rgb(240, 202, 172),
        .lines = {
            "I built three wooden bridges across Lotus Lake and the winding creek!",
            "All those lanterns light up automatically when golden hour fades to dusk.",
            "We leave wildflowers blooming everywhere so butterflies always have homes.",
            "Press B when you have 25 coins to welcome another rescued friend!",
        },
    };
    gs->npcs[5] = (Npc){
        .name = "Juniper", .role = "Herbalist", .id = 5, .hearts = 1,
        .fav_crop = CROP_CHAMOMILE, .fav_recipe = RECIPE_STEW,
        .x = LM_CAMP_X + 2.4f, .y = LM_CAMP_Y - 1.0f, .home_x = LM_CAMP_X + 2.4f, .home_y = LM_CAMP_Y - 1.0f,
        .tx = LM_CAMP_X + 2.4f, .ty = LM_CAMP_Y - 1.0f,
        .facing = -1.0f, .blink_timer = 2.9f,
        .hat_col = rgb(136, 92, 142), .shirt_col = rgb(98, 152, 128),
        .hair_col = rgb(196, 122, 72), .skin_col = rgb(246, 214, 188),
        .lines = {
            "Welcome to Starlight Meadow! The campfire feels so warm at twilight.",
            "Willow and Cinnamon the fox kits roam north in Whispering Pine Woods!",
            "Glow Stew smells like moss, roasted garlic, and rainy afternoons.",
            "Press F5 anytime to save your sanctuary, though it auto-saves too!",
        },
    };

    init_quests(gs);
}

void advance_quest(GameState *gs, QuestGoal goal, int amount) {
    for (int i = 0; i < MAX_QUESTS; ++i) {
        Quest *q = &gs->quests[i];
        if (q->completed || q->goal != (uint8_t)goal) continue;
        q->progress = (uint16_t)(q->progress + amount);
        if (q->progress >= q->target) {
            q->progress = q->target;
            q->completed = 1;
            char buf[64];
            snprintf(buf, sizeof(buf), "Quest Done: %s! (Q)", q->title);
            push_toast(gs, buf, rgb(255, 232, 108));
            audio_play_sfx(SFX_QUEST, 0.0f);
            burst_sparkles(gs, gs->px, gs->py - 0.5f, 12, rgb(255, 240, 120));
        }
    }
}

void claim_quest(GameState *gs, int idx) {
    if (idx < 0 || idx >= MAX_QUESTS) return;
    Quest *q = &gs->quests[idx];
    if (!q->completed || q->claimed) return;
    q->claimed = 1;
    gs->coins += q->reward_coins;
    gs->hearts += 2;
    gs->npcs[q->npc_id % MAX_NPCS].hearts = (uint8_t)(gs->npcs[q->npc_id % MAX_NPCS].hearts < 5 ? gs->npcs[q->npc_id % MAX_NPCS].hearts + 1 : 5);
    char buf[64];
    snprintf(buf, sizeof(buf), "+%d coins & friendship!", q->reward_coins);
    push_toast(gs, buf, rgb(255, 224, 96));
    burst_hearts(gs, gs->px, gs->py - 0.4f, 6);
    audio_play_sfx(SFX_COIN, 0.05f);
}

void welcome_new_animal(GameState *gs) {
    if (gs->animal_count >= MAX_ANIMALS) {
        push_toast(gs, "Sanctuary is wonderfully full!", rgb(255, 198, 134));
        return;
    }
    if (gs->coins < WELCOME_COST) {
        push_toast(gs, "Need 25 coins to welcome a pal", rgb(255, 178, 168));
        audio_play_sfx(SFX_CLICK, -0.2f);
        return;
    }
    gs->coins -= WELCOME_COST;
    static const AnimalKind order[] = {
        ANIMAL_BUNNY, ANIMAL_PUP, ANIMAL_CAT, ANIMAL_FOX, ANIMAL_ALPACA,
        ANIMAL_PIGLET, ANIMAL_HEDGEHOG, ANIMAL_SHEEP, ANIMAL_CHICK, ANIMAL_COW,
    };
    AnimalKind k = order[gs->welcome_next % (int)(sizeof(order) / sizeof(order[0]))];
    gs->welcome_next++;
    float sx = clampf(gs->px + randf(-1.8f, 1.8f), 4.0f, WORLD_W - 4.0f);
    float sy = clampf(gs->py + randf(-1.4f, 1.4f), 6.0f, WORLD_H - 4.0f);
    if (is_world_blocked(sx, sy)) { sx = 46.0f; sy = 32.0f; }
    add_animal(gs, k, (uint8_t)(gs->welcome_next % 3), sx, sy, NULL);
    Animal *a = &gs->animals[gs->animal_count - 1];
    a->happy_timer = 1.6f;
    burst_hearts(gs, sx, sy - 0.25f, 6);
    burst_sparkles(gs, sx, sy, 10, rgb(255, 240, 140));
    char buf[64];
    snprintf(buf, sizeof(buf), "Welcome home, %s the %s!", a->name, kSpecies[k].name);
    push_toast(gs, buf, rgb(255, 204, 218));
    audio_play_sfx(SFX_QUEST, 0.1f);
}

/* =========================================================================
 * Playful Mini-Games: Fetch, Music Circle, Cozy Parade, Vegan Cooking
 * ========================================================================= */

void throw_fetch_ball(GameState *gs, float wx, float wy) {
    float dx = wx - gs->px;
    float dy = wy - gs->py;
    float d = sqrtf(dx * dx + dy * dy);
    if (d < 0.2f) { dx = gs->p_facing; dy = 0.0f; d = 1.0f; }
    dx /= d; dy /= d;
    float throw_d = clampf(d, 2.5f, 6.2f);
    gs->ball.active      = true;
    gs->ball.carried     = false;
    gs->ball.carrier_idx = -1;
    gs->ball.x           = gs->px;
    gs->ball.y           = gs->py - 0.15f;
    gs->ball.z           = 0.2f;
    gs->ball.vx          = dx * throw_d * 1.4f;
    gs->ball.vy          = dy * throw_d * 1.4f;
    gs->ball.vz          = 3.4f;
    gs->p_action         = 0.3f;
    audio_play_sfx(SFX_FETCH, 0.0f);

    /* Nearest playful land animal (prefers pup / fox / cat / bunny) fetches! */
    int best = -1;
    float best_score = 1e9f;
    for (int i = 0; i < gs->animal_count; ++i) {
        Animal *a = &gs->animals[i];
        if (!a->active || a->kind == ANIMAL_DUCK || a->kind == ANIMAL_FROG) continue;
        a->fetching = 0;
        float dist = sqrtf((a->x - gs->px) * (a->x - gs->px) + (a->y - gs->py) * (a->y - gs->py));
        float bias = (a->kind == ANIMAL_PUP) ? -5.0f : (a->kind == ANIMAL_FOX) ? -3.0f : (a->kind == ANIMAL_CAT || a->kind == ANIMAL_BUNNY) ? -1.5f : 2.0f;
        if (dist + bias < best_score) {
            best_score = dist + bias;
            best = i;
        }
    }
    if (best >= 0) {
        gs->animals[best].fetching = 1;
        gs->animals[best].happy_timer = 0.6f;
        char buf[64];
        snprintf(buf, sizeof(buf), "%s is chasing the ball!", gs->animals[best].name);
        push_toast(gs, buf, rgb(186, 232, 255));
    }
}

void toggle_music_circle(GameState *gs) {
    gs->music_active = !gs->music_active;
    if (gs->music_active) {
        gs->music_timer = 0.0f;
        burst_notes(gs, gs->px, gs->py - 0.3f, 6);
        audio_play_sfx(SFX_MUSIC_CHORD, 0.0f);
        push_toast(gs, "Music Circle! Animals dance!", rgb(216, 186, 255));
        gs->music_played++;
        advance_quest(gs, QGOAL_MUSIC, 1);
    } else {
        push_toast(gs, "Music gently pauses~", rgb(220, 212, 200));
    }
}

void toggle_parade(GameState *gs) {
    gs->parade_active = !gs->parade_active;
    int count = 0;
    for (int i = 0; i < gs->animal_count; ++i) {
        Animal *a = &gs->animals[i];
        if (!a->active || a->kind == ANIMAL_DUCK || a->kind == ANIMAL_FROG) {
            a->in_parade = 0;
            continue;
        }
        if (gs->parade_active && count < 6) {
            a->in_parade = 1;
            a->happy_timer = 0.7f;
            burst_hearts(gs, a->x, a->y - 0.2f, 2);
            count++;
        } else {
            a->in_parade = 0;
        }
    }
    if (gs->parade_active) {
        push_toast(gs, "Cozy Parade! Follow the leader!", rgb(255, 224, 128));
        audio_play_sfx(SFX_QUEST, 0.15f);
    } else {
        push_toast(gs, "Friends wander free again~", rgb(216, 240, 204));
    }
}

bool cook_recipe(GameState *gs, int idx) {
    if (idx < 0 || idx >= RECIPE_COUNT) return false;
    const RecipeInfo *r = &kRecipes[idx];
    if (gs->crop_bag[r->ing1] < r->qty1) {
        push_toast(gs, "Need more veggies/fruit!", rgb(255, 178, 168));
        return false;
    }
    if (r->ing2 >= 0 && gs->crop_bag[r->ing2] < r->qty2) {
        push_toast(gs, "Need second ingredient!", rgb(255, 178, 168));
        return false;
    }
    gs->crop_bag[r->ing1] -= r->qty1;
    if (r->ing2 >= 0) gs->crop_bag[r->ing2] -= r->qty2;
    gs->recipe_bag[idx]++;
    gs->coins += r->sell_value;
    gs->dishes_cooked++;
    burst_sparkles(gs, gs->px, gs->py - 0.35f, 10, rgb(255, 232, 138));
    char buf[64];
    snprintf(buf, sizeof(buf), "Cooked %s! +%d coins", r->name, r->sell_value);
    push_toast(gs, buf, rgb(255, 214, 148));
    audio_play_sfx(SFX_COOK, 0.0f);
    advance_quest(gs, QGOAL_COOK, 1);
    return true;
}

/* =========================================================================
 * Interactions
 * ========================================================================= */

int find_animal_near(const GameState *gs, float wx, float wy, float max_dist) {
    int best = -1;
    float best_d2 = max_dist * max_dist;
    for (int i = 0; i < gs->animal_count; ++i) {
        const Animal *a = &gs->animals[i];
        if (!a->active) continue;
        float dx = a->x - wx;
        float dy = (a->y - 0.12f) - wy;
        float d2 = dx * dx + dy * dy;
        if (d2 < best_d2) { best_d2 = d2; best = i; }
    }
    return best;
}

int find_npc_near(const GameState *gs, float wx, float wy, float max_dist) {
    int best = -1;
    float best_d2 = max_dist * max_dist;
    for (int i = 0; i < MAX_NPCS; ++i) {
        const Npc *n = &gs->npcs[i];
        float dx = n->x - wx;
        float dy = (n->y - 0.15f) - wy;
        float d2 = dx * dx + dy * dy;
        if (d2 < best_d2) { best_d2 = d2; best = i; }
    }
    return best;
}

static void add_animal_love(GameState *gs, Animal *a, int pts) {
    a->love_pts = (uint8_t)(a->love_pts + pts);
    gs->hearts += pts;
    while (a->love_pts >= 3 && a->hearts < 5) {
        a->love_pts -= 3;
        a->hearts++;
        burst_sparkles(gs, a->x, a->y - 0.35f, 8, rgb(255, 212, 232));
        char buf[64];
        snprintf(buf, sizeof(buf), "%s loves you more! (%d/5)", a->name, a->hearts);
        push_toast(gs, buf, rgb(255, 168, 198));
    }
}

bool interact_animal(GameState *gs, int idx, int mode) {
    if (idx < 0 || idx >= gs->animal_count) return false;
    Animal *a = &gs->animals[idx];
    if (!a->active) return false;
    gs->active_animal = idx;
    gs->animal_card_timer = 5.0f;
    a->facing = (gs->px >= a->x) ? 1.0f : -1.0f;
    a->sleep_timer = 0.0f;
    gs->p_action = 0.28f;

    if (mode == TOOL_TREAT) {
        int fav = kSpecies[a->kind].fav_crop;
        int give = -1;
        if (gs->crop_bag[fav] > 0) give = fav;
        else {
            for (int c = 0; c < CROP_COUNT; ++c) {
                if (gs->crop_bag[c] > 0) { give = c; break; }
            }
        }
        if (give < 0) {
            push_toast(gs, "Harvest crops to share treats!", rgb(255, 196, 152));
            return true;
        }
        gs->crop_bag[give]--;
        a->treat_timer = 1.4f;
        a->happy_timer = 1.5f;
        int bonus = (give == fav) ? 3 : 2;
        add_animal_love(gs, a, bonus);
        gs->treats_given++;
        burst_hearts(gs, a->x, a->y - 0.28f, (give == fav) ? 6 : 4);
        burst_sparkles(gs, a->x, a->y - 0.15f, 6, rgb(255, 240, 145));
        char buf[64];
        snprintf(buf, sizeof(buf), "%s loved the %s! %s", a->name, kCrops[give].name, kSpecies[a->kind].sound);
        push_toast(gs, buf, rgb(255, 214, 156));
        audio_play_sfx(SFX_TREAT, 0.0f);
        audio_play_sfx(SFX_ANIMAL_CHIRP, (float)a->kind * 0.04f - 0.18f);
        advance_quest(gs, QGOAL_TREAT, 1);
        return true;
    }

    if (mode == TOOL_BRUSH) {
        a->brush_timer = 1.2f;
        a->happy_timer = 1.2f;
        add_animal_love(gs, a, 2);
        gs->brushes_given++;
        for (int i = 0; i < 8; ++i) {
            spawn_part(gs, PART_BUBBLE, a->x + randf(-0.3f, 0.3f), a->y - randf(0.1f, 0.4f),
                       randf(-0.35f, 0.35f), randf(-0.8f, -0.35f),
                       randf(0.08f, 0.14f), randf(0.55f, 0.95f), rgba(220, 244, 255, 0.85f));
        }
        burst_hearts(gs, a->x, a->y - 0.25f, 3);
        char buf[64];
        snprintf(buf, sizeof(buf), "So fluffy! %s says %s", a->name, kSpecies[a->kind].sound);
        push_toast(gs, buf, rgb(198, 238, 255));
        audio_play_sfx(SFX_BRUSH, 0.0f);
        advance_quest(gs, QGOAL_BRUSH, 1);
        return true;
    }

    /* Gentle Petting! */
    a->happy_timer = 1.25f;
    burst_hearts(gs, a->x, a->y - 0.25f, 4);
    audio_play_sfx(SFX_PET, 0.0f);
    audio_play_sfx(SFX_ANIMAL_CHIRP, (float)a->kind * 0.03f - 0.12f);
    if (a->pet_cooldown <= 0.0f) {
        a->pet_cooldown = 3.5f;
        add_animal_love(gs, a, 1);
        gs->pets_given++;
        advance_quest(gs, QGOAL_PET, 1);
    }
    return true;
}

void start_npc_dialogue(GameState *gs, int npc_idx) {
    if (npc_idx < 0 || npc_idx >= MAX_NPCS) return;
    Npc *n = &gs->npcs[npc_idx];
    gs->dlg_npc  = npc_idx;
    gs->dlg_line = (n->talked_today) ? ((gs->day + npc_idx) % 4) : 0;
    if (!n->talked_today) {
        n->talked_today = 1;
        n->hearts = (uint8_t)(n->hearts < 5 ? n->hearts + 1 : 5);
        gs->hearts++;
        gs->npcs_talked++;
        burst_hearts(gs, n->x, n->y - 0.45f, 3);
        advance_quest(gs, QGOAL_TALK, 1);
    }
    n->wave_timer = 1.2f;
    n->facing = (gs->px >= n->x) ? 1.0f : -1.0f;
    gs->screen = SCREEN_DIALOGUE;
    audio_play_sfx(SFX_TALK, 0.0f);
}

bool gift_npc_favorite(GameState *gs, int npc_idx) {
    if (npc_idx < 0 || npc_idx >= MAX_NPCS) return false;
    Npc *n = &gs->npcs[npc_idx];
    int crop = n->fav_crop;
    if (gs->crop_bag[crop] <= 0) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Grow %s for %s!", kCrops[crop].name, n->name);
        push_toast(gs, buf, rgb(255, 204, 152));
        return false;
    }
    gs->crop_bag[crop]--;
    n->hearts = (uint8_t)(n->hearts < 5 ? n->hearts + 1 : 5);
    gs->coins += 22;
    gs->hearts += 3;
    burst_hearts(gs, n->x, n->y - 0.5f, 6);
    burst_sparkles(gs, n->x, n->y - 0.3f, 8, rgb(255, 236, 128));
    char buf[64];
    snprintf(buf, sizeof(buf), "%s adored the %s! +22", n->name, kCrops[crop].name);
    push_toast(gs, buf, rgb(255, 212, 168));
    audio_play_sfx(SFX_QUEST, 0.05f);
    return true;
}

static bool try_interact_tile(GameState *gs, int tx, int ty) {
    if (tx < 0 || tx >= WORLD_W || ty < 0 || ty >= WORLD_H) return false;
    Tile *t = &gs->tiles[ty][tx];
    float cx = (float)tx + 0.5f;
    float cy = (float)ty + 0.5f;

    /* Clicking near Quest Board or Stand opens their cozy menus! */
    if (is_board_rect(cx, cy)) {
        gs->screen = SCREEN_QUESTS;
        audio_play_sfx(SFX_CLICK, 0.0f);
        return true;
    }
    if (is_stand_rect(cx, cy)) {
        gs->screen = SCREEN_COOKING;
        audio_play_sfx(SFX_CLICK, 0.0f);
        return true;
    }

    if (t->kind == TILE_TILLED) {
        if (t->has_crop && t->stage >= 3) {
            const CropInfo *ci = &kCrops[t->crop_type];
            gs->crop_bag[t->crop_type]++;
            gs->coins += ci->sell_value;
            gs->harvested++;
            burst_sparkles(gs, cx, cy - 0.15f, 10, rgb(255, 238, 128));
            spawn_part(gs, PART_COIN, cx, cy - 0.2f, 0.0f, -1.25f, 0.18f, 0.85f, rgb(255, 212, 64));
            for (int i = 0; i < 5; ++i) {
                spawn_part(gs, PART_LEAF, cx + randf(-0.2f, 0.2f), cy,
                           randf(-0.9f, 0.9f), randf(-1.4f, -0.5f),
                           randf(0.09f, 0.14f), randf(0.55f, 0.9f), ci->accent);
            }
            if (ci->regrows) {
                t->stage = 1;
                t->growth = 0.0f;
                t->watered = gs->raining ? 1 : 0;
            } else {
                t->has_crop = 0;
                t->stage = 0;
                t->growth = 0.0f;
                t->watered = gs->raining ? 1 : 0;
            }
            t->pop = 1.0f;
            gs->p_action = 0.28f;
            audio_play_sfx(SFX_HARVEST, 0.0f);
            advance_quest(gs, QGOAL_HARVEST, 1);
            return true;
        }
        if (t->has_crop && !t->watered) {
            t->watered = 1;
            t->pop = 0.7f;
            burst_water(gs, cx, cy);
            gs->p_action = 0.24f;
            audio_play_sfx(SFX_WATER, 0.0f);
            return true;
        }
        if (!t->has_crop) {
            t->has_crop = 1;
            t->crop_type = (uint8_t)gs->selected_crop;
            t->stage = 0;
            t->growth = 0.0f;
            t->watered = gs->raining ? 1 : 0;
            t->pop = 0.9f;
            burst_dirt(gs, cx, cy);
            gs->p_action = 0.22f;
            audio_play_sfx(SFX_PLANT, 0.0f);
            return true;
        }
        burst_water(gs, cx, cy);
        t->pop = 0.35f;
        audio_play_sfx(SFX_WATER, 0.1f);
        return true;
    }

    if (t->kind == TILE_GRASS && can_farm_tile(gs, tx, ty)) {
        t->kind = TILE_TILLED;
        t->watered = gs->raining ? 1 : 0;
        t->pop = 1.0f;
        burst_dirt(gs, cx, cy);
        gs->p_action = 0.28f;
        audio_play_sfx(SFX_TILL, 0.0f);
        return true;
    }
    return false;
}

bool smart_interact(GameState *gs, float wx, float wy) {
    /* 1) Friendly NPC chat */
    int nidx = find_npc_near(gs, wx, wy, 1.05f);
    if (nidx >= 0) {
        start_npc_dialogue(gs, nidx);
        return true;
    }
    /* 2) Sanctuary Animal (pet / treat / brush based on tool_mode) */
    int aidx = find_animal_near(gs, wx, wy, 1.05f);
    if (aidx >= 0) {
        return interact_animal(gs, aidx, gs->tool_mode);
    }
    /* 3) Tile farming or Landmark */
    return try_interact_tile(gs, (int)floorf(wx), (int)floorf(wy));
}

/* =========================================================================
 * Simulation Update
 * ========================================================================= */

void update_simulation(GameState *gs, float dt) {
    gs->elapsed += dt;
    if (gs->save_flash > 0.0f) gs->save_flash = fmaxf(0.0f, gs->save_flash - dt);
    if (gs->animal_card_timer > 0.0f) gs->animal_card_timer = fmaxf(0.0f, gs->animal_card_timer - dt);
    if (gs->p_action > 0.0f) gs->p_action = fmaxf(0.0f, gs->p_action - dt);
    gs->p_blink -= dt;
    if (gs->p_blink < -0.14f) gs->p_blink = randf(2.4f, 5.2f);

    /* Toasts */
    for (int i = 0; i < MAX_TOASTS; ++i) {
        if (gs->toasts[i].timer > 0.0f) gs->toasts[i].timer -= dt;
    }

    /* Gentle day & season progression (only ticks faster when playing) */
    float day_spd = (gs->screen == SCREEN_PLAYING) ? (1.0f / 180.0f) : 0.0f;
    gs->day_time += dt * day_spd;
    if (gs->day_time >= 1.0f) {
        gs->day_time -= 1.0f;
        gs->day++;
        if ((gs->day - 1) % 7 == 0 && gs->day > 1) {
            gs->season = (gs->season + 1) % SEASON_COUNT;
        }
        for (int i = 0; i < MAX_NPCS; ++i) gs->npcs[i].talked_today = 0;
        save_game(gs);
        gs->save_flash = 2.0f;
        char buf[48];
        snprintf(buf, sizeof(buf), "Dawn of Day %d (auto-saved)", gs->day);
        push_toast(gs, buf, rgb(255, 224, 148));
    }

    bool dusk = (gs->day_time > 0.72f || gs->day_time < 0.12f);
    audio_set_mood(gs->raining, gs->music_active, dusk);

    /* Falling cherry blossoms / autumn leaves / winter snowflakes */
    gs->petal_timer -= dt;
    if (gs->petal_timer <= 0.0f) {
        gs->petal_timer = (gs->season == SEASON_WINTER) ? 0.12f : 0.28f;
        Color pc = (gs->season == SEASON_SPRING) ? rgba(255, 198, 218, 0.85f) :
                   (gs->season == SEASON_SUMMER) ? rgba(255, 244, 168, 0.70f) :
                   (gs->season == SEASON_AUTUMN) ? rgba(242, 134, 62, 0.85f) :
                                                   rgba(244, 250, 255, 0.85f);
        spawn_part(gs, PART_PETAL, randf(1.0f, WORLD_W - 1.0f), randf(0.5f, WORLD_H - 2.0f),
                   randf(-0.45f, 0.55f), randf(0.45f, 1.0f),
                   randf(0.08f, 0.13f), randf(3.0f, 5.0f), pc);
    }

    /* Cozy rain */
    if (gs->raining) {
        gs->rain_timer += dt;
        if (gs->rain_timer > 0.04f) {
            gs->rain_timer = 0.0f;
            for (int i = 0; i < 3; ++i) {
                spawn_part(gs, PART_DROP,
                           randf(1.0f, WORLD_W - 1.0f), randf(0.0f, WORLD_H - 2.0f),
                           -1.6f, 6.8f, 0.09f, 0.55f, rgba(162, 224, 255, 0.72f));
            }
        }
    }

    /* Cottage chimney smoke */
    gs->smoke_timer -= dt;
    if (gs->smoke_timer <= 0.0f) {
        gs->smoke_timer = 0.52f;
        spawn_part(gs, PART_SMOKE, LM_CHIMNEY_X, LM_CHIMNEY_Y - 0.53f,
                   randf(0.14f, 0.34f), randf(-0.62f, -0.40f),
                   randf(0.16f, 0.24f), 2.5f, rgba(250, 246, 240, 0.62f));
    }

    /* Lake & Fountain ripples */
    gs->ripple_timer -= dt;
    if (gs->ripple_timer <= 0.0f) {
        gs->ripple_timer = gs->raining ? 0.14f : 0.55f;
        float rx = LM_LAKE_X + randf(-4.5f, 4.5f);
        float ry = LM_LAKE_Y + randf(-3.0f, 3.0f);
        if (is_pond_oval(rx, ry)) {
            spawn_part(gs, PART_RIPPLE, rx, ry, 0.0f, 0.0f, 0.12f, 1.3f, rgba(235, 250, 255, 0.55f));
        }
        spawn_part(gs, PART_RIPPLE, LM_FOUNTAIN_X + randf(-0.35f, 0.35f), LM_FOUNTAIN_Y - 0.05f + randf(-0.2f, 0.2f),
                   0.0f, 0.0f, 0.09f, 0.9f, rgba(230, 250, 255, 0.65f));
    }

    /* Music circle floating notes */
    if (gs->music_active) {
        gs->music_timer -= dt;
        if (gs->music_timer <= 0.0f) {
            gs->music_timer = 0.75f;
            burst_notes(gs, gs->px, gs->py - 0.35f, 2);
            audio_play_sfx(SFX_MUSIC_CHORD, randf(-0.08f, 0.12f));
        }
    }

    /* Crop growth */
    for (int ty = 0; ty < WORLD_H; ++ty) {
        for (int tx = 0; tx < WORLD_W; ++tx) {
            Tile *t = &gs->tiles[ty][tx];
            if (t->pop > 0.0f) t->pop = fmaxf(0.0f, t->pop - dt * 3.8f);
            if (t->kind == TILE_TILLED) {
                if (gs->raining) t->watered = 1;
                if (t->has_crop && t->watered && t->stage < 3) {
                    float spd = 1.0f / kCrops[t->crop_type].grow_time;
                    if (gs->raining) spd *= 1.35f;
                    t->growth += dt * spd;
                    if (t->growth >= 1.0f) {
                        t->growth = 0.0f;
                        t->stage++;
                        t->pop = 0.9f;
                        if (t->stage == 3) {
                            burst_sparkles(gs, (float)tx + 0.5f, (float)ty + 0.3f, 6, rgb(255, 240, 140));
                        }
                    }
                }
            }
        }
    }

    /* Fetch ball physics */
    if (gs->ball.active && !gs->ball.carried) {
        gs->ball.x += gs->ball.vx * dt;
        gs->ball.y += gs->ball.vy * dt;
        gs->ball.z += gs->ball.vz * dt;
        gs->ball.vz -= 9.5f * dt;
        if (gs->ball.z <= 0.0f) {
            gs->ball.z = 0.0f;
            if (fabsf(gs->ball.vz) > 0.7f) {
                gs->ball.vz = -gs->ball.vz * 0.52f;
                gs->ball.vx *= 0.65f;
                gs->ball.vy *= 0.65f;
            } else {
                gs->ball.vz = 0.0f;
                gs->ball.vx *= 0.85f;
                gs->ball.vy *= 0.85f;
            }
        }
        gs->ball.x = clampf(gs->ball.x, 2.2f, WORLD_W - 2.2f);
        gs->ball.y = clampf(gs->ball.y, 2.8f, WORLD_H - 2.2f);
    }

    /* Animals AI (12 lively species!) */
    int parade_slot = 0;
    for (int i = 0; i < gs->animal_count; ++i) {
        Animal *a = &gs->animals[i];
        if (!a->active) continue;
        if (a->happy_timer > 0.0f)  a->happy_timer  = fmaxf(0.0f, a->happy_timer - dt);
        if (a->brush_timer > 0.0f)  a->brush_timer  = fmaxf(0.0f, a->brush_timer - dt);
        if (a->treat_timer > 0.0f)  a->treat_timer  = fmaxf(0.0f, a->treat_timer - dt);
        if (a->pet_cooldown > 0.0f) a->pet_cooldown = fmaxf(0.0f, a->pet_cooldown - dt);
        a->blink_timer -= dt;
        if (a->blink_timer < -0.15f) a->blink_timer = randf(2.0f, 5.2f);

        /* Pond Duck swims in a gentle figure-8 across Lotus Lake */
        if (a->kind == ANIMAL_DUCK) {
            a->walk_phase += dt * 0.42f;
            float phase = a->walk_phase + (float)a->variant * 2.1f;
            float nx = LM_LAKE_X + sinf(phase) * 3.8f;
            float ny = LM_LAKE_Y + sinf(phase * 2.0f) * 1.6f;
            if (fabsf(nx - a->x) > 0.001f) a->facing = (nx > a->x) ? 1.0f : -1.0f;
            a->x = nx; a->y = ny;
            continue;
        }
        /* Pond Frog hops between Lotus Lake lily pads */
        if (a->kind == ANIMAL_FROG) {
            a->wait_timer -= dt;
            if (a->wait_timer <= 0.0f) {
                a->wait_timer = randf(2.2f, 4.5f);
                static const float pads[6][2] = {
                    {66.2f,32.6f},{67.4f,36.2f},{73.8f,32.4f},
                    {74.6f,36.4f},{68.0f,37.8f},{72.6f,37.6f},
                };
                int pick = (int)(randf01() * 6.0f) % 6;
                a->tx = pads[pick][0]; a->ty = pads[pick][1];
            }
            float dx = a->tx - a->x, dy = a->ty - a->y, d = sqrtf(dx*dx + dy*dy);
            if (d > 0.08f) {
                a->x += dx / d * 2.4f * dt;
                a->y += dy / d * 2.4f * dt;
                a->walk_phase += dt * 11.0f;
                if (fabsf(dx) > 0.01f) a->facing = dx > 0.0f ? 1.0f : -1.0f;
            }
            continue;
        }

        /* Fetch mini-game! */
        if (a->fetching == 1 && gs->ball.active && !gs->ball.carried) {
            float dx = gs->ball.x - a->x, dy = gs->ball.y - a->y;
            float d = sqrtf(dx*dx + dy*dy);
            if (d < 0.48f && gs->ball.z < 0.7f) {
                a->fetching = 2;
                gs->ball.carried = true;
                gs->ball.carrier_idx = i;
                a->happy_timer = 0.8f;
                audio_play_sfx(SFX_ANIMAL_CHIRP, 0.2f);
            } else if (d > 0.05f) {
                a->x += dx / d * 4.1f * dt;
                a->y += dy / d * 4.1f * dt;
                a->walk_phase += dt * 15.0f;
                a->facing = dx >= 0.0f ? 1.0f : -1.0f;
            }
            continue;
        }
        if (a->fetching == 2 && gs->ball.carried && gs->ball.carrier_idx == i) {
            float dx = gs->px - a->x, dy = gs->py - a->y;
            float d = sqrtf(dx*dx + dy*dy);
            gs->ball.x = a->x + a->facing * 0.30f;
            gs->ball.y = a->y - 0.12f;
            gs->ball.z = 0.25f;
            if (d < 0.95f) {
                a->fetching = 0;
                gs->ball.active = false;
                gs->ball.carried = false;
                gs->ball.carrier_idx = -1;
                a->happy_timer = 1.4f;
                add_animal_love(gs, a, 2);
                gs->fetches_played++;
                burst_hearts(gs, a->x, a->y - 0.3f, 5);
                burst_sparkles(gs, a->x, a->y - 0.1f, 8, rgb(255, 236, 128));
                audio_play_sfx(SFX_QUEST, 0.15f);
                advance_quest(gs, QGOAL_FETCH, 1);
            } else {
                a->x += dx / d * 3.8f * dt;
                a->y += dy / d * 3.8f * dt;
                a->walk_phase += dt * 14.0f;
                a->facing = dx >= 0.0f ? 1.0f : -1.0f;
            }
            continue;
        }

        /* Music Circle dance! */
        if (gs->music_active) {
            float dx = gs->px - a->x, dy = gs->py - a->y;
            float d = sqrtf(dx*dx + dy*dy);
            if (d < 7.5f) {
                float target_ang = gs->elapsed * 0.9f + (float)i * 1.1f;
                float tx = gs->px + cosf(target_ang) * 2.2f;
                float ty = gs->py + sinf(target_ang) * 1.6f;
                float gx = tx - a->x, gy = ty - a->y, gd = sqrtf(gx*gx + gy*gy);
                if (gd > 0.2f && !is_world_blocked(a->x + gx/gd*dt*1.8f, a->y + gy/gd*dt*1.8f)) {
                    a->x += gx / gd * 1.8f * dt;
                    a->y += gy / gd * 1.8f * dt;
                }
                a->walk_phase += dt * 11.0f;
                a->facing = (gs->px >= a->x) ? 1.0f : -1.0f;
                a->note_timer -= dt;
                if (a->note_timer <= 0.0f) {
                    a->note_timer = randf(1.2f, 2.5f);
                    burst_notes(gs, a->x, a->y - 0.2f, 1);
                }
                continue;
            }
        }

        /* Cozy Parade! */
        if (gs->parade_active && a->in_parade) {
            parade_slot++;
            float follow_x = gs->px - gs->p_facing * (0.95f * (float)parade_slot);
            float follow_y = gs->py + sinf(gs->elapsed * 2.2f + (float)parade_slot) * 0.3f;
            float dx = follow_x - a->x, dy = follow_y - a->y, d = sqrtf(dx*dx + dy*dy);
            if (d > 0.45f) {
                float spd = clampf(d * 2.2f, 1.4f, 4.0f);
                float nx = a->x + dx / d * spd * dt;
                float ny = a->y + dy / d * spd * dt;
                if (!is_world_blocked(nx, ny)) { a->x = nx; a->y = ny; }
                a->walk_phase += dt * 11.0f;
                a->facing = dx >= 0.0f ? 1.0f : -1.0f;
            }
            continue;
        }

        /* Sleepy afternoon naps (especially kittens & hedgehogs!) */
        if (a->sleep_timer > 0.0f) {
            a->sleep_timer -= dt;
            a->note_timer -= dt;
            if (a->note_timer <= 0.0f) {
                a->note_timer = 1.6f;
                spawn_part(gs, PART_ZZZ, a->x + 0.2f, a->y - 0.35f, 0.15f, -0.45f, 0.14f, 1.6f, rgba(235, 240, 255, 0.85f));
            }
            continue;
        }

        /* Casual meadow wandering */
        float spd = (a->kind == ANIMAL_BUNNY || a->kind == ANIMAL_PUP || a->kind == ANIMAL_FOX) ? 1.45f :
                    (a->kind == ANIMAL_CHICK || a->kind == ANIMAL_HEDGEHOG) ? 1.1f : 0.72f;
        float dx = a->tx - a->x, dy = a->ty - a->y;
        float dist = sqrtf(dx * dx + dy * dy);
        if (dist > 0.14f && a->happy_timer <= 0.1f) {
            float nx = a->x + dx / dist * spd * dt;
            float ny = a->y + dy / dist * spd * dt;
            if (!is_world_blocked(nx, ny)) {
                a->x = nx; a->y = ny;
                a->walk_phase += dt * 8.5f;
                if (fabsf(dx) > 0.01f) a->facing = (dx > 0.0f) ? 1.0f : -1.0f;
            } else {
                a->wait_timer = 0.5f; a->tx = a->x; a->ty = a->y;
            }
        } else {
            a->wait_timer -= dt;
            if (a->wait_timer <= 0.0f) {
                if ((a->kind == ANIMAL_CAT || a->personality == 2) && randf01() < 0.22f) {
                    a->sleep_timer = randf(4.0f, 8.0f);
                    a->note_timer = 0.5f;
                } else {
                    a->wait_timer = randf(1.4f, 4.2f);
                    for (int tries = 0; tries < 8; ++tries) {
                        float cx = clampf(a->x + randf(-4.5f, 4.5f), 4.0f, WORLD_W - 4.0f);
                        float cy = clampf(a->y + randf(-3.5f, 3.5f), 4.5f, WORLD_H - 4.0f);
                        if (!is_world_blocked(cx, cy)) { a->tx = cx; a->ty = cy; break; }
                    }
                }
            }
        }
    }

    /* Friendly NPC gentle strolling */
    for (int i = 0; i < MAX_NPCS; ++i) {
        Npc *n = &gs->npcs[i];
        if (n->wave_timer > 0.0f) n->wave_timer = fmaxf(0.0f, n->wave_timer - dt);
        n->blink_timer -= dt;
        if (n->blink_timer < -0.14f) n->blink_timer = randf(2.2f, 5.0f);

        float dx = n->tx - n->x, dy = n->ty - n->y, d = sqrtf(dx*dx + dy*dy);
        if (d > 0.12f) {
            float nx = n->x + dx / d * 0.9f * dt;
            float ny = n->y + dy / d * 0.9f * dt;
            if (!is_world_blocked(nx, ny)) {
                n->x = nx; n->y = ny;
                n->walk_phase += dt * 7.0f;
                n->facing = dx >= 0.0f ? 1.0f : -1.0f;
            } else {
                n->tx = n->home_x; n->ty = n->home_y;
            }
        } else {
            n->wait_timer -= dt;
            if (n->wait_timer <= 0.0f) {
                n->wait_timer = randf(3.0f, 7.0f);
                float cx = n->home_x + randf(-1.6f, 1.6f);
                float cy = n->home_y + randf(-1.1f, 1.1f);
                if (!is_world_blocked(cx, cy)) { n->tx = cx; n->ty = cy; }
            }
        }
    }

    /* Butterflies */
    for (int i = 0; i < MAX_FLIES; ++i) {
        Butterfly *b = &gs->flies[i];
        b->phase += dt * 14.0f;
        b->angle += sinf(gs->elapsed * 1.1f + (float)i * 2.1f) * dt * 1.8f;
        b->x += cosf(b->angle) * b->speed * dt;
        b->y += sinf(b->angle) * b->speed * dt;
        if (b->x < 2.2f) b->angle = 0.0f;
        if (b->x > WORLD_W - 2.2f) b->angle = (float)M_PI;
        if (b->y < 2.2f) b->angle = (float)M_PI * 0.5f;
        if (b->y > WORLD_H - 2.2f) b->angle = -(float)M_PI * 0.5f;
    }

    /* Particles */
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        Particle *p = &gs->parts[i];
        if (!p->active) continue;
        p->life -= dt;
        if (p->life <= 0.0f) { p->active = false; continue; }
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        if (p->kind == PART_DIRT || p->kind == PART_LEAF) p->vy += 2.6f * dt;
        if (p->kind == PART_PETAL) p->vx += sinf(gs->elapsed * 2.2f + p->rot * 8.0f) * dt * 0.6f;
        if (p->kind == PART_SMOKE) p->size += dt * 0.14f;
        if (p->kind == PART_RIPPLE) p->size += dt * 0.45f;
        if (p->kind == PART_SPARK) p->rot += dt * 4.0f;
    }
}
