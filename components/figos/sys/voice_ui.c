// Talking to the phone (core/companion.c sends it): a question for Gemini from quick settings, a voice reply to a
// notification, and a written reply on its way. One flow for the three, as Wear's: listening (the bars are the mic's level) →
// sending → what the phone said, or what went wrong and one way on. Nothing says "sent" before the phone has.
// The state is in PSRAM and goes with the screen; a reply still on its way when the screen goes is told about only if it fails.
#include "voice_ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "companion.h"
#include "esp_heap_caps.h"
#include "fig_dialog.h"
#include "fig_err.h"
#include "fig_gfx.h"
#include "fig_loading.h"
#include "fig_notify.h"
#include "fig_os.h"
#include "fig_textview.h"
#include "fig_device.h"
#include "fig_phone.h"
#include "fig_wasm.h"
#include "figos.h"
#include "phone_ui.h"
#include "voice_clip.h"
#include "voice_cmd.h"
#include "widgets.h"

#define C FIG_REF_C
#define NBARS 9
#define BAR_W 14.0f
#define BAR_GAP 14.0f
#define BAR_MAX 116.0f
#define MID 206.0f                       // the middle of the bars, and of the loading indicator
#define ASK_CAP_S 15.0f
#define REPLY_CAP_S 20.0f
#define SILENCE_S 1.5f                   // a question ends when this much follows it
#define NOTHING_S 7.0f                   // nobody spoke
#define SPOKE_S 0.25f                    // words, by the meter
#define OVER 0.2f                        // … this much over the room's own level
#define DO_S 0.9f                        // a command that leaves this screen: said first, done this long after
#define GLOW_Y 320                       // the light along the bottom stays under this line

enum { ASK, REPLY, TEXT, WORDS };         // WORDS: what was said, written down for an app
enum { LISTEN, WAIT, ANSWER, WRONG };
typedef struct {
    uint8_t what, stage;
    uint32_t key;
    char text[128];                      // the written reply, or a question in words (sent again as it is)
    double t0;
    float bars[NBARS], barAt, floor, spoke, quiet;
    int secs;                            // whole seconds listened: the still part redraws once a second
    cp_err_t err;
    fig_textview_t *tv;
    uint32_t shown;                      // the answer's version in the text view
    float glow;                          // the bottom light's strength, 0…1: the mic's level, smoothed
    uint8_t act;                         // a command still to do (vcmd_kind_t): open, close, home
    const fig_app_t *app;                // … its app (NULL: Settings, or all of them)
    double due;
} ui_t;
static ui_t *V;
static fig_screen_t *askS;               // Gemini's screen (its touches are the text view's while an answer shows): made
                                         // once and kept, since nav holds a screen's address while a finger is on it
static void (*wordsTo)(const char *words);
static const char *wordsTitle;
static bool replyOut;                    // a reply on its way without its screen
static void (*replyBack)(void);          // back to the notification (notify.c)

static const fig_screen_t ASSISTANT, REPLY_VOICE, REPLY_TEXT_OUT, SAY_WORDS;
extern bool fig_locked(void);
extern int board_autobright_set(bool on);
extern const fig_screen_t FIG_SCREEN_SETTINGS;
extern const fig_app_t *fig__nav_app(void);
extern bool fig__recent_has(const fig_app_t *app);
extern void fig__recent_close(const fig_app_t *app);

static char *laterS;                     // words for the screen that asked, once it is there again
static void (*laterTo)(const char *words);
void fig__words_later(const char *words, void (*got)(const char *words))
{
    heap_caps_free(laterS);
    laterS = heap_caps_malloc(strlen(words) + 1, MALLOC_CAP_SPIRAM);
    if (laterS) strcpy(laterS, words);
    laterTo = got;
}

static void answer(const char *heard, const char *words);

static void mic_off(void) { if (V && V->stage == LISTEN && audio_recording()) vc_free(audio_rec_take()); }

static void wrong(cp_err_t e) { V->stage = WRONG; V->err = e; fig_sfx(FIG_SFX_FAILURE); }

static void listen(void)
{
    if (V->tv) { fig_textview_free(V->tv); V->tv = NULL; }
    if (askS) askS->raw = NULL;
    if (!cp_on()) { wrong(CP_ERR_OFFLINE); return; }
    audio_rec_start(true);
    if (!audio_recording()) { wrong(CP_ERR_MEMORY); return; }
    V->stage = LISTEN;
    V->t0 = fig_now();
    V->floor = 1; V->spoke = V->quiet = V->barAt = V->glow = 0; V->secs = 0;
    V->act = VCMD_NONE;
    memset(V->bars, 0, sizeof V->bars);
}

// ----- what is done by the watch itself (core/voice_cmd.c reads it) -----

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// the app of that name, or its id; one said in the singular or the plural too
static const fig_app_t *app_named(const char *name)
{
    for (int i = 0; i < fig_app_count(); i++) {
        const fig_app_t *a = fig_app_at(i);
        if (!a || !a->on_open || !a->name || !fig__app_here(a)) continue;
        char k[32], id[32];
        vcmd_key(a->name, k, sizeof k);
        vcmd_key(a->id, id, sizeof id);
        const size_t n = strlen(name), m = strlen(k);
        if (!strcmp(name, k) || !strcmp(name, id) || (n + 1 == m && !strncmp(name, k, n) && k[n] == 's')
            || (m + 1 == n && !strncmp(name, k, m) && name[m] == 's')) return a;
    }
    return NULL;
}

static void later(vcmd_kind_t k, const fig_app_t *app) { V->act = (uint8_t)k; V->app = app; V->due = fig_now() + DO_S; }

static const char *music(fig_media_cmd_t c, const char *done)
{
    return fig_media_cmd(c) == FIG_OK ? done : "Your phone isn't connected";
}

// What to do and say. false: not a command after all (an app nobody has): Gemini's to answer.
static bool carry_out(const vcmd_t *c, char *say, size_t n)
{
    switch (c->kind) {
    case VCMD_BRIGHT_SET: case VCMD_BRIGHT_STEP: {
        int v = c->kind == VCMD_BRIGHT_STEP ? fig_brightness() + 2 * c->value
                : c->level ? c->value : 1 + (c->value * 7 + 50) / 100;
        v = clamp(v, 1, 8);
        fig_brightness_set(v);
        snprintf(say, n, "Brightness %d of 8", v);
        return true;
    }
    case VCMD_BRIGHT_AUTO:
        snprintf(say, n, board_autobright_set(true) == 1 ? "Brightness is automatic" : "This watch has no light sensor");
        return true;
    case VCMD_VOL_SET: case VCMD_VOL_STEP: {
        int v = c->kind == VCMD_VOL_STEP ? fig_volume() + 2 * c->value : c->level ? c->value : (c->value + 5) / 10;
        v = clamp(v, 0, 10);
        fig_volume_set(v);
        snprintf(say, n, "Watch volume %d of 10", v);
        return true;
    }
    case VCMD_MUTE: if (fig_volume()) fig_mute_toggle(); snprintf(say, n, "Watch muted"); return true;
    case VCMD_UNMUTE: if (!fig_volume()) fig_mute_toggle(); snprintf(say, n, "Watch volume %d of 10", fig_volume()); return true;
    case VCMD_MUSIC_VOL:
        snprintf(say, n, "%s", c->value > 0 ? music(FIG_MEDIA_VOLUME_UP, "Music volume up") : music(FIG_MEDIA_VOLUME_DOWN, "Music volume down"));
        return true;
    case VCMD_PLAY: snprintf(say, n, "%s", music(FIG_MEDIA_PLAY, "Playing")); return true;
    case VCMD_PAUSE: snprintf(say, n, "%s", music(FIG_MEDIA_PAUSE, "Paused")); return true;
    case VCMD_NEXT: snprintf(say, n, "%s", music(FIG_MEDIA_NEXT, "Next song")); return true;
    case VCMD_PREVIOUS: snprintf(say, n, "%s", music(FIG_MEDIA_PREVIOUS, "Previous song")); return true;
    case VCMD_HOME: later(VCMD_HOME, NULL); snprintf(say, n, "Going home"); return true;
    case VCMD_CLOSE_ALL: later(VCMD_CLOSE_ALL, NULL); snprintf(say, n, "Closing all apps"); return true;
    case VCMD_OPEN: {
        const fig_app_t *a = app_named(c->name);
        if (!a && strcmp(c->name, "settings")) return false;
        later(VCMD_OPEN, a);
        snprintf(say, n, "Opening %s", a ? a->name : "Settings");
        return true;
    }
    case VCMD_CLOSE: {
        const fig_app_t *a = c->name[0] ? app_named(c->name) : fig__nav_app();
        if (c->name[0] && !a) return false;
        if (!a) { snprintf(say, n, "No app is open"); return true; }
        if (a != fig__nav_app() && !fig__recent_has(a)) { snprintf(say, n, "%s isn't open", a->name); return true; }
        later(VCMD_CLOSE, a);
        snprintf(say, n, "Closing %s", a->name);
        return true;
    }
    default: return false;
    }
}

static bool command(const char *heard)
{
    vcmd_t c;
    char say[64];
    if (!vcmd_read(heard, &c) || !carry_out(&c, say, sizeof say)) return false;
    answer(heard, say);
    return true;
}

/// (each frame) the command that leaves this screen, once what it says has been seen.
static void act(void)
{
    const vcmd_kind_t k = (vcmd_kind_t)V->act;
    const fig_app_t *a = V->app;
    V->act = VCMD_NONE;
    if (k == VCMD_CLOSE_ALL) { fig__recent_close(NULL); return; }
    if (k == VCMD_CLOSE) {
        if (fig__nav_app() == a) fig_nav_jump(NULL);     // (in front: leave it before it is closed)
        fig__recent_close(a);
        return;
    }
    fig_nav_jump(NULL);
    if (k != VCMD_OPEN) return;
    if (!a) fig_nav_push(&FIG_SCREEN_SETTINGS, FIG_ENTER_PUSH);
    else if (fig__app_here(a)) a->on_open();
}

static void send_text(void)
{
    if (V->what == ASK && command(V->text)) { V->text[0] = 0; return; }
    if (V->what == ASK) cp_ask_text(V->text); else cp_reply_text(V->key, V->text);     // (a failure shows in its state)
    V->stage = WAIT;
}

static void send_clip(void)
{
    voice_clip_t *c = audio_rec_take();
    if (!c) { wrong(CP_ERR_MIC); return; }
    if (V->spoke < SPOKE_S && !vc_speech(c)) { vc_free(c); wrong(CP_ERR_NO_SPEECH); return; }     // (the meter heard words: a quiet voice goes too)
    V->stage = WAIT;
    cp_reply_voice(V->what == ASK ? CP_ASK : V->what == WORDS ? CP_DICTATE : V->key, c);      // (a failure shows in its state, below)
    fig_sfx(FIG_SFX_CLICK);
}

static void answer(const char *heard, const char *words)
{
    if (!V->tv) {
        V->tv = fig_textview_alloc(NULL);
        if (!V->tv) { wrong(CP_ERR_MEMORY); return; }
        V->tv->title_first_line = true;
        V->tv->meta = "Gemini";
        V->tv->header_h = FIG_SPACE_M;           // (a view to read: no room kept for the tools)
        fig_sfx(FIG_SFX_SUCCESS);
    }
    char *s = heap_caps_malloc(strlen(heard) + strlen(words) + 2, MALLOC_CAP_SPIRAM);
    if (!s) { wrong(CP_ERR_MEMORY); return; }
    int n = sprintf(s, "%s\n%s", heard, words);
    fig_textview_set(V->tv, s, n);
    heap_caps_free(s);
    V->stage = ANSWER;
}

// ----- the screens' callbacks -----

static void step_listen(float dt)
{
    if (!audio_recording()) { wrong(CP_ERR_MIC); return; }          // (the board gave the mic up)
    float l = audio_level();
    l = l < 0 ? 0 : l;
    if (l < V->floor) V->floor = l; else V->floor += (l - V->floor) * dt * 0.1f;        // the room's own level, followed slowly
    if (l > V->floor + OVER) { V->spoke += dt; V->quiet = 0; } else V->quiet += dt;
    V->barAt += dt;
    while (V->barAt >= 0.06f) {          // each level runs outward from the middle
        V->barAt -= 0.06f;
        for (int i = 0; i < NBARS / 2; i++) V->bars[i] = V->bars[i + 1];
        for (int i = NBARS - 1; i > NBARS / 2; i--) V->bars[i] = V->bars[i - 1];
        V->bars[NBARS / 2] = l;
    }
    float loud = (l - fminf(V->floor, 0.15f)) * 1.8f;              // (over the room, which a voice at once isn't)
    loud = loud < 0 ? 0 : loud > 1 ? 1 : loud;
    V->glow += (loud - V->glow) * fminf(1, dt * (loud > V->glow ? 20 : 7));     // up at once, down gently
    float t = (float)(fig_now() - V->t0);
    V->secs = (int)t;
    if (t >= (V->what != REPLY ? ASK_CAP_S : REPLY_CAP_S)) send_clip();
    else if (V->what != REPLY && V->spoke > SPOKE_S && V->quiet > SILENCE_S) send_clip();
    else if (V->spoke < 0.1f && t > NOTHING_S) { mic_off(); wrong(CP_ERR_NO_SPEECH); }
}

static void step(float dt)
{
    if (!V) return;
    if (V->stage == LISTEN) { step_listen(dt); return; }
    if (V->stage == ANSWER) { fig_textview_step(V->tv, dt); return; }
    if (V->stage != WAIT) return;
    if (V->what == ASK) {
        cp_ask_t a;
        cp_ask(&a);
        if ((a.heard_all || a.state == CP_DONE) && command(a.heard)) { cp_ask_cancel(); return; }
        if (a.state == CP_FAILED) wrong(a.err);
        else if (a.state == CP_DONE) answer(a.heard, a.answer);
        return;
    }
    if (V->what == WORDS) {
        cp_ask_t a;
        cp_ask(&a);
        if (a.state == CP_FAILED) { wrong(a.err); return; }
        if (a.state != CP_DONE) return;
        snprintf(V->text, sizeof V->text, "%s", a.answer);
        cp_ask_cancel();
        size_t n = strlen(V->text);      // (a search has no full stop)
        while (n && (V->text[n - 1] == '.' || V->text[n - 1] == ' ' || V->text[n - 1] == '\n')) V->text[--n] = 0;
        if (!n) { wrong(CP_ERR_NO_SPEECH); return; }
        fig_nav_back();
        fig__words_later(V->text, wordsTo);
        V->text[0] = 0;
        return;
    }
    cp_err_t e;
    cp_state_t s = cp_reply_state(&e, NULL);
    if (s == CP_FAILED) wrong(e);
    else if (s == CP_DONE && !fig_nav_moving()) {   // (a fast answer: once this screen has come in, or nothing could leave it)
        cp_reply_cancel();
        fig_sfx(FIG_SFX_SUCCESS);
        if (replyBack) replyBack();
        fig_confirm_show(true, "Sent", NULL);
    }
}

static const char *wait_words(void)
{
    if (V->what == TEXT) return "Sending";
    cp_state_t s;
    if (V->what == ASK || V->what == WORDS) { cp_ask_t a; cp_ask(&a); s = a.state; if (V->what == ASK && a.heard[0]) return a.heard; }
    else s = cp_reply_state(NULL, NULL);
    return s == CP_SENDING ? "Sending to your phone" : V->what == ASK ? "Thinking" : "Writing it down";
}

// A four-pointed star, drawn a row at a time
static void spark(const fig_xf_t *f, float a, float cx, float cy, float r, fig_color_t c)
{
    const int rows = (int)r;
    for (int i = -rows; i < rows; i++) {
        const float t = 1 - fabsf(i + 0.5f) / r, w = r * t * t * (0.86f + 0.14f * t);
        if (w > 0.4f) fig_rrect(f, cx - w, cy + i, 2 * w, 1.5f, 0, c, a);
    }
}
// The light along the bottom of the glass, as Wear's: a blue crescent, white-blue at the rim and fading upward, that swells
// with the voice. Arcs that all meet at its two tips, each one inside flatter and darker: nothing is see-through
#define GLOW_STEPS 10
static void glow(const fig_xf_t *f, float a, float level)
{
    const fig_theme_t *th = fig_theme();
    const float R = 231, x = 188, y = C + 136;                 // the tips: (C ± x, y), on the circle of radius R
    const float full = C + R - y, h = 22 + 60 * level, step = h / GLOW_STEPS, mid = FIG_PI / 2, black = 0.12f;
    for (int i = GLOW_STEPS - 1; i >= 0; i--) {                // the innermost first
        const float t = (float)i / (GLOW_STEPS - 1);
        const fig_color_t c = t < 0.2f ? fig_color_mix(th->onInfoContainer, th->info, t * 5)
                            : t < 0.55f ? fig_color_mix(th->info, th->infoContainer, (t - 0.2f) / 0.35f)
                            : fig_color_dim(th->infoContainer, 1 - (1 - black) * (t - 0.55f) / 0.45f);
        const float s = full - (float)i * step;                // how far its bottom hangs under the tips
        const float r = (x * x + s * s) / (2 * s), span = asinf(x / r), w = step + 2;
        fig_gfx_arc(FIG_X(f, C), FIG_Y(f, y + s - r), (r - w / 2 + 1) * f->k, w * f->k, mid - span, mid + span, c, a);
    }
}
static void words_at(const fig_xf_t *f, float a, const fig_text_style_t *st, const char *s, float cy, fig_color_t c)
{
    const fig_text_layer_t *l = fig_text_layer(st, s, 340, 4, FIG_TEXT_CENTER);
    if (l) fig_layer(l, f, C - l->box_w / 2, cy - l->box_h / 2, c, a);
}
static void draw_ask(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (V->stage == LISTEN) {
        spark(f, a, C, 150, 34, th->primary);
        words_at(f, a, &FIG_TYPE_TITLE_LARGE, "Ask Gemini", 232, th->onBackground);
        words_at(f, a, &FIG_TYPE_BODY_MEDIUM, "Tap to send", 282, th->onSurfaceVariant);
        return;
    }
    cp_ask_t q;
    cp_ask(&q);
    spark(f, a, C, 78, 20, th->primary);
    if (q.heard[0]) words_at(f, a, &FIG_TYPE_TITLE_MEDIUM, q.heard, 206, th->onBackground);
    else words_at(f, a, &FIG_TYPE_BODY_LARGE, wait_words(), 206, th->onSurfaceVariant);
}

static void draw(const fig_xf_t *f, float a)
{
    if (!V) return;
    const fig_theme_t *th = fig_theme();
    if (V->stage == ANSWER) { fig_textview_draw(V->tv, f, a); return; }
    if (V->stage == WRONG) {
        fig__phone_page(f, a, V->err == CP_ERR_NO_SPEECH ? FIG_ICON_MIC : V->err == CP_ERR_OFFLINE || V->err == CP_ERR_NO_ANSWER ? FIG_ICON_SMARTPHONE : FIG_ICON_INFO,
                        cp_err_title(V->err), cp_err_text(V->err));
        return;
    }
    if (V->what == ASK) { draw_ask(f, a); return; }
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, V->what == WORDS ? wordsTitle : "Reply", f, C, 92, th->primary, a);
    if (V->stage == LISTEN) {
        char s[24];
        if (V->what != REPLY) snprintf(s, sizeof s, "Listening");
        else snprintf(s, sizeof s, "0:%02d", V->secs);
        fig_text_mid(&FIG_TYPE_BODY_LARGE, s, f, C, 308, th->onSurfaceVariant, a);
    } else {
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_LARGE, wait_words(), 320, 3, FIG_TEXT_CENTER);
        if (l) fig_layer(l, f, C - l->box_w / 2, 276, th->onSurfaceVariant, a);
    }
}

static void draw_moving(const fig_xf_t *f, float a)
{
    if (!V) return;
    const fig_theme_t *th = fig_theme();
    if (V->stage == ANSWER) fig_textview_draw_moving(V->tv, f, a);
    else if (V->stage == WAIT) fig_loading(f, a, C, V->what == ASK ? 360 : MID - 10, FIG_LOADING_M, false);
    else if (V->stage == LISTEN && V->what == ASK) glow(f, a, V->glow);
    else if (V->stage == LISTEN)
        for (int i = 0; i < NBARS; i++) {
            float h = BAR_W + (BAR_MAX - BAR_W) * V->bars[i] * (1 - 0.13f * fabsf((float)i - NBARS / 2));
            float x = C - (NBARS * BAR_W + (NBARS - 1) * BAR_GAP) / 2 + (float)i * (BAR_W + BAR_GAP);
            fig_rrect(f, x, MID - h / 2, BAR_W, h, FIG_RADIUS_FULL(BAR_W), i & 1 ? th->tertiary : th->primary, a);
        }
}
static bool moving_box(int b[4])
{
    if (!V || V->stage == WRONG) return false;
    if (V->stage == ANSWER) return fig_textview_moving_box(V->tv, b);
    if (V->stage == WAIT) return fig_loading_box(C, V->what == ASK ? 360 : MID - 10, FIG_LOADING_M, b);
    if (V->what == ASK) { b[0] = 20; b[1] = GLOW_Y; b[2] = (int)(2 * C) - 20; b[3] = (int)(2 * C); return true; }
    const float w = (NBARS * BAR_W + (NBARS - 1) * BAR_GAP) / 2;
    b[0] = (int)(C - w); b[1] = (int)(MID - BAR_MAX / 2); b[2] = (int)(C + w) + 1; b[3] = (int)(MID + BAR_MAX / 2) + 1;
    return true;
}

static const char *edge(int *icon, bool *tonal)
{
    if (!V) return NULL;
    switch (V->stage) {
    case LISTEN: return V->what == ASK ? NULL : V->what == WORDS ? "Done" : "Send";
    case ANSWER:
        if (V->act != VCMD_NONE || !V->tv || !fig_textview_ended(V->tv)) return NULL;
        *tonal = true; *icon = FIG_ICON_MIC; return "";
    case WRONG: return V->err == CP_ERR_NO_KEY ? "On phone" : "Try again";
    default: return NULL;
    }
}
static void edge_tap(void)
{
    if (!V) return;
    if (V->stage == LISTEN) send_clip();
    else if (V->stage == WRONG && V->err == CP_ERR_NO_KEY) { if (cp_open_assistant() == FIG_OK) fig_confirm_show(true, "On your phone", NULL); }
    else if (V->stage == WRONG && V->text[0]) send_text();
    else if (V->stage == WRONG || V->stage == ANSWER) { V->text[0] = 0; listen(); }
}

static void tap(float x, float y)
{
    (void)x; (void)y;
    if (V && V->what == ASK && V->stage == LISTEN) send_clip();
}

static void answer_touch(bool on, float x, float y, double t) { if (V && V->tv) fig_textview_touch(V->tv, on, x, y, t); }

static bool begin(int what, uint32_t key)
{
    if (!V) V = heap_caps_calloc(1, sizeof *V, MALLOC_CAP_SPIRAM);
    if (!V) return false;
    V->what = (uint8_t)what; V->key = key;
    return true;
}
static void ask_enter(void)
{
    if (!begin(ASK, 0) || V->stage == ANSWER) return;    // (an earlier answer, shown again)
    if (V->text[0]) send_text(); else listen();
}
static void reply_enter(void) { if (V) listen(); }
static void text_enter(void) { if (V) send_text(); }

#define SCREEN(n, e) { .name = n, .time = true, .enter = e, .step = step, .draw = draw, .draw_moving = draw_moving, \
                       .moving_box = moving_box, .tap = tap, .edge_action = edge, .edge_tap = edge_tap }
static const fig_screen_t ASSISTANT = SCREEN("assistant", ask_enter);
static const fig_screen_t REPLY_VOICE = SCREEN("reply-voice", reply_enter);
static const fig_screen_t REPLY_TEXT_OUT = SCREEN("reply-send", text_enter);
static const fig_screen_t SAY_WORDS = SCREEN("say", reply_enter);

static bool ask_ready(const char *text)
{
    if (!askS) askS = heap_caps_malloc(sizeof *askS, MALLOC_CAP_SPIRAM);
    if (!askS || !begin(ASK, 0)) return false;
    if (!fig_nav_on_stack(askS)) *askS = ASSISTANT;
    if (V->tv) { fig_textview_free(V->tv); V->tv = NULL; askS->raw = NULL; }
    V->stage = WAIT;
    snprintf(V->text, sizeof V->text, "%s", text);
    return true;
}
void fig__assistant_ask(const char *text) { if (ask_ready(text)) fig_nav_push(askS, FIG_ENTER_PUSH); }
void fig__assistant_open(void) { fig__assistant_ask(""); }
void fig__assistant_show(const char *heard, const char *words)
{
    if (!ask_ready("")) return;
    answer(heard, words);
    fig_nav_push(askS, FIG_ENTER_PUSH);
}
void fig__say_words(const char *title, void (*got)(const char *words))
{
    wordsTo = got; wordsTitle = title;
    if (!begin(WORDS, 0)) return;
    V->text[0] = 0;
    fig_nav_push(&SAY_WORDS, FIG_ENTER_PUSH);
}
void fig__reply_voice(uint32_t key, void (*back)(void))
{
    replyBack = back;
    if (begin(REPLY, key)) fig_nav_push(&REPLY_VOICE, FIG_ENTER_PUSH);
}
void fig__reply_text(uint32_t key, const char *text, void (*back)(void))
{
    replyBack = back;
    if (!begin(TEXT, key)) return;
    snprintf(V->text, sizeof V->text, "%s", text);
    fig_nav_push(&REPLY_TEXT_OUT, FIG_ENTER_PUSH);
}

/// Each frame: the mic only while its screen is in front with the screen on; everything given back once the screen is gone.
void fig__voice_frame(void)
{
    if (laterS && !fig_nav_moving()) {
        char *s = laterS;
        laterS = NULL;
        if (laterTo && !fig_locked()) laterTo(s);
        heap_caps_free(s);
    }
    if (replyOut) {
        cp_err_t e;
        cp_state_t s = cp_reply_state(&e, NULL);
        if (s != CP_SENDING && s != CP_WORKING) {
            replyOut = false;
            if (s == CP_FAILED) fig_notify(NULL, "Reply not sent", cp_err_title(e), NULL, NULL);
        }
    }
    if (!V) return;
    const fig_screen_t *top = fig_nav_top();
    bool front = (askS && top == askS) || top == &REPLY_VOICE || top == &REPLY_TEXT_OUT || top == &SAY_WORDS;
    if (V->act != VCMD_NONE) {
        if (!front || fig_locked()) V->act = VCMD_NONE;          // (left, or put away: not done behind the user's back)
        else if (fig_now() >= V->due && !fig_nav_moving()) { act(); return; }
    }
    if (V->stage == LISTEN && (!front || fig_locked())) {
        mic_off();
        V->stage = WRONG; V->err = CP_ERR_NO_SPEECH;
    }
    if (V->stage == ANSWER && askS) askS->raw = answer_touch;
    if (front || (askS && fig_nav_on_stack(askS)) || fig_nav_on_stack(&REPLY_VOICE) || fig_nav_on_stack(&REPLY_TEXT_OUT) || fig_nav_on_stack(&SAY_WORDS) || fig_nav_moving()) return;
    if (V->what == ASK || V->what == WORDS) { if (V->stage == WAIT || V->what == ASK) cp_ask_cancel(); }
    else if (V->stage == WAIT) replyOut = true;
    fig_textview_free(V->tv);
    if (askS) askS->raw = NULL;
    heap_caps_free(V);
    V = NULL;
}
