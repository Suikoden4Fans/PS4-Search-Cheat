/*
 * ps4_ui.c - menus and questions with the PS4 system dialogs
 *
 * There is no safe way to draw our own menu on top of a running game, so the
 * plugin uses the system's own dialogs. They look the same in every game and
 * need no drawing code:
 *
 *   menu      a message dialog that lists the lines, with the current line
 *             marked by ">" and two buttons: [Select] and [Next]. [Next] (or
 *             the Cancel button of the controller) moves the mark one line
 *             down and the dialog opens again.
 *   input     the system keyboard (IME dialog)
 *   message   message dialog with OK
 *   confirm   message dialog with Yes / No
 *   progress  progress bar dialog with a Cancel button
 *
 * Nothing in this file has been run on a console yet.
 *
 * License: MIT
 */
#include "ps4_glue.h"

#include <Common.h>
#include <orbis/CommonDialog.h>
#include <orbis/ImeDialog.h>
#include <orbis/MsgDialog.h>
#include <orbis/Sysmodule.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "plugin_common.h"

#define TEXT_MAX 1900     /* bytes of text given to a dialog                       */
#define LINES_MAX 15      /* how many lines of text one dialog should have at most */
#define IME_MAX 120       /* longest text the keyboard accepts                     */
#define TITLE_MAX 60

static int32_t g_user;
static bool g_inited;
static void (*g_idle)(void *);
static void *g_idle_arg;
static uint64_t g_last_err_ms;

/* The system may keep looking at these while a dialog is open, so they live as long as the plugin. */
static OrbisMsgDialogParam g_dp;
static OrbisMsgDialogUserMessageParam g_um;
static OrbisMsgDialogButtonsParam g_bp;
static OrbisMsgDialogProgressBarParam g_bar;
static OrbisMsgDialogResult g_res;
static char g_text[TEXT_MAX + 8];
static char g_bar_text[96];

static uint16_t g_ime_buf[IME_MAX + 2];
static uint16_t g_ime_title[TITLE_MAX + 2];
static uint16_t g_ime_hint[2];

void ps4_ui_set_user(int32_t user_id) { g_user = user_id; }

void ps4_ui_set_idle(void (*fn)(void *), void *arg)
{
    g_idle = fn;
    g_idle_arg = arg;
}

static void idle(void)
{
    if (g_idle) g_idle(g_idle_arg);
}

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */
static size_t appendf(char *buf, size_t cap, size_t k, const char *fmt, ...)
{
    if (k >= cap) return k;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + k, cap - k, fmt, ap);
    va_end(ap);
    if (n < 0) return k;
    k += (size_t)n;
    return k >= cap ? cap - 1 : k;
}

/* plain ASCII only: the keyboard and the dialogs get 7 bit text */
static void to_utf16(uint16_t *dst, size_t cap, const char *src)
{
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; i++) {
        const unsigned char c = (unsigned char)src[i];
        dst[i] = (uint16_t)((c >= 32 && c < 127) ? c : '?');
    }
    dst[i] = 0;
}

static void from_utf16(char *dst, size_t cap, const uint16_t *src)
{
    size_t k = 0;
    for (size_t i = 0; src[i] && k + 1 < cap; i++) {
        const uint16_t c = src[i];
        dst[k++] = (char)((c >= 32 && c < 127) ? c : '?');
    }
    dst[k] = 0;
}

static void ensure_init(void)
{
    if (g_inited) return;
    g_inited = true;
    /* "already loaded" and "already initialised" answers are fine: the game may have done this itself */
    const int a = sceSysmoduleLoadModule(ORBIS_SYSMODULE_MESSAGE_DIALOG);
    const int b = sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
    const int c = sceCommonDialogInitialize();
    final_printf("[cheat_search] dialog setup: msg 0x%08x, ime 0x%08x, common 0x%08x\n", (unsigned)a, (unsigned)b, (unsigned)c);
}

static void tell_error(const char *what, int code)
{
    final_printf("[cheat_search] %s failed: 0x%08x\n", what, (unsigned)code);
    const uint64_t now = ps4_now_ms();
    if (g_last_err_ms && now - g_last_err_ms < 5000) return;
    g_last_err_ms = now;
    Notify(TEX_ICON_SYSTEM, "Cheat Search: could not open a dialog (%s, error 0x%08X).\nIs another system dialog open?", what,
           (unsigned)code);
}

static void dialog_param_init(OrbisMsgDialogParam *p)
{
    memset(p, 0, sizeof(*p));
    p->baseParam.size = sizeof(p->baseParam);
    p->baseParam.magic = (uint32_t)(ORBIS_COMMON_DIALOG_MAGIC_NUMBER + (uint64_t)(uintptr_t)&p->baseParam);
    p->size = sizeof(*p);
    p->userId = g_user;
}

/* ------------------------------------------------------------------ */
/* message dialogs                                                     */
/* ------------------------------------------------------------------ */
enum { BTN_NONE = 0, BTN_1 = 1, BTN_2 = 2 };

/*
 * Shows text with the given buttons and waits. Returns BTN_1 or BTN_2, or
 * BTN_NONE if the dialog could not be opened. *odd is set when the dialog was
 * closed without one of the buttons (for example with the Cancel button of a
 * dialog that has custom buttons); the answer is then BTN_2.
 */
static int run_message(const char *text, OrbisMsgDialogButtonType type, const char *b1, const char *b2, bool *odd)
{
    ensure_init();
    if (odd) *odd = false;

    snprintf(g_text, sizeof(g_text), "%s", text ? text : "");

    sceMsgDialogInitialize(); /* an "already initialised" answer is fine */
    dialog_param_init(&g_dp);
    g_dp.mode = ORBIS_MSG_DIALOG_MODE_USER_MSG;
    memset(&g_um, 0, sizeof(g_um));
    g_um.buttonType = type;
    g_um.msg = g_text;
    if (b1) {
        memset(&g_bp, 0, sizeof(g_bp));
        g_bp.msg1 = b1;
        g_bp.msg2 = b2 ? b2 : "";
        g_um.buttonsParam = &g_bp;
    }
    g_dp.userMsgParam = &g_um;

    const int r = sceMsgDialogOpen(&g_dp);
    if (r < 0) {
        tell_error("message", r);
        sceMsgDialogTerminate();
        return BTN_NONE;
    }
    while (sceMsgDialogUpdateStatus() != ORBIS_COMMON_DIALOG_STATUS_FINISHED) {
        idle();
        sceKernelUsleep(10000);
    }
    sceMsgDialogClose();
    memset(&g_res, 0, sizeof(g_res));
    sceMsgDialogGetResult(&g_res);
    sceMsgDialogTerminate();

    if (g_res.buttonId == ORBIS_MSG_DIALOG_BUTTON_ID_BUTTON1) return BTN_1;
    if (g_res.buttonId == ORBIS_MSG_DIALOG_BUTTON_ID_BUTTON2) return BTN_2;
    if (odd) *odd = true;
    return BTN_2;
}

static void ui_message(void *ctx, const char *text)
{
    (void)ctx;
    (void)run_message(text, ORBIS_MSG_DIALOG_BUTTON_TYPE_OK, NULL, NULL, NULL);
}

static int ui_confirm(void *ctx, const char *text)
{
    (void)ctx;
    /* "No" is the button that is selected at first, so a quick press never destroys anything */
    return run_message(text, ORBIS_MSG_DIALOG_BUTTON_TYPE_YESNO_FOCUS_NO, NULL, NULL, NULL) == BTN_1;
}

/* ------------------------------------------------------------------ */
/* menu                                                                */
/* ------------------------------------------------------------------ */
static int count_lines(const char *s)
{
    if (!s || !*s) return 0;
    int n = 1;
    for (; *s; s++)
        if (*s == '\n') n++;
    return n;
}

static void build_menu_text(char *out, size_t cap, const char *title, const char *header, const char *const *items, int n,
                            int cur)
{
    size_t k = 0;
    out[0] = 0;
    if (title && *title) k = appendf(out, cap, k, "%s\n", title);
    const int hl = count_lines(header);
    if (hl) k = appendf(out, cap, k, "%s\n", header);

    int rows = LINES_MAX - (title && *title ? 1 : 0) - hl - 2;
    if (rows < 4) rows = 4;
    if (rows > 9) rows = 9;
    if (rows > n) rows = n;
    int first = cur - rows / 2;
    if (first > n - rows) first = n - rows;
    if (first < 0) first = 0;

    for (int i = first; i < first + rows; i++) k = appendf(out, cap, k, "%s %s\n", i == cur ? ">" : "  ", items[i]);
    (void)appendf(out, cap, k, "(%d of %d)  Select = open,  Next = move down", cur + 1, n);
}

static int ui_menu(void *ctx, const char *title, const char *header, const char *const *items, int n, int *cursor)
{
    (void)ctx;
    if (n <= 0 || !items) return -1;
    int cur = (cursor && *cursor >= 0 && *cursor < n) ? *cursor : 0;
    static char text[TEXT_MAX + 8];
    int quick = 0;

    for (;;) {
        build_menu_text(text, sizeof(text), title, header, items, n, cur);
        const uint64_t t0 = ps4_now_ms();
        bool odd = false;
        const int b = run_message(text, ORBIS_MSG_DIALOG_BUTTON_TYPE_2BUTTONS, "Select", "Next", &odd);
        if (b == BTN_NONE) return -1;
        if (b == BTN_1) {
            if (cursor) *cursor = cur;
            return cur;
        }
        /* BTN_2: move on. A dialog that closes by itself again and again must not make this loop spin. */
        if (odd && ps4_now_ms() - t0 < 150) {
            if (++quick >= 3) {
                final_printf("[cheat_search] dialog keeps closing by itself, giving up\n");
                return -1;
            }
        } else {
            quick = 0;
        }
        cur = (cur + 1) % n;
    }
}

/* ------------------------------------------------------------------ */
/* keyboard                                                            */
/* ------------------------------------------------------------------ */
static int ui_input(void *ctx, const char *title, const char *initial, char *out, size_t cap, bool numeric)
{
    (void)ctx;
    (void)numeric; /* the full keyboard is always used: the number pad may lack "-" and the letters of hex numbers */
    if (!out || cap < 2) return -1;
    ensure_init();

    size_t maxlen = cap - 1;
    if (maxlen > IME_MAX) maxlen = IME_MAX;
    to_utf16(g_ime_buf, IME_MAX + 2, initial ? initial : "");
    to_utf16(g_ime_title, TITLE_MAX + 2, title ? title : "");
    g_ime_hint[0] = 0;

    OrbisImeDialogSetting s;
    memset(&s, 0, sizeof(s));
    s.userId = (uint32_t)g_user;
    s.type = ORBIS_TYPE_DEFAULT;
    s.supportedLanguages = 0;
    s.enterLabel = ORBIS_BUTTON_LABEL_DEFAULT;
    s.inputMethod = ORBIS__DEFAULT;
    s.filter = NULL;
    s.option = 0;
    s.maxTextLength = (uint32_t)maxlen;
    s.inputTextBuffer = (wchar_t *)(void *)g_ime_buf; /* the console wants 16 bit characters */
    s.posx = 960.0f;
    s.posy = 540.0f;
    s.horizontalAlignment = ORBIS_H_CENTER;
    s.verticalAlignment = ORBIS_V_CENTER;
    s.placeholder = (const wchar_t *)(const void *)g_ime_hint;
    s.title = (const wchar_t *)(const void *)g_ime_title;

    const int r = sceImeDialogInit(&s, NULL);
    if (r < 0) {
        tell_error("keyboard", r);
        return -1;
    }

    const uint64_t t0 = ps4_now_ms();
    bool started = false;
    for (;;) {
        const int st = sceImeDialogGetStatus();
        if (st == ORBIS_DIALOG_STATUS_RUNNING) started = true;
        if (st == ORBIS_DIALOG_STATUS_STOPPED) {
            started = true;
            break;
        }
        if (st == ORBIS_DIALOG_STATUS_NONE && !started && ps4_now_ms() - t0 > 3000) break; /* never opened */
        idle();
        sceKernelUsleep(10000);
    }
    OrbisDialogResult res;
    memset(&res, 0, sizeof(res));
    if (started) sceImeDialogGetResult(&res);
    sceImeDialogTerm();

    if (!started || res.endstatus != ORBIS_DIALOG_OK) return -1;
    from_utf16(out, cap, g_ime_buf);
    return 0;
}

/* ------------------------------------------------------------------ */
/* progress                                                            */
/* ------------------------------------------------------------------ */
static bool g_prog_open;
static bool g_prog_cancelled;
static uint64_t g_prog_ms;

static void ui_progress_begin(void *ctx, const char *text)
{
    (void)ctx;
    ensure_init();
    g_prog_open = false;
    g_prog_cancelled = false;
    g_prog_ms = ps4_now_ms();
    snprintf(g_bar_text, sizeof(g_bar_text), "%s", text ? text : "");

    sceMsgDialogInitialize();
    dialog_param_init(&g_dp);
    g_dp.mode = ORBIS_MSG_DIALOG_MODE_PROGRESS_BAR;
    memset(&g_bar, 0, sizeof(g_bar));
    g_bar.barType = ORBIS_MSG_DIALOG_PROGRESSBAR_TYPE_PERCENTAGE_CANCEL;
    g_bar.msg = g_bar_text;
    g_dp.progBarParam = &g_bar;
    const int r = sceMsgDialogOpen(&g_dp);
    if (r < 0) {
        tell_error("progress bar", r);
        sceMsgDialogTerminate();
        return;
    }
    g_prog_open = true;
}

static int ui_progress(void *ctx, int percent)
{
    (void)ctx;
    if (!g_prog_open) return 0;
    if (g_prog_cancelled) return 1;
    const uint64_t now = ps4_now_ms();
    if (now - g_prog_ms < 60) return 0; /* the engine calls this very often */
    g_prog_ms = now;
    idle();
    if (sceMsgDialogUpdateStatus() == ORBIS_COMMON_DIALOG_STATUS_FINISHED) {
        g_prog_cancelled = true; /* the user pressed Cancel */
        return 1;
    }
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    sceMsgDialogProgressBarSetValue(0, (uint32_t)percent);
    return 0;
}

static void ui_progress_end(void *ctx)
{
    (void)ctx;
    if (!g_prog_open) return;
    if (sceMsgDialogUpdateStatus() != ORBIS_COMMON_DIALOG_STATUS_FINISHED) {
        sceMsgDialogClose();
        for (int i = 0; i < 200 && sceMsgDialogUpdateStatus() != ORBIS_COMMON_DIALOG_STATUS_FINISHED; i++) sceKernelUsleep(10000);
    }
    memset(&g_res, 0, sizeof(g_res));
    sceMsgDialogGetResult(&g_res);
    sceMsgDialogTerminate();
    g_prog_open = false;
}

/* ------------------------------------------------------------------ */
static cs_ui_ops g_ui = {NULL, ui_menu, ui_input, ui_message, ui_confirm, ui_progress_begin, ui_progress, ui_progress_end};

const cs_ui_ops *ps4_ui_get_ops(void) { return &g_ui; }
