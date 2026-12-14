/* android_bridge.c — Android JNI bridge for Pocket Tank.
 *
 * Drives the platform-agnostic common/ tank engine, 14M Q4 LLM advisor,
 * software RGB565 renderer, progression saves, and ADPCM/PCM sound mixer
 * directly on Android without SDL or ESP-IDF dependencies. */

#define _DEFAULT_SOURCE
#define _GNU_SOURCE

#include <jni.h>
#include <android/bitmap.h>
#include <android/log.h>

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tank.h"
#include "advisor.h"
#include "advisor_core.h"
#include "render.h"
#include "backgrounds.h"
#include "icons.h"
#include "icons4.h"
#include "progression.h"
#include "version.h"
#include "setup.h"
#include "audio.h"
#include "notice.h"
#include "tank_events.h"
#include "update.h"
#include "passport.h"
#include "tank_link.h"
#include "collection.h"
#include "gift.h"
#include "touch_gate.h"
#include "boot_show.h"
#include "advanced.h"
#include "shelf.h"
#include "battery.h"
#include "octopus.h"

#define LOG_TAG "PocketTankNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#define CONFIRM_MS      20000u
#define BATTERY_VIEW_MS 30000u

/* Touch action constants matching Android MotionEvent */
#define TOUCH_ACTION_DOWN   0
#define TOUCH_ACTION_UP     1
#define TOUCH_ACTION_MOVE   2
#define TOUCH_ACTION_CANCEL 3

extern void net_sim_advance(float dt);
extern bool net_sim_radio_on(void);

/* Core state protected by g_tank_mx */
static pthread_mutex_t g_tank_mx  = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_audio_mx = PTHREAD_MUTEX_INITIALIZER;

static bool g_initialized = false;
static tank_t g_tank;
static bat_t g_bat;

/* Framebuffer & renderer caches (same layout as sim/device) */
static uint16_t g_canvas_buf[TANK_W * TANK_H];
static uint16_t g_scene_buf[TANK_W * TANK_H];
static uint8_t  g_vig_buf[TANK_W * TANK_H];
static uint16_t g_card_buf[RENDER_CARD_W * RENDER_CARD_H];
static uint16_t g_give_buf[GIFT_CARD_W * GIFT_CARD_H];
static uint16_t g_gift_buf[GIFT_CARD_W * GIFT_CARD_H];
static uint32_t g_dirty_buf[RENDER_DIRTY_WORDS];

/* Brain & audio state */
static bool g_llm_available = false;
static bool g_llm_active    = false;
static int16_t *g_sound_bank = NULL;
static bool g_sound_ready    = false;
static bool g_loop_on        = false;
static int  g_prev_sel       = -1;

/* UI / page state */
static int  g_selected_fish   = -1;
static bool g_ui_visible      = true;
static bool g_milestones_view = false;
static bool g_collection_view = false;
static bool g_confirm_view    = false;
static bool g_settings_view   = false;
static bool g_shop_view       = false;
static bool g_updates_view    = false;
static bool g_update_mode     = false;
static bool g_battery_view    = false;
static bool g_ms_back         = false;
static float g_update_clock   = 0.0f;
static int  g_bright          = 100;

/* Battery state (fed from real Android battery) */
static int g_bat_pct   = 100;
static int g_bat_state = BAT_ON_BATTERY;
static uint32_t g_bat_view_ms  = 0;
static uint32_t g_bat_popup_ms = 0;
static float g_bat_acc         = 0.0f;

/* Timing & touch state */
static uint32_t g_last_ms     = 0;
static uint32_t g_confirm_ms  = 0;
static uint32_t g_reset_hold_ms = 0;

static bool g_touch_down      = false;
static bool g_prev_down       = false;
static int  g_touch_x         = 0;
static int  g_touch_y         = 0;
static uint32_t g_press_ms    = 0;
static int  g_press_x         = 0;
static int  g_press_y         = 0;
static bool g_held_page       = false;
static bool g_press_spent     = false;
static bool g_su_press        = false;
static float g_press_fx[N_FISH_MAX];
static float g_press_fy[N_FISH_MAX];

/* Card double-tap guard */
static int g_card_for = -1;
static uint32_t g_card_ms = 0;

/* Device-local settings file (gfx quality, vignette) */
static char g_data_dir[512] = "";

static uint32_t android_entropy(void) {
    uint32_t v = 0;
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        if (fread(&v, sizeof v, 1, f) != 1) v = 0;
        fclose(f);
    }
    return v ? v : ((uint32_t)time(NULL) ^ ((uint32_t)getpid() * 2654435761u));
}

static uint32_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

static void dev_setting_path(const char *key, char *out, size_t n) {
    snprintf(out, n, "%s/dev_%s.bin", g_data_dir, key);
}

static int dev_u8_get(const char *key, int dflt) {
    char p[600];
    dev_setting_path(key, p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return dflt;
    int c = fgetc(f);
    fclose(f);
    return c == EOF ? dflt : c;
}

static void dev_u8_put(const char *key, int v) {
    char p[600];
    dev_setting_path(key, p, sizeof p);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fputc(v & 0xff, f);
    fclose(f);
}

static bool save_device_setting(int what, int v) {
    if (what == SET_TAP_GFX) {
        dev_u8_put("gfx", v);
        return true;
    }
    if (what == SET_TAP_VIG) {
        dev_u8_put("vigoff", !v);
        return true;
    }
    return false;
}

static void card_seen(int sel, uint32_t now_ms) {
    if (sel != g_card_for) {
        g_card_for = sel;
        g_card_ms = now_ms;
    }
}

static bool card_tap_spent(uint32_t press_ms, uint32_t now_ms) {
    int64_t at = (int64_t)g_card_ms * 1000;
    return hold_spent_us_at(&at, (int64_t)press_ms * 1000, (int64_t)now_ms * 1000, TAP_W_US);
}

static void snd_play(int cue, int pitch_q8) {
    if (!g_sound_ready) return;
    pthread_mutex_lock(&g_audio_mx);
    audio_play(cue, pitch_q8, monotonic_ms());
    pthread_mutex_unlock(&g_audio_mx);
}

static int stage_pitch(int fish) {
    if (fish < 0 || fish >= g_tank.n_fish) return AUDIO_PITCH_ONE;
    static const int p[4] = { 320, 282, 256, 230 };
    return p[g_tank.fish[fish].stage & 3];
}

static void on_tank_event(int ev, int fish, void *ud) {
    (void)ud;
    switch (ev) {
        case TEV_TAP:         snd_play(SND_TAP, AUDIO_PITCH_ONE); break;
        case TEV_FEED:        snd_play(SND_FEED, AUDIO_PITCH_ONE); break;
        case TEV_PLOP:        snd_play(SND_PLOP, AUDIO_PITCH_ONE); break;
        case TEV_LIGHT_ON:    snd_play(SND_LIGHT_ON, AUDIO_PITCH_ONE); break;
        case TEV_LIGHT_OFF:   snd_play(SND_LIGHT_OFF, AUDIO_PITCH_ONE); break;
        case TEV_WIPE:        snd_play(SND_WIPE, AUDIO_PITCH_ONE); break;
        case TEV_SNIP:        snd_play(SND_SNIP, AUDIO_PITCH_ONE); break;
        case TEV_EAT:         snd_play(SND_EAT, stage_pitch(fish)); break;
        case TEV_SPOOK:       snd_play(SND_SPOOK, AUDIO_PITCH_ONE); break;
        case TEV_INVESTIGATE: snd_play(SND_INVESTIGATE, stage_pitch(fish)); break;
        case TEV_BUBBLES:     snd_play(SND_BUBBLES, AUDIO_PITCH_ONE); break;
        case TEV_WELCOME:     snd_play(SND_WELCOME, AUDIO_PITCH_ONE); break;
        case TEV_WHEEL_TICK:  snd_play(SND_WHEEL_TICK, AUDIO_PITCH_ONE); break;
        case TEV_CONFIRM:     snd_play(SND_CONFIRM, AUDIO_PITCH_ONE); break;
        case TEV_CRAB_FIND:   snd_play(SND_CRAB_FIND, AUDIO_PITCH_ONE); break;
        case TEV_CRAB_COIN:   snd_play(SND_CRAB_COIN, AUDIO_PITCH_ONE); break;
        default: break;
    }
}

static void init_sound(const char *sounds_path) {
    FILE *f = fopen(sounds_path, "rb");
    if (!f) {
        LOGW("sound: %s not found, running silent", sounds_path);
        return;
    }
    g_sound_bank = (int16_t *)malloc(SND_BANK_BYTES);
    size_t got = g_sound_bank ? fread(g_sound_bank, 1, SND_BANK_BYTES, f) : 0;
    fclose(f);
    if (got != SND_BANK_BYTES) {
        LOGW("sound: size mismatch (%zu vs %u)", got, (unsigned)SND_BANK_BYTES);
        free(g_sound_bank);
        g_sound_bank = NULL;
        return;
    }
    pthread_mutex_lock(&g_audio_mx);
    audio_init(g_sound_bank, SND_BANK_BYTES);
    audio_set_volume(dev_u8_get("vol", 100));
    pthread_mutex_unlock(&g_audio_mx);
    g_sound_ready = true;
    tank_events_set(on_tank_event, NULL);
    LOGI("sound: loaded %u cues (%u KB, %d Hz)",
         (unsigned)SND_COUNT, (unsigned)(SND_BANK_BYTES / 1024), SND_RATE);
}

static bool pill_up(uint32_t now_ms) {
    return !g_milestones_view && !g_collection_view && !g_settings_view && !g_shop_view &&
           !g_battery_view && !g_confirm_view && !setup_active() &&
           ((g_ui_visible && g_selected_fish >= 0) ||
            (!BAT_ON_POWER(g_bat_state) && g_bat_pct <= 10) ||
            (g_bat_popup_ms && now_ms - g_bat_popup_ms < BAT_POPUP_S * 1000u));
}

static void handle_tank_gestures(bool down, int x, int y, int px, int py,
                                 uint32_t held_ms, bool page, bool *held_page) {
    bool modal = page || render_card_over_tank(&g_tank);
    if (down && !modal && !*held_page) {
        tank_touch_drag(&g_tank, (float)x, (float)y);
    }
    if (down && !modal && !*held_page && g_tank.tool == TOOL_HAND &&
        held_ms > 700 && abs(x - px) < 24 && abs(y - py) < 24) {
        int it = tank_decor_hit(&g_tank, (float)px, (float)py);
        if (it >= 0) {
            setup_begin_place(&g_tank, it);
            *held_page = true;
            g_selected_fish = -1;
        }
    }
    if (!down) *held_page = false;
    if (down && !modal && !*held_page && held_ms > 300 && abs(y - py) < 30) {
        tank_touch_hold(&g_tank, (float)x, (float)y);
    }
}

static void process_touch_step(uint32_t now_ms) {
    bool mpress = g_touch_down;
    int mx = g_touch_x;
    int my = g_touch_y;

    if (mpress) tank_handled(&g_tank);
    card_seen(g_selected_fish, now_ms);

    if (mpress && !g_prev_down) {
        g_press_ms = now_ms;
        g_press_x = mx;
        g_press_y = my;
        tank_touch_press(&g_tank);
        for (int i = 0; i < g_tank.n_fish; i++) {
            g_press_fx[i] = g_tank.fish[i].x;
            g_press_fy[i] = g_tank.fish[i].y;
        }
    }

    if (mpress && g_prev_down && g_su_press && !setup_active()) {
        g_press_spent = true;
    }
    g_su_press = mpress && ((g_prev_down && g_su_press) || setup_active());
    bool setup_up = setup_active();

    if (g_update_mode) {
        update_touch((float)mx, (float)my, mpress);
        g_prev_down = mpress;
        return;
    }

    if (setup_up) {
        setup_touch(&g_tank, (float)mx, (float)my, mpress);
        if (!setup_active() && mpress) g_press_spent = true;
    } else if (adv_up() && !g_confirm_view) {
        int r = adv_touch((float)mx, (float)my, mpress, 0);
        if (r == ADV_ACT_BACK) {
            g_settings_view = true;
            render_settings_home();
            g_ms_back = true;
        } else if (r == ADV_ACT_TICK) {
            snd_play(SND_WHEEL_TICK, AUDIO_PITCH_ONE);
        }
    } else if (g_settings_view && !g_confirm_view) {
        int v = 0;
        int r = render_settings_touch(&g_tank, (float)mx, (float)my, mpress, &v);
        if (r == SET_TAP_CLOSE) {
            g_settings_view = false;
            g_milestones_view = true;
            g_ms_back = true;
        } else if (r == SET_TAP_UPDATES) {
            g_settings_view = false;
            g_updates_view = true;
            updates_page_open();
            g_ms_back = true;
        } else if (r == SET_TAP_BRIGHT || r == SET_TAP_BRIGHT_LIVE) {
            g_bright = v;
        } else if (r == SET_TAP_VOLUME || r == SET_TAP_VOLUME_LIVE) {
            pthread_mutex_lock(&g_audio_mx);
            audio_set_volume(v);
            pthread_mutex_unlock(&g_audio_mx);
            if (r == SET_TAP_VOLUME) dev_u8_put("vol", v);
            if (v) snd_play(r == SET_TAP_VOLUME ? SND_CONFIRM : SND_WHEEL_TICK, AUDIO_PITCH_ONE);
        } else if (save_device_setting(r, v)) {
            snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
        }
    } else if (g_updates_view && !g_confirm_view) {
        int r = updates_page_touch((float)mx, (float)my, mpress, (int64_t)now_ms * 1000);
        if (r == UPD_TAP_CLOSE) {
            g_updates_view = false;
            g_settings_view = true;
            render_settings_home();
            render_settings_from_updates(&g_tank);
            g_ms_back = true;
        } else if (r == UPD_TAP_CHECK || r == UPD_TAP_ADD) {
            progression_save(&g_tank);
            g_updates_view = false;
            g_update_mode = true;
            g_update_clock = 0.0f;
            if (r == UPD_TAP_ADD) update_begin_add(g_bat_pct, g_bat_state != BAT_ON_BATTERY);
            else update_begin(g_bat_pct, g_bat_state != BAT_ON_BATTERY);
        }
    }

    bool modal = g_confirm_view || setup_up || g_settings_view || g_shop_view ||
                 g_battery_view || g_updates_view || g_collection_view || g_milestones_view || adv_up();
    if (g_press_spent && mpress) g_held_page = true;
    handle_tank_gestures(mpress, mx, my, g_press_x, g_press_y, now_ms - g_press_ms, modal, &g_held_page);

    if (!mpress && g_prev_down) {
        int dx = mx - g_press_x;
        int dy = my - g_press_y;
        if (!render_critter_shelve_hit(&g_tank, g_selected_fish, (float)g_press_x, (float)g_press_y)) {
            render_critter_shelve_disarm();
        }
        if (g_press_spent) {
            g_press_spent = false;
        } else if (g_confirm_view) {
            int h = g_press_ms > g_confirm_ms
                ? render_reset_tap((float)g_press_x, (float)g_press_y, (float)mx, (float)my) : 0;
            if (h == RESET_EV_PAGE) {
                g_confirm_ms = now_ms;
            } else if (h) {
                g_confirm_view = false;
                if (h > 0) {
                    progression_reset(&g_tank, now_ms + 7);
                    g_selected_fish = -1;
                    notice_sync(&g_tank);
                    setup_begin(&g_tank);
                }
            }
        } else if (setup_up) {
            /* handled by setup_touch */
        } else if (notice_current()) {
            int ef = render_notice_evolve_tap(&g_tank, (float)g_press_x, (float)g_press_y);
            if (notice_dismiss() && !notice_current() && ef >= 0) {
                g_selected_fish = -1;
                setup_begin_evolve_tank(&g_tank, ef);
            }
        } else if (g_battery_view) {
            g_battery_view = false;
        } else if (g_settings_view || g_updates_view || g_ms_back || adv_up()) {
            g_ms_back = false;
        } else if (g_collection_view) {
            int r = render_collection_tap(&g_tank, (float)g_press_x, (float)g_press_y);
            if (r == COLL_TAP_CLOSE) {
                g_collection_view = false;
                render_collection_leave();
                g_milestones_view = true;
            }
        } else if (g_shop_view) {
            int r = render_shop_tap(&g_tank, (float)g_press_x, (float)g_press_y);
            if (r == SHOP_TAP_CLOSE) {
                g_shop_view = false;
                render_shop_leave();
                g_milestones_view = true;
            } else if (r == SHOP_TAP_LAB) {
                g_shop_view = false;
                render_shop_leave();
                setup_begin_lab(&g_tank);
            } else if (r >= SHOP_TAP_BG_USE) {
                int bg = r - SHOP_TAP_BG_USE;
                if (progression_bg_use(&g_tank, bg)) snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
            } else if (r >= SHOP_TAP_BG_BUY) {
                int bg = r - SHOP_TAP_BG_BUY;
                if (progression_bg_buy(&g_tank, bg)) snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
            } else if (r >= SHOP_TAP_PLACE) {
                int item = r - SHOP_TAP_PLACE;
                if (progression_unshelve(&g_tank, item)) {
                    snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
                    if (tank_decor_placeable(item)) {
                        g_shop_view = false;
                        render_shop_leave();
                        setup_begin_place(&g_tank, item);
                    }
                }
            } else if (r >= SHOP_TAP_SHELVE) {
                int item = r - SHOP_TAP_SHELVE;
                if (progression_shelve(&g_tank, item)) snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
            } else if (r >= SHOP_TAP_FRY) {
                int k = r - SHOP_TAP_FRY;
                if (progression_buy_fry(&g_tank, k)) {
                    g_shop_view = false;
                    render_shop_leave();
                }
            } else if (r >= SHOP_TAP_SELL) {
                int item = r - SHOP_TAP_SELL;
                if (progression_sell(&g_tank, item)) snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
            } else if (r >= SHOP_TAP_MOVE) {
                int item = r - SHOP_TAP_MOVE;
                g_shop_view = false;
                render_shop_leave();
                setup_begin_place(&g_tank, item);
            } else if (r == SHOP_TAP_BUY + SHOP_ITEM_LAB) {
                if (progression_lab_buy(&g_tank)) snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
            } else if (r == SHOP_TAP_BUY + SHOP_ITEM_BREED) {
                if (progression_breed_buy(&g_tank)) snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
            } else if (r >= SHOP_TAP_BUY) {
                int item = r - SHOP_TAP_BUY;
                const int had = progression_stage(&g_tank, item);
                if (progression_buy(&g_tank, item)) {
                    snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
                    if (tank_decor_placeable(item) && !had) {
                        g_shop_view = false;
                        render_shop_leave();
                        setup_begin_place(&g_tank, item);
                    }
                }
            }
        } else if (g_milestones_view && abs(dx) >= 40 && abs(dx) > 2 * abs(dy) &&
                   render_milestones_swipe(&g_tank, (float)g_press_x, (float)g_press_y, (float)dx)) {
            /* swiped TANK row */
        } else if (g_milestones_view) {
            int r = render_milestones_tap(&g_tank, (float)g_press_x, (float)g_press_y);
            if (r >= MS_TAP_EVOLVE) {
                g_milestones_view = false;
                g_selected_fish = -1;
                setup_begin_evolve(&g_tank, r - MS_TAP_EVOLVE);
            } else if (r >= MS_TAP_ABOUT) {
                g_milestones_view = false;
                g_selected_fish = -1;
                setup_begin_about(&g_tank, r - MS_TAP_ABOUT);
            } else if (r >= MS_TAP_SELL) {
                int fi = r - MS_TAP_SELL;
                if (progression_sell_fish(&g_tank, fi)) g_selected_fish = -1;
            } else if (r >= MS_TAP_RENAME) {
                g_milestones_view = false;
                g_selected_fish = -1;
                progression_ack_milestones(&g_tank);
                render_milestones_leave();
                setup_begin_rename(&g_tank, r - MS_TAP_RENAME);
            } else if (r == MS_TAP_CLOSE || r == MS_TAP_SETTINGS || r == MS_TAP_SHOP || r == MS_TAP_VISITORS) {
                g_milestones_view = false;
                g_settings_view = (r == MS_TAP_SETTINGS);
                g_shop_view = (r == MS_TAP_SHOP);
                g_collection_view = (r == MS_TAP_VISITORS);
                if (g_settings_view) render_settings_home();
                if (g_collection_view) render_collection_leave();
                progression_ack_milestones(&g_tank);
                render_milestones_leave();
            }
        } else if (now_ms - g_press_ms < 350 && dx * dx + dy * dy < 24 * 24) {
            int best = -1;
            float bd = 38.0f * 38.0f;
            for (int i = 0; i < g_tank.n_fish; i++) {
                float ax = g_press_fx[i] - g_press_x, ay = g_press_fy[i] - g_press_y;
                float bx = g_tank.fish[i].x - g_press_x, by = g_tank.fish[i].y - g_press_y;
                float d2a = ax * ax + ay * ay, d2b = bx * bx + by * by;
                float d2 = d2a < d2b ? d2a : d2b;
                if (d2 < bd) { bd = d2; best = i; }
            }

            if (g_tank.tool != TOOL_HAND) {
                g_selected_fish = -1;
                if (g_tank.tool == TOOL_BREED) {
                    render_breed_tap(&g_tank, (float)g_press_x, (float)g_press_y);
                } else if (render_tool_chip_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                    tank_set_tool(&g_tank, TOOL_HAND);
                }
            } else if (pill_up(now_ms) && RENDER_BAT_HIT(g_press_x, g_press_y)) {
                g_battery_view = true;
                g_bat_view_ms = now_ms;
                g_selected_fish = -1;
            } else if (render_give_modal_step(&g_tank) != RENDER_GM_OFF) {
                render_give_modal_tap(&g_tank, (float)g_press_x, (float)g_press_y);
            } else if (g_selected_fish >= 0 && g_selected_fish < g_tank.n_fish &&
                       render_give_hit(&g_tank, g_selected_fish, (float)g_press_x, (float)g_press_y)) {
                render_give_tap(&g_tank, g_selected_fish);
            } else if (g_selected_fish >= 0 && g_selected_fish < g_tank.n_fish &&
                       render_tools_hit(&g_tank, g_selected_fish, (float)g_press_x, (float)g_press_y) >= 0) {
                int tl = render_tools_hit(&g_tank, g_selected_fish, (float)g_press_x, (float)g_press_y);
                tank_set_tool(&g_tank, g_tank.tool == tl ? TOOL_HAND : tl);
                g_selected_fish = -1;
                if (g_tank.tool == TOOL_BREED) render_breed_tool_up(&g_tank);
            } else if (g_selected_fish >= 0 && g_selected_fish < g_tank.n_fish &&
                       render_next_hit((float)g_press_x, (float)g_press_y)) {
                int was = g_selected_fish;
                g_selected_fish = render_next_fish(&g_tank, g_selected_fish);
                if (g_selected_fish != was) tank_emit(TEV_WHEEL_TICK, -1);
            } else if (render_critter_here(&g_tank, g_selected_fish) &&
                       render_critter_nav_hit(g_selected_fish, (float)g_press_x, (float)g_press_y)) {
                int dir = render_critter_nav_hit(g_selected_fish, (float)g_press_x, (float)g_press_y);
                int was = g_selected_fish;
                g_selected_fish = render_critter_step(&g_tank, g_selected_fish, dir);
                if (g_selected_fish != was) tank_emit(TEV_WHEEL_TICK, -1);
            } else if (render_critter_shelve_hit(&g_tank, g_selected_fish, (float)g_press_x, (float)g_press_y)) {
                int r = render_critter_shelve_tap(&g_tank, g_selected_fish, (float)g_press_x, (float)g_press_y);
                int item = render_crit_item_of_card(g_selected_fish);
                if (r == CRIT_SHELVE_GO && progression_shelve(&g_tank, item)) {
                    snd_play(SND_CONFIRM, AUDIO_PITCH_ONE);
                    g_selected_fish = -1;
                }
            } else if (render_critter_name_hit(&g_tank, g_selected_fish, (float)g_press_x, (float)g_press_y)) {
                int k = render_crit_name_of_card(g_selected_fish);
                g_selected_fish = -1;
                setup_begin_crit_rename(&g_tank, k);
            } else if (g_selected_fish >= 0 &&
                       g_selected_fish != RENDER_CARD_SNAIL &&
                       g_selected_fish != RENDER_CARD_SHRIMP &&
                       g_selected_fish != RENDER_CARD_URCHIN &&
                       g_selected_fish != RENDER_CARD_SEAHORSE &&
                       g_selected_fish != RENDER_CARD_CRAB &&
                       g_selected_fish != RENDER_CARD_OCTOPUS &&
                       RENDER_CARD_HIT(g_press_x, g_press_y)) {
                if (g_selected_fish < g_tank.n_fish &&
                    tank_evo_ready(&g_tank.fish[g_selected_fish]) &&
                    !g_tank.fish[g_selected_fish].away) {
                    if (!card_tap_spent(g_press_ms, now_ms)) {
                        int ef = g_selected_fish;
                        g_selected_fish = -1;
                        setup_begin_evolve_tank(&g_tank, ef);
                    }
                } else {
                    g_milestones_view = true;
                }
            } else if ((g_selected_fish < 0 || g_selected_fish >= g_tank.n_fish) &&
                       render_tool_chip_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                tank_set_tool(&g_tank, TOOL_HAND);
            } else if (g_selected_fish == RENDER_CARD_CRAB &&
                       render_crab_collect_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                tank_crab_tap(&g_tank, g_tank.cr_x);
            } else if (g_selected_fish == RENDER_CARD_OCTOPUS &&
                       render_octo_collect_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                tank_octopus_collect(&g_tank);
            } else if (tank_octopus_find_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                tank_octopus_tap(&g_tank, (float)g_press_x, (float)g_press_y);
            } else if (tank_crab_find_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                tank_crab_tap(&g_tank, (float)g_press_x);
            } else if (best >= 0) {
                g_selected_fish = (best == g_selected_fish) ? -1 : best;
            } else if (tank_snail_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                g_selected_fish = (g_selected_fish == RENDER_CARD_SNAIL) ? -1 : RENDER_CARD_SNAIL;
            } else if (tank_urchin_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                g_selected_fish = (g_selected_fish == RENDER_CARD_URCHIN) ? -1 : RENDER_CARD_URCHIN;
            } else if (tank_crab_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                int taps = tank_crab_tap(&g_tank, (float)g_press_x);
                if (taps == 1) g_selected_fish = (g_selected_fish == RENDER_CARD_CRAB) ? -1 : RENDER_CARD_CRAB;
                else if (taps >= 3 && g_selected_fish == RENDER_CARD_CRAB) g_selected_fish = -1;
            } else if (tank_octopus_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                g_selected_fish = (g_selected_fish == RENDER_CARD_OCTOPUS) ? -1 : RENDER_CARD_OCTOPUS;
            } else if (tank_seahorse_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                g_selected_fish = (g_selected_fish == RENDER_CARD_SEAHORSE) ? -1 : RENDER_CARD_SEAHORSE;
            } else if (tank_shrimp_hit(&g_tank, (float)g_press_x, (float)g_press_y)) {
                int taps = tank_shrimp_tap(&g_tank, (float)g_press_x, (float)g_press_y);
                if (taps == 1) g_selected_fish = (g_selected_fish == RENDER_CARD_SHRIMP) ? -1 : RENDER_CARD_SHRIMP;
                else if (taps >= 3) g_selected_fish = -1;
            } else if (g_selected_fish >= 0) {
                g_selected_fish = -1;
            } else {
                tank_touch_tap(&g_tank, (float)g_press_x, (float)g_press_y);
            }
        } else if (g_tank.tool == TOOL_HAND && g_press_y - tank_glass_top((float)g_press_x) < 60 && dy >= 40) {
            tank_feed(&g_tank, (float)mx, 3);
        }
    }

    g_prev_down = mpress;

    if (g_confirm_view) {
        float hdt = g_reset_hold_ms ? (now_ms - g_reset_hold_ms) / 1000.0f : 0.0f;
        g_reset_hold_ms = now_ms;
        int h = render_reset_hold(mpress && g_press_ms > g_confirm_ms,
                                  (float)g_press_x, (float)g_press_y, (float)mx, (float)my, hdt);
        if (h) render_reset_erasing(h);
        h = render_reset_erase_ready();
        if (h) {
            g_confirm_view = false;
            render_reset_close();
            if (progression_erase_all(&g_tank, now_ms + 11, h == RESET_ANS_ERASE_WIFI, NULL)) {
                g_selected_fish = -1;
                notice_sync(&g_tank);
                setup_begin(&g_tank);
            } else {
                render_reset_open(RESET_PG_REFUSED);
                g_confirm_view = true;
                g_confirm_ms = now_ms;
            }
        }
        if (g_confirm_view && now_ms - g_confirm_ms > CONFIRM_MS &&
            !render_reset_holding() && !render_reset_erase_armed()) {
            g_confirm_view = false;
            render_reset_close();
        }
    } else {
        g_reset_hold_ms = 0;
    }
}

static void sound_frame(uint32_t now_ms, float dt) {
    if (g_llm_available && advisor_core_damaged()) notice_model_damaged();
    notice_tick(&g_tank, dt,
                setup_holds_notices(&g_tank) || g_confirm_view || g_milestones_view ||
                g_collection_view || g_settings_view || g_shop_view || g_battery_view || adv_up());
    int cue = notice_take_cue();
    if (cue >= 0) snd_play(cue, AUDIO_PITCH_ONE);

    bool loop = setup_active() && !setup_is_birth() && setup_page() == SETUP_PG_BUBBLES;
    if (loop != g_loop_on && g_sound_ready) {
        pthread_mutex_lock(&g_audio_mx);
        if (loop) audio_play(SND_BUBBLES_LOOP, AUDIO_PITCH_ONE, now_ms);
        else audio_stop(SND_BUBBLES_LOOP);
        pthread_mutex_unlock(&g_audio_mx);
        g_loop_on = loop;
    }
    if (g_selected_fish >= 0 && g_prev_sel < 0) snd_play(SND_CARD_OPEN, AUDIO_PITCH_ONE);
    if (g_selected_fish < 0 && g_prev_sel >= 0) snd_play(SND_CARD_CLOSE, AUDIO_PITCH_ONE);
    g_prev_sel = g_selected_fish;
}

static void draw_brain_dot(void) {
    uint16_t col = g_llm_active ? 0xFDC0 /* amber: 14M LLM */ : 0x3E98 /* teal: rules */;
    for (int y = 4; y < 10; y++) {
        for (int x = TANK_W - 10; x < TANK_W - 4; x++) {
            g_canvas_buf[y * TANK_W + x] = col;
        }
    }
}

static void step_and_draw(uint32_t now_ms) {
    float dt = g_last_ms ? (now_ms - g_last_ms) / 1000.0f : (1.0f / 60.0f);
    g_last_ms = now_ms;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;

    process_touch_step(now_ms);

    if (g_update_mode) {
        g_update_clock += dt;
        net_sim_advance(dt);
        update_tick(dt);
        render_update(g_canvas_buf, TANK_W, g_update_clock);
        int o = update_outcome();
        if (o) {
            g_update_mode = false;
            net_port_off();
            if (o == UPD_RESTART) notice_updated();
        }
        return;
    }

    g_tank.hold_light = (setup_active() && !setup_is_about()) || g_confirm_view;
    g_tank.ui_cover = g_tank.hold_light || g_milestones_view || g_collection_view ||
                      g_settings_view || g_shop_view || g_battery_view || g_updates_view || adv_up();

    adv_tick(dt);
    tank_tick(&g_tank, dt, g_llm_active ? advisor_llm : advisor_rules);

    g_bat_acc += dt;
    if (g_bat_acc >= 1.0f) {
        if (battery_tick(&g_bat, clock_port_now_unix(), g_bat_acc, g_bat_pct, g_bat_state) > 0) {
            g_bat_popup_ms = now_ms;
        }
        g_bat_acc = 0.0f;
    }
    if (g_battery_view && now_ms - g_bat_view_ms > BATTERY_VIEW_MS) {
        g_battery_view = false;
    }

    progression_tick(&g_tank, dt);

    if (!g_confirm_view) {
        int nb = setup_poll_birth(&g_tank);
        if (nb >= 0) {
            g_selected_fish = -1;
            g_milestones_view = false;
            g_collection_view = false;
            snd_play(SND_ARRIVAL, AUDIO_PITCH_ONE);
        }
    }
    {
        int rf = setup_take_renamed();
        if (rf >= 0) {
            g_milestones_view = true;
            render_milestones_show_fish(&g_tank, rf);
        }
    }
    {
        int rk = setup_take_crit_renamed();
        if (rk >= 0 && render_critter_here(&g_tank, render_card_of_crit_name(rk))) {
            g_selected_fish = render_card_of_crit_name(rk);
        }
    }

    sound_frame(now_ms, dt);

    if (adv_up()) {
        adv_render(g_canvas_buf, TANK_W);
    } else if (setup_lab_black()) {
        render_lab_page(&g_tank, g_canvas_buf, TANK_W, g_tank.clock);
    } else if (setup_evo_black()) {
        render_evo_held(&g_tank, g_canvas_buf, TANK_W, g_tank.clock);
    } else if (setup_is_about()) {
        render_keeper_about(&g_tank, g_canvas_buf, TANK_W, g_tank.clock);
    } else if (g_collection_view) {
        render_collection(&g_tank, g_canvas_buf, TANK_W);
    } else if (g_milestones_view) {
        render_milestones(&g_tank, g_canvas_buf, TANK_W);
    } else if (g_settings_view) {
        render_gfx_settle(&g_tank, g_canvas_buf, TANK_W);
        render_settings(&g_tank, g_canvas_buf, TANK_W, g_bright, audio_volume());
    } else if (g_updates_view) {
        render_updates_page(g_canvas_buf, TANK_W);
    } else if (g_shop_view) {
        render_shop(&g_tank, g_canvas_buf, TANK_W);
    } else {
        render_tank(&g_tank, g_canvas_buf, TANK_W);
        render_sd_toast(&g_tank, g_canvas_buf, TANK_W);
        if (g_ui_visible) {
            draw_brain_dot();
            {
                static uint8_t gen;
                static bool seen;
                if (seen && g_tank.roster_shift != gen && g_selected_fish >= 0 && g_selected_fish < N_FISH_MAX) {
                    int r = g_tank.removed_slot;
                    if ((uint8_t)(gen + 1) != g_tank.roster_shift || r < 0 || g_selected_fish == r) {
                        g_selected_fish = -1;
                    } else if (g_selected_fish > r) {
                        g_selected_fish--;
                    }
                }
                gen = g_tank.roster_shift;
                seen = true;
            }
            if (g_selected_fish >= 0) {
                render_stats_card(&g_tank, g_selected_fish, g_canvas_buf, TANK_W);
            }
            if (!g_battery_view) {
                render_tool_chip(&g_tank, g_selected_fish, g_canvas_buf, TANK_W);
                render_breed_card(&g_tank, g_canvas_buf, TANK_W);
            }
        }
        if (g_battery_view) {
            bat_info_t bi;
            battery_info(&g_bat, clock_port_now_unix(), g_bat_pct,
                         3500 + g_bat_pct * 7, g_bat_state, &bi);
            render_battery_info(g_canvas_buf, TANK_W, &bi, g_tank.clock);
        } else if (pill_up(now_ms)) {
            render_battery(g_canvas_buf, TANK_W, g_bat_pct / 100.0f, g_bat_state, g_tank.clock);
        }
        const notice_t *nt = notice_current();
        if (nt) {
            render_notice(&g_tank, g_canvas_buf, TANK_W, nt->kind, nt->fish, nt->bit,
                          1.0f - nt->age / NOTICE_UP_S);
        }
        render_give_modal(&g_tank, g_canvas_buf, TANK_W);
    }

    if (setup_active() && !setup_is_about() && !setup_lab_black() && !setup_evo_black()) {
        render_setup(&g_tank, g_canvas_buf, TANK_W, g_tank.clock);
    }
    if (g_confirm_view) {
        render_reset_prompt(g_canvas_buf, TANK_W, 1.0f - (now_ms - g_confirm_ms) / (float)CONFIRM_MS);
    }
}

/* =========================== JNI Exports =========================== */

JNIEXPORT jint JNICALL
Java_com_pockettank_app_NativeTank_nativeGetWidth(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    return TANK_W;
}

JNIEXPORT jint JNICALL
Java_com_pockettank_app_NativeTank_nativeGetHeight(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    return TANK_H;
}

JNIEXPORT jint JNICALL
Java_com_pockettank_app_NativeTank_nativeGetAudioRate(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    return SND_RATE;
}

JNIEXPORT jboolean JNICALL
Java_com_pockettank_app_NativeTank_nativeInit(
    JNIEnv *env, jobject thiz,
    jstring jDataDir, jstring jModelPath, jstring jTokPath, jstring jSoundsPath
) {
    (void)thiz;
    const char *data_dir   = (*env)->GetStringUTFChars(env, jDataDir, NULL);
    const char *model_path = (*env)->GetStringUTFChars(env, jModelPath, NULL);
    const char *tok_path   = (*env)->GetStringUTFChars(env, jTokPath, NULL);
    const char *snd_path   = (*env)->GetStringUTFChars(env, jSoundsPath, NULL);

    pthread_mutex_lock(&g_tank_mx);
    if (g_initialized) {
        g_last_ms = monotonic_ms();
        pthread_mutex_unlock(&g_tank_mx);
        (*env)->ReleaseStringUTFChars(env, jDataDir, data_dir);
        (*env)->ReleaseStringUTFChars(env, jModelPath, model_path);
        (*env)->ReleaseStringUTFChars(env, jTokPath, tok_path);
        (*env)->ReleaseStringUTFChars(env, jSoundsPath, snd_path);
        return JNI_TRUE;
    }

    snprintf(g_data_dir, sizeof g_data_dir, "%s", data_dir);
    mkdir(g_data_dir, 0700);

    /* Route all persist_port_sim / net_port_sim paths into Android app filesDir */
    char buf[600];
    setenv("HOME", g_data_dir, 1);
    snprintf(buf, sizeof buf, "%s/tank.sav", g_data_dir);
    setenv("POCKET_TANK_SAVE", buf, 1);
    snprintf(buf, sizeof buf, "%s/storage.bin", g_data_dir);
    setenv("POCKET_TANK_STORAGE", buf, 1);
    snprintf(buf, sizeof buf, "%s/frame", g_data_dir);
    mkdir(buf, 0700);
    setenv("POCKET_TANK_FRAME", buf, 1);
    snprintf(buf, sizeof buf, "%s/wifi.txt", g_data_dir);
    setenv("POCKET_TANK_WIFI", buf, 1);
    snprintf(buf, sizeof buf, "%s/board_code.txt", g_data_dir);
    setenv("POCKET_TANK_BOARD_CODE_FILE", buf, 1);

    tank_entropy = android_entropy;
    tank_init(&g_tank, monotonic_ms() + 7u);
    battery_init(&g_bat, NULL);

    render_set_gfx_level(dev_u8_get("gfx", RENDER_GFX_HIGH));
    render_set_vignette(dev_u8_get("vigoff", 0) != 1);

    shelf_boot(clock_port_now_unix());
    progression_boot(&g_tank);
    progression_shelf_settle(&g_tank);
    notice_sync(&g_tank);

    init_sound(snd_path);

    if (progression_setup_pending()) {
        setup_begin(&g_tank);
    }

    g_llm_available = advisor_llm_init(model_path, tok_path);
    g_llm_active = g_llm_available;
    LOGI("Pocket Tank init done: %d fish, LLM=%s, version=%s",
         g_tank.n_fish, g_llm_available ? "14M Q4 active" : "rules fallback", PT_RELEASE);

    render_set_scene_cache(g_scene_buf);
    render_set_vignette_cache(g_vig_buf);
    render_set_card_cache(g_card_buf);
    render_set_modal_cache(g_give_buf, g_gift_buf);
    render_set_dirty_mask(g_dirty_buf);

    g_last_ms = monotonic_ms();
    g_initialized = true;
    pthread_mutex_unlock(&g_tank_mx);

    (*env)->ReleaseStringUTFChars(env, jDataDir, data_dir);
    (*env)->ReleaseStringUTFChars(env, jModelPath, model_path);
    (*env)->ReleaseStringUTFChars(env, jTokPath, tok_path);
    (*env)->ReleaseStringUTFChars(env, jSoundsPath, snd_path);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_pockettank_app_NativeTank_nativeStepAndRender(
    JNIEnv *env, jobject thiz, jobject jBitmap, jint batPct, jboolean charging
) {
    (void)thiz;
    AndroidBitmapInfo info;
    if (AndroidBitmap_getInfo(env, jBitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS) return;
    if (info.format != ANDROID_BITMAP_FORMAT_RGB_565 ||
        info.width != TANK_W || info.height != TANK_H) {
        return;
    }

    pthread_mutex_lock(&g_tank_mx);
    if (!g_initialized) {
        pthread_mutex_unlock(&g_tank_mx);
        return;
    }

    g_bat_pct = batPct < 0 ? 0 : (batPct > 100 ? 100 : batPct);
    if (charging) {
        g_bat_state = (g_bat_pct >= 100) ? BAT_FULL : BAT_CHARGING;
    } else {
        g_bat_state = BAT_ON_BATTERY;
    }

    step_and_draw(monotonic_ms());

    void *pixels = NULL;
    if (AndroidBitmap_lockPixels(env, jBitmap, &pixels) == ANDROID_BITMAP_RESULT_SUCCESS && pixels) {
        uint8_t *dst = (uint8_t *)pixels;
        const size_t row_bytes = (size_t)TANK_W * sizeof(uint16_t);
        if (info.stride == row_bytes) {
            memcpy(dst, g_canvas_buf, (size_t)TANK_W * TANK_H * sizeof(uint16_t));
        } else {
            for (int y = 0; y < TANK_H; y++) {
                memcpy(dst + (size_t)y * info.stride, g_canvas_buf + (size_t)y * TANK_W, row_bytes);
            }
        }
        AndroidBitmap_unlockPixels(env, jBitmap);
    }

    pthread_mutex_unlock(&g_tank_mx);
}

JNIEXPORT void JNICALL
Java_com_pockettank_app_NativeTank_nativeTouch(
    JNIEnv *env, jobject thiz, jint action, jint x, jint y
) {
    (void)env; (void)thiz;
    if (x < 0) x = 0;
    if (x >= TANK_W) x = TANK_W - 1;
    if (y < 0) y = 0;
    if (y >= TANK_H) y = TANK_H - 1;

    pthread_mutex_lock(&g_tank_mx);
    if (!g_initialized) {
        pthread_mutex_unlock(&g_tank_mx);
        return;
    }
    uint32_t now = monotonic_ms();
    g_touch_x = x;
    g_touch_y = y;
    if (action == TOUCH_ACTION_DOWN) {
        g_touch_down = true;
        process_touch_step(now);
    } else if (action == TOUCH_ACTION_MOVE) {
        g_touch_down = true;
    } else if (action == TOUCH_ACTION_UP || action == TOUCH_ACTION_CANCEL) {
        g_touch_down = false;
        process_touch_step(now);
    }
    pthread_mutex_unlock(&g_tank_mx);
}

JNIEXPORT jint JNICALL
Java_com_pockettank_app_NativeTank_nativeRenderAudio(
    JNIEnv *env, jobject thiz, jshortArray jOut, jint nSamples
) {
    (void)thiz;
    if (!g_sound_ready || nSamples <= 0) return 0;
    jsize cap = (*env)->GetArrayLength(env, jOut);
    int count = nSamples < cap ? nSamples : (int)cap;
    jshort *buf = (*env)->GetShortArrayElements(env, jOut, NULL);
    if (!buf) return 0;

    pthread_mutex_lock(&g_audio_mx);
    int live = audio_render((int16_t *)buf, count);
    pthread_mutex_unlock(&g_audio_mx);

    (*env)->ReleaseShortArrayElements(env, jOut, buf, 0);
    return live;
}

JNIEXPORT void JNICALL
Java_com_pockettank_app_NativeTank_nativeSave(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    pthread_mutex_lock(&g_tank_mx);
    if (g_initialized) {
        progression_save(&g_tank);
    }
    pthread_mutex_unlock(&g_tank_mx);
}

JNIEXPORT void JNICALL
Java_com_pockettank_app_NativeTank_nativeOnResume(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    pthread_mutex_lock(&g_tank_mx);
    if (g_initialized) {
        g_last_ms = monotonic_ms();
        g_touch_down = false;
        g_prev_down = false;
        tank_handled(&g_tank);
    }
    pthread_mutex_unlock(&g_tank_mx);
}

JNIEXPORT jboolean JNICALL
Java_com_pockettank_app_NativeTank_nativeFeed(JNIEnv *env, jobject thiz, jfloat normX, jint count) {
    (void)env; (void)thiz;
    jboolean fed = JNI_FALSE;
    pthread_mutex_lock(&g_tank_mx);
    if (g_initialized && !g_confirm_view && !setup_active() &&
        !g_milestones_view && !g_collection_view && !g_shop_view &&
        !g_settings_view && !g_updates_view && !g_battery_view && !adv_up()) {
        float fx;
        if (normX < 0.0f) {
            fx = tank_randf(&g_tank, TANK_W * 0.18f, TANK_W * 0.82f);
        } else {
            if (normX > 1.0f) normX = 1.0f;
            fx = normX * TANK_W;
        }
        int n = count <= 0 ? 3 : (count > 8 ? 8 : count);
        tank_handled(&g_tank);
        tank_feed(&g_tank, fx, n);
        fed = JNI_TRUE;
    }
    pthread_mutex_unlock(&g_tank_mx);
    return fed;
}

JNIEXPORT void JNICALL
Java_com_pockettank_app_NativeTank_nativeFeedCenter(JNIEnv *env, jobject thiz) {
    Java_com_pockettank_app_NativeTank_nativeFeed(env, thiz, -1.0f, 3);
}

JNIEXPORT void JNICALL
Java_com_pockettank_app_NativeTank_nativeToggleLight(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    pthread_mutex_lock(&g_tank_mx);
    if (g_initialized) {
        tank_toggle_light(&g_tank);
    }
    pthread_mutex_unlock(&g_tank_mx);
}

JNIEXPORT void JNICALL
Java_com_pockettank_app_NativeTank_nativeToggleMilestones(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    pthread_mutex_lock(&g_tank_mx);
    if (g_initialized && !g_confirm_view && !setup_active()) {
        bool opening = !g_milestones_view;
        g_shop_view = false; render_shop_leave();
        g_settings_view = false;
        g_collection_view = false; render_collection_leave();
        g_updates_view = false;
        g_battery_view = false;
        g_selected_fish = -1;
        g_milestones_view = opening;
        if (!opening) {
            progression_ack_milestones(&g_tank);
            render_milestones_leave();
        }
    }
    pthread_mutex_unlock(&g_tank_mx);
}

JNIEXPORT void JNICALL
Java_com_pockettank_app_NativeTank_nativeToggleShop(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    pthread_mutex_lock(&g_tank_mx);
    if (g_initialized && !g_confirm_view && !setup_active()) {
        bool opening = !g_shop_view;
        if (g_milestones_view) {
            progression_ack_milestones(&g_tank);
            render_milestones_leave();
        }
        g_milestones_view = false;
        g_settings_view = false;
        g_collection_view = false; render_collection_leave();
        g_updates_view = false;
        g_battery_view = false;
        g_selected_fish = -1;
        g_shop_view = opening;
        if (!opening) render_shop_leave();
    }
    pthread_mutex_unlock(&g_tank_mx);
}

JNIEXPORT jboolean JNICALL
Java_com_pockettank_app_NativeTank_nativeToggleBrain(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    pthread_mutex_lock(&g_tank_mx);
    if (g_initialized && g_llm_available) {
        g_llm_active = !g_llm_active;
    }
    jboolean active = g_llm_active ? JNI_TRUE : JNI_FALSE;
    pthread_mutex_unlock(&g_tank_mx);
    return active;
}

JNIEXPORT void JNICALL
Java_com_pockettank_app_NativeTank_nativeOpenReset(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    pthread_mutex_lock(&g_tank_mx);
    if (g_initialized && !g_confirm_view) {
        render_reset_open(RESET_PG_CHOOSE);
        g_confirm_view = true;
        g_confirm_ms = monotonic_ms();
        g_selected_fish = -1;
        g_milestones_view = false;
        g_collection_view = false;
        g_settings_view = false;
        g_shop_view = false;
        render_shop_leave();
    }
    pthread_mutex_unlock(&g_tank_mx);
}

JNIEXPORT jboolean JNICALL
Java_com_pockettank_app_NativeTank_nativeIsLlmActive(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    pthread_mutex_lock(&g_tank_mx);
    jboolean active = g_llm_active ? JNI_TRUE : JNI_FALSE;
    pthread_mutex_unlock(&g_tank_mx);
    return active;
}

JNIEXPORT jboolean JNICALL
Java_com_pockettank_app_NativeTank_nativeHandleBack(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    pthread_mutex_lock(&g_tank_mx);
    bool handled = false;
    if (g_initialized) {
        if (g_confirm_view) {
            g_confirm_view = false;
            render_reset_close();
            handled = true;
        } else if (g_updates_view) {
            g_updates_view = false;
            g_settings_view = true;
            render_settings_home();
            handled = true;
        } else if (g_settings_view) {
            g_settings_view = false;
            g_milestones_view = true;
            handled = true;
        } else if (g_shop_view) {
            g_shop_view = false;
            render_shop_leave();
            handled = true;
        } else if (g_collection_view) {
            g_collection_view = false;
            render_collection_leave();
            g_milestones_view = true;
            handled = true;
        } else if (g_milestones_view) {
            g_milestones_view = false;
            progression_ack_milestones(&g_tank);
            render_milestones_leave();
            handled = true;
        } else if (g_battery_view) {
            g_battery_view = false;
            handled = true;
        } else if (g_selected_fish >= 0) {
            g_selected_fish = -1;
            handled = true;
        } else if (g_tank.tool != TOOL_HAND) {
            tank_set_tool(&g_tank, TOOL_HAND);
            handled = true;
        }
    }
    pthread_mutex_unlock(&g_tank_mx);
    return handled ? JNI_TRUE : JNI_FALSE;
}
