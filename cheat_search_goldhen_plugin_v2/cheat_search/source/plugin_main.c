/*
 * cheat_search - GoldHEN plugin: a CWCheat style cheat search for the PS4
 *
 * What it does
 *   - Hold the button combo (default: Touchpad + Options for 2 seconds) while a
 *     game is running to open the Cheat Search menu.
 *   - The menu searches the game's memory (known / unknown value, equal,
 *     increased, decreased, changed, unchanged), edits and freezes values,
 *     shows a live hex view, and keeps a list of cheats per game.
 *   - Cheats found this way are saved by the plugin and can be written into
 *     GoldHEN's own cheat file, so the normal GoldHEN cheat menu can switch
 *     them on and off.
 *
 * How it is built
 *   cs_*.c        the engine; it knows nothing about the PS4 and is tested on a PC
 *   ps4_mem.c     reading and writing game memory
 *   ps4_ui.c      the menus (system dialogs)
 *   this file     start-up, controller, pause
 *
 * Nothing in the PS4 files has been run on a console yet.
 *
 * License: see README.md (the build links GPL-3.0 template code)
 */
#include <Common.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cs_core.h"
#include "plugin_common.h"
#include "ps4_glue.h"

#define PLUGIN_NAME "cheat_search"
#define DATA_DIR GOLDHEN_PATH "/cheat_search"
#define JSON_DIR GOLDHEN_PATH "/cheats/json"
#define CONFIG_PATH GOLDHEN_PATH "/cheat_search.ini"

#define START_DELAY_MS 10000u  /* wait before the controller is used: the game sets it up first */
#define PAUSE_MAX_MS (10u * 60u * 1000u) /* a paused game is let go after this long, whatever happens */

attr_public const char *g_pluginName = PLUGIN_NAME;
attr_public const char *g_pluginDesc = "In-game cheat search: find, edit, freeze and save values";
attr_public const char *g_pluginAuth = "cheat_search (MIT)";
attr_public u32 g_pluginVersion = 0x00000100; // 1.00

/* The engine's controller masks are the console's masks. */
_Static_assert(CS_PAD_L3 == ORBIS_PAD_BUTTON_L3 && CS_PAD_R3 == ORBIS_PAD_BUTTON_R3 && CS_PAD_OPTIONS == ORBIS_PAD_BUTTON_OPTIONS &&
                   CS_PAD_UP == ORBIS_PAD_BUTTON_UP && CS_PAD_RIGHT == ORBIS_PAD_BUTTON_RIGHT &&
                   CS_PAD_DOWN == ORBIS_PAD_BUTTON_DOWN && CS_PAD_LEFT == ORBIS_PAD_BUTTON_LEFT &&
                   CS_PAD_L2 == ORBIS_PAD_BUTTON_L2 && CS_PAD_R2 == ORBIS_PAD_BUTTON_R2 && CS_PAD_L1 == ORBIS_PAD_BUTTON_L1 &&
                   CS_PAD_R1 == ORBIS_PAD_BUTTON_R1 && CS_PAD_TRIANGLE == ORBIS_PAD_BUTTON_TRIANGLE &&
                   CS_PAD_CIRCLE == ORBIS_PAD_BUTTON_CIRCLE && CS_PAD_CROSS == ORBIS_PAD_BUTTON_CROSS &&
                   CS_PAD_SQUARE == ORBIS_PAD_BUTTON_SQUARE && CS_PAD_TOUCHPAD == ORBIS_PAD_BUTTON_TOUCH_PAD,
               "button masks differ from the engine's");

/* ------------------------------------------------------------------ */
/* state                                                               */
/* ------------------------------------------------------------------ */
static cs_app *g_app;
static cs_config g_cfg;
static cs_game g_game;
static OrbisPthread g_thread;
static int g_run;          /* the worker keeps going                          */
static int g_worker_done;  /* the worker has left its loop                    */
static int g_menu_open;    /* the menu is on the screen                       */
static int g_pause;        /* hold the game still while the menu is open      */
static uint32_t g_flips;   /* frames the game has shown since the plugin loaded */
static uint64_t g_start_ms;
static bool g_warned_pause;

/* ------------------------------------------------------------------ */
/* pause: hold the game's frame loop while the menu is open            */
/* ------------------------------------------------------------------ */
int32_t sceGnmSubmitAndFlipCommandBuffers(uint32_t count, void *dcbGpuAddrs[], uint32_t *dcbSizesInBytes, void *ccbGpuAddrs[],
                                          uint32_t *ccbSizesInBytes, uint32_t videoOutHandle, uint32_t displayBufferIndex,
                                          uint32_t flipMode, int64_t flipArg);

HOOK_INIT(sceGnmSubmitAndFlipCommandBuffers);
HOOK_INIT(sceVideoOutSubmitFlip);

/*
 * Called by the game's render thread after it has handed a frame to the
 * display. While the menu is open (and pausing is switched on) the thread
 * waits here, so the game does not go on to the next frame. Other threads of
 * the game (sound, loading) are not stopped.
 */
static void pause_gate(void)
{
    __atomic_fetch_add(&g_flips, 1u, __ATOMIC_RELAXED);
    if (!__atomic_load_n(&g_menu_open, __ATOMIC_ACQUIRE) || !__atomic_load_n(&g_pause, __ATOMIC_ACQUIRE)) return;
    const uint64_t t0 = ps4_now_ms();
    while (__atomic_load_n(&g_menu_open, __ATOMIC_ACQUIRE) && __atomic_load_n(&g_pause, __ATOMIC_ACQUIRE)) {
        if (ps4_now_ms() - t0 > PAUSE_MAX_MS) break;
        sceKernelUsleep(4000);
    }
}

int32_t sceGnmSubmitAndFlipCommandBuffers_hook(uint32_t count, void *dcbGpuAddrs[], uint32_t *dcbSizesInBytes, void *ccbGpuAddrs[],
                                               uint32_t *ccbSizesInBytes, uint32_t videoOutHandle, uint32_t displayBufferIndex,
                                               uint32_t flipMode, int64_t flipArg)
{
    const int32_t r = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffers,
                                    int32_t (*)(uint32_t, void **, uint32_t *, void **, uint32_t *, uint32_t, uint32_t, uint32_t, int64_t),
                                    count, dcbGpuAddrs, dcbSizesInBytes, ccbGpuAddrs, ccbSizesInBytes, videoOutHandle,
                                    displayBufferIndex, flipMode, flipArg);
    pause_gate();
    return r;
}

int32_t sceVideoOutSubmitFlip_hook(int32_t handle, int32_t bufferIndex, uint32_t flipMode, int64_t flipArg)
{
    const int32_t r =
        HOOK_CONTINUE(sceVideoOutSubmitFlip, int32_t (*)(int32_t, int32_t, uint32_t, int64_t), handle, bufferIndex, flipMode, flipArg);
    pause_gate();
    return r;
}

/* ------------------------------------------------------------------ */
/* files                                                               */
/* ------------------------------------------------------------------ */

/* creates dir and all folders above it; 0 if it exists afterwards */
static int make_dirs(const char *dir)
{
    char buf[200];
    const size_t n = strlen(dir);
    if (n == 0 || n >= sizeof(buf)) return -1;
    memcpy(buf, dir, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (buf[i] == '/') {
            buf[i] = 0;
            sceKernelMkdir(buf, 0777);
            buf[i] = '/';
        }
    }
    sceKernelMkdir(buf, 0777);
    OrbisKernelStat st;
    memset(&st, 0, sizeof(st));
    return sceKernelStat(dir, &st) == 0 ? 0 : -1;
}

static void copy_field(char *dst, size_t cap, const char *src, size_t srcsize)
{
    size_t n = 0;
    while (n < srcsize && n + 1 < cap && src[n]) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = 0;
}

/* The settings file is written once, so there is something to edit. */
static void write_default_ini(void)
{
    OrbisKernelStat st;
    memset(&st, 0, sizeof(st));
    if (sceKernelStat(CONFIG_PATH, &st) == 0) return; /* there is a file already (maybe unreadable): leave it alone */
    FILE *f = fopen(CONFIG_PATH, "w");
    if (!f) return;
    fputs(cs_config_default_text(), f);
    fclose(f);
}

/* ------------------------------------------------------------------ */
/* the worker                                                          */
/* ------------------------------------------------------------------ */

/* settings that can change while the menu is open */
static void sync_settings(void)
{
    const cs_config *c = cs_app_config(g_app);
    if (!c) return;
    ps4_mem_set_scan_all(c->scan_all);
    __atomic_store_n(&g_pause, c->pause_game ? 1 : 0, __ATOMIC_RELEASE);
}

/* keeps frozen values and switched-on cheats written (also while a dialog is open) */
static void idle_tick(void *arg)
{
    static uint64_t last;
    (void)arg;
    const uint64_t now = ps4_now_ms();
    if (now - last < 16) return;
    last = now;
    cs_app_tick(g_app);
    sync_settings();
}

/* the pad of the user who is playing; -1 if the game has not opened one yet */
static int32_t find_pad(int32_t *user_out)
{
    /*
     * The user service and the pad library are set up by the game. They are not
     * set up here: a second set-up makes the game's own call fail, and some games
     * stop when that happens. Until the game has done it, these calls fail and the
     * caller simply tries again a second later.
     */
    int32_t uid = 0;
    if (sceUserServiceGetForegroundUser(&uid) < 0 || uid <= 0) {
        if (sceUserServiceGetInitialUser(&uid) < 0 || uid <= 0) return -1;
    }
    /* Only look for a pad the game has opened. Opening one here could take it away from the game. */
    const int32_t h = scePadGetHandle(uid, 0, 0);
    if (h < 0) return -1;
    *user_out = uid;
    return h;
}

static void open_menu(void)
{
    sync_settings();
    if (__atomic_load_n(&g_pause, __ATOMIC_ACQUIRE) && __atomic_load_n(&g_flips, __ATOMIC_RELAXED) == 0 && !g_warned_pause) {
        g_warned_pause = true;
        NotifyStatic(TEX_ICON_SYSTEM, "Cheat Search: this game has not shown a frame the plugin could see,\nso pausing may not work.");
    }
    final_printf("[cheat_search] menu opens\n");
    __atomic_store_n(&g_menu_open, 1, __ATOMIC_RELEASE);
    cs_app_run(g_app);
    __atomic_store_n(&g_menu_open, 0, __ATOMIC_RELEASE);
    final_printf("[cheat_search] menu closed\n");
}

static void *worker_main(void *arg)
{
    (void)arg;
    final_printf("[cheat_search] worker started, waiting %u ms for the game to set up\n", START_DELAY_MS);
    for (uint32_t waited = 0; waited < START_DELAY_MS && __atomic_load_n(&g_run, __ATOMIC_ACQUIRE); waited += 100) sceKernelUsleep(100000);

    if (__atomic_load_n(&g_run, __ATOMIC_ACQUIRE)) {
        char keys[128];
        cs_combo_text(keys, sizeof(keys), g_cfg.combo);
        const cs_db *db = cs_app_db(g_app);
        Notify(TEX_ICON_SYSTEM, "Cheat Search is ready.\nHold %s for %u seconds to open it.\n%d saved cheat(s) for this game.", keys,
               (unsigned)((g_cfg.hold_ms + 500u) / 1000u), db ? db->n : 0);
    }

    cs_combo combo;
    cs_combo_init(&combo, g_cfg.combo, g_cfg.hold_ms);
    int32_t pad = -1, user = 0;
    int read_fail = 0;
    uint64_t next_pad_try = 0, last_tick = 0;
    bool armed = false;

    while (__atomic_load_n(&g_run, __ATOMIC_ACQUIRE)) {
        const uint64_t now = ps4_now_ms();
        sync_settings();

        if (!armed && now - g_start_ms >= (uint64_t)g_cfg.apply_delay_s * 1000u) {
            armed = true;
            cs_app_arm(g_app);
            final_printf("[cheat_search] saved cheats are applied from now on\n");
        }
        if (now - last_tick >= 16) {
            last_tick = now;
            cs_app_tick(g_app);
        }

        uint32_t buttons = 0;
        if (pad < 0) {
            if (now >= next_pad_try) {
                next_pad_try = now + 1000;
                pad = find_pad(&user);
                if (pad >= 0) {
                    ps4_ui_set_user(user);
                    final_printf("[cheat_search] controller found (user %d, handle %d)\n", (int)user, (int)pad);
                }
            }
        } else {
            OrbisPadData d;
            memset(&d, 0, sizeof(d));
            if (scePadReadState(pad, &d) == 0 && d.connected) {
                buttons = d.buttons;
                read_fail = 0;
            } else if (++read_fail > 375) { /* 375 rounds of 8 ms = 3 s without a reading: look for the pad again */
                pad = -1;
                read_fail = 0;
            }
        }

        if (cs_combo_update(&combo, buttons, now)) {
            open_menu();
            cs_combo_init(&combo, g_cfg.combo, g_cfg.hold_ms); /* start fresh after the menu */
            last_tick = 0;
        }
        sceKernelUsleep(8000);
    }
    __atomic_store_n(&g_worker_done, 1, __ATOMIC_RELEASE);
    scePthreadExit(NULL);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* plugin entry                                                        */
/* ------------------------------------------------------------------ */
s32 attr_public plugin_load(s32 argc, const char *argv[])
{
    (void)argc;
    (void)argv;
    final_printf("[GoldHEN] <%s\\Ver.0x%08x> %s\n", g_pluginName, g_pluginVersion, __func__);
    final_printf("[GoldHEN] Plugin Author(s): %s\n", g_pluginAuth);
    boot_ver();

    struct proc_info pi;
    memset(&pi, 0, sizeof(pi));
    sys_sdk_proc_info(&pi);
    if (!pi.titleid[0]) {
        final_printf("[cheat_search] no title id, the plugin stays idle\n");
        return 0;
    }

    memset(&g_game, 0, sizeof(g_game));
    copy_field(g_game.titleid, sizeof(g_game.titleid), pi.titleid, sizeof(pi.titleid));
    copy_field(g_game.version, sizeof(g_game.version), pi.version, sizeof(pi.version));
    copy_field(g_game.game_name, sizeof(g_game.game_name), pi.titleid, sizeof(pi.titleid));
    copy_field(g_game.process, sizeof(g_game.process), pi.name, sizeof(pi.name));
    g_game.module_base = pi.base_address;
    g_game.module_size = ps4_module_size_at(pi.base_address);
    snprintf(g_game.data_dir, sizeof(g_game.data_dir), "%s", DATA_DIR);
    snprintf(g_game.json_dir, sizeof(g_game.json_dir), "%s", JSON_DIR);
    g_game.mkdirs = make_dirs;
    final_printf("[cheat_search] game %s version %s, main module 0x%lx + 0x%lx\n", g_game.titleid, g_game.version,
                 (unsigned long)g_game.module_base, (unsigned long)g_game.module_size);

    cs_config_defaults(&g_cfg);
    if (cs_config_load(&g_cfg, CONFIG_PATH) != CS_OK) write_default_ini();
    make_dirs(DATA_DIR);

    if (ps4_mem_init() != 0) {
        NotifyStatic(TEX_ICON_SYSTEM, "Cheat Search: could not read the game's memory map. The plugin stays off.");
        return 0;
    }
    g_app = cs_app_new(ps4_mem_get_ops(), ps4_ui_get_ops(), &g_game, &g_cfg);
    if (!g_app) {
        NotifyStatic(TEX_ICON_SYSTEM, "Cheat Search: out of memory. The plugin stays off.");
        return 0;
    }
    const int lr = cs_app_load(g_app);
    final_printf("[cheat_search] cheat file: %s\n", lr == CS_OK ? "loaded" : cs_strerror(lr));
    ps4_ui_set_idle(idle_tick, NULL);

    g_start_ms = ps4_now_ms();
    g_flips = 0;
    __atomic_store_n(&g_run, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_worker_done, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_pause, g_cfg.pause_game ? 1 : 0, __ATOMIC_RELEASE);

    HOOK32(sceGnmSubmitAndFlipCommandBuffers);
    HOOK32(sceVideoOutSubmitFlip);

    if (scePthreadCreate(&g_thread, NULL, worker_main, NULL, PLUGIN_NAME) != 0) {
        __atomic_store_n(&g_run, 0, __ATOMIC_RELEASE);
        NotifyStatic(TEX_ICON_SYSTEM, "Cheat Search: could not start its thread. The plugin stays off.");
    }
    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char *argv[])
{
    (void)argc;
    (void)argv;
    final_printf("[GoldHEN] <%s\\Ver.0x%08x> %s\n", g_pluginName, g_pluginVersion, __func__);
    if (!g_app) return 0;
    __atomic_store_n(&g_run, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_menu_open, 0, __ATOMIC_RELEASE); /* lets a held game go */
    for (int i = 0; i < 200 && !__atomic_load_n(&g_worker_done, __ATOMIC_ACQUIRE); i++) sceKernelUsleep(10000);
    UNHOOK(sceGnmSubmitAndFlipCommandBuffers);
    UNHOOK(sceVideoOutSubmitFlip);
    return 0;
}

s32 attr_module_hidden module_start(s64 argc, const void *args)
{
    (void)argc;
    (void)args;
    return 0;
}

s32 attr_module_hidden module_stop(s64 argc, const void *args)
{
    (void)argc;
    (void)args;
    return 0;
}
