// The recent apps (the top button pressed twice): each a round picture of how it was left, in a ring, its icon standing on
// it and its name over it, the next ones smaller at the sides, as Wear's. A tap opens the middle one, a swipe up throws
// it out (closed: an installed app's runtime, ~90 KB and its memory, goes back to the heap), "Close all" does it to
// all of them and says how much came back. A swipe left past the last one puts them all away, as one right on the first.
// The pictures are taken as an app is left, from the frame the panel shows (nav.c, leaving): half its size. A board that
// scales pictures itself (gfx.h gfx_hw_to565, gfx_hw_img565) takes it, and draws the three on the glass from their pixels
// (106 KB each); the rest of the time they are packed, a run of one colour kept as one, 5–25 KB each: once nothing
// moves (fig__recents_idle), so leaving an app never waits for it. Without such a board, or memory, two rows at a time are
// unpacked as one is drawn. They are the first thing to go when memory is short.
// What an app holds: an installed one its runtime while it is loaded; a built-in one nothing once its screens are gone.
// An app with something running (a timer, a workout) leaves this list and keeps running: its chip is on the face.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "fig_dialog.h"
#include "fig_os.h"
#include "fig_wasm.h"
#include "figos.h"
#include "gfx.h"
#include "phone_ui.h"
#include "text.h"

#define REC_MAX 8
#define CY 224.0f
#define R0 115.0f                        // the middle one's ring, outside
#define R1 68.0f                         // the next ones'
#define STEP 204.0f                      // from one to the next, px
#define THROW 84.0f                      // a swipe up this far closes
#define PIC (FIG_W / 2)                  // a picture's side, px
#define PICS_KB 160                      // all of them together, packed
#define RAW_KB (PIC * PIC * 2 / 1024 + 1)

typedef struct { uint32_t version, bytes; uint32_t row[PIC + 1]; uint8_t px[]; } look_t;   // row: where each row starts in px
static look_t *look[REC_MAX];            // the ring's, as ring[]
static const fig_app_t *ring[REC_MAX];
static struct { uint16_t *px; uint32_t version; } raw[REC_MAX];      // its pixels, PIC × PIC, black round the disc (NULL: only packed)
static uint8_t ringN;
static uint32_t versions;
static double rawAt;                     // when one was last made

typedef struct {
    fig_spring_t pos;                    // which one is in the middle, between two while they move
    int at;
    float from;                          // pos as the finger took it
    bool paging;
    fig_spring_t up;                     // the middle one's way up under the finger, px
    float x0, y0;
    bool pulling, going;                 // going: thrown, on its way out
    bool noRaw;                          // no memory for the pixels, or the board won't: packed, by the CPU
    char said[24];                       // "Freed 120 KB" under the name, for a while
    double saidUntil;
} recents_t;
static recents_t *R;

extern const fig_screen_t FIG_SCREEN_RECENTS;
extern int fig__wasm_kb(const fig_app_t *app);          // wasm_apps.c: what its runtime took when it was loaded

static float lim(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static uint32_t free_kb(void)
{
    board_mem_stats_t m = { 0 };
    board_mem_stats(&m);
    return m.free_kb;
}
static void ring_drop(int i)
{
    if (i < 0 || i >= ringN) return;
    heap_caps_free(look[i]); heap_caps_free(raw[i].px);
    memmove(&ring[i], &ring[i + 1], (size_t)(ringN - i - 1) * sizeof ring[0]);
    memmove(&look[i], &look[i + 1], (size_t)(ringN - i - 1) * sizeof look[0]);
    memmove(&raw[i], &raw[i + 1], (size_t)(ringN - i - 1) * sizeof raw[0]);
    look[ringN - 1] = NULL; raw[ringN - 1].px = NULL;
    ringN--;
}
/// Apps removed since are left out.
static void ring_clean(void)
{
    for (int i = ringN - 1; i >= 0; i--) if (!fig__app_here(ring[i])) ring_drop(i);
}

void fig__recent_note(const fig_app_t *app)
{
    if (!app || !app->id || !app->on_open) return;
    int i = 0;
    while (i < ringN && ring[i] != app) i++;
    if (i == ringN) {
        if (ringN < REC_MAX) ringN++; else i = REC_MAX - 1;
        heap_caps_free(look[i]); look[i] = NULL;
        heap_caps_free(raw[i].px); raw[i].px = NULL;
    }
    look_t *l = look[i];
    const __typeof__(raw[0]) w = raw[i];
    memmove(&ring[1], &ring[0], (size_t)i * sizeof ring[0]);
    memmove(&look[1], &look[0], (size_t)i * sizeof look[0]);
    memmove(&raw[1], &raw[0], (size_t)i * sizeof raw[0]);
    ring[0] = app; look[0] = l; raw[0] = w;
}

// ----- the pictures -----

static bool near565(uint16_t a, uint16_t b)      // the same flat colour, its dither apart
{
    int r = (a >> 11) - (b >> 11), g = (a >> 5 & 63) - (b >> 5 & 63), l = (a & 31) - (b & 31);
    return r >= -1 && r <= 1 && g >= -2 && g <= 2 && l >= -1 && l <= 1;
}
/// A row packed: n | 0x80 and a colour (n of it), or n and n colours. How long it came out.
static size_t pack(const uint16_t *p, uint8_t *o)
{
    uint8_t *s = o;
    for (int x = 0; x < PIC;) {
        int n = 1;
        while (x + n < PIC && n < 127 && near565(p[x + n], p[x])) n++;
        if (n >= 3) { *o++ = (uint8_t)(n | 0x80); memcpy(o, &p[x], 2); o += 2; x += n; continue; }
        uint8_t *len = o++;
        int m = 0;
        while (x < PIC && m < 127 && !(x + 2 < PIC && near565(p[x + 1], p[x]) && near565(p[x + 2], p[x]))) { memcpy(o, &p[x++], 2); o += 2; m++; }
        *len = (uint8_t)m;
    }
    return (size_t)(o - s);
}
/// Row y of a picture, and for each of its pixels the last one to the right in a run of its colour.
static void unpack(const look_t *l, int y, uint16_t *p, uint8_t *last)
{
    _Static_assert(PIC <= 256, "a pixel's place in a byte");
    const uint8_t *s = l->px + l->row[y];
    for (int x = 0; x < PIC;) {
        int n = *s & 0x7F;
        if (*s++ & 0x80) { uint16_t c; memcpy(&c, s, 2); s += 2; memset(last + x, x + n - 1, (size_t)n); while (n--) p[x++] = c; }
        else { memcpy(&p[x], s, (size_t)n * 2); s += n * 2; while (n--) { last[x] = (uint8_t)x; x++; } }
    }
}
/// The columns of row y inside the disc.
static void disc(int y, int *x0, int *x1)
{
    const float dy = y + 0.5f - PIC / 2.0f, in = PIC * PIC / 4.0f - dy * dy;
    const int half = in > 0 ? (int)sqrtf(in) : 0;
    *x0 = PIC / 2 - half; *x1 = PIC / 2 + half;
}
/// Picture i's pixels packed too, the memory for it taken once its size is known.
static bool pack_raw(int i)
{
    if (look[i]) return true;
    if (!raw[i].px) return false;
    uint8_t row[PIC * 2 + 4];
    size_t n = 0;
    for (int y = 0; y < PIC; y++) n += pack(raw[i].px + y * PIC, row);
    look_t *l = heap_caps_malloc(sizeof *l + n, MALLOC_CAP_SPIRAM);
    if (!l) return false;
    l->version = raw[i].version; l->bytes = (uint32_t)(sizeof *l + n);
    n = 0;
    for (int y = 0; y < PIC; y++) { l->row[y] = (uint32_t)n; n += pack(raw[i].px + y * PIC, l->px + n); }
    l->row[PIC] = (uint32_t)n;
    look[i] = l;
    return true;
}
static void raw_drop(int i) { heap_caps_free(raw[i].px); raw[i].px = NULL; }
/// The oldest go past the budget, or when memory is short; `keep` stays.
static void trim(int keep)
{
    size_t sum = 0;
    const bool tight = free_kb() + (uint32_t)gfx_sprites_kb() < 300;       // (a still screen's pictures go when asked)
    for (int k = 0; k < ringN; k++) {
        if (!look[k]) continue;
        sum += look[k]->bytes;
        if (k != keep && (sum > PICS_KB * 1024 || tight)) { sum -= look[k]->bytes; heap_caps_free(look[k]); look[k] = NULL; }
    }
}
/// (os.c, each frame with nothing moving) the pixels left from an app's exit, or from this screen, are packed, one a frame.
void fig__recents_idle(void)
{
    if (R || fig_now() - rawAt < 0.7) return;
    for (int i = 0; i < ringN; i++) if (raw[i].px) {
        const bool had = look[i] != NULL;
        pack_raw(i);                     // (no memory for it: its icon stands there)
        raw_drop(i);
        if (!had) trim(i);
        return;
    }
}
/// The picture taken by the board, for picture i. false: it can't, or no memory.
static bool take_hw(int i)
{
    const uint8_t *px = gfx_shown();
    if (!gfx_hw_to565 || !gfx_hw_img565 || !px) return false;
    for (int k = 0; k < ringN; k++) if (raw[k].px && k != i) { pack_raw(k); raw_drop(k); }        // (one at a time is held)
    if (!raw[i].px && (free_kb() < RAW_KB + 150 || !(raw[i].px = heap_caps_malloc(PIC * PIC * 2, MALLOC_CAP_SPIRAM)))) return false;
    if (!gfx_hw_to565(raw[i].px, PIC, PIC, px)) { raw_drop(i); return false; }
    for (int y = 0; y < PIC; y++) {
        uint16_t *p = raw[i].px + y * PIC;
        int x0, x1;
        disc(y, &x0, &x1);
        memset(p, 0, (size_t)x0 * 2); memset(p + x1, 0, (size_t)(PIC - x1) * 2);
        for (int x = x0; x < x1; x++) {  // a grey stays one: green has a bit more than the others
            const uint32_t c = p[x], b = c & 31;
            if (c && c >> 11 == b && (c >> 6 & 31) == b) p[x] = (uint16_t)(b << 11 | b << 6 | b >> 4 << 5 | b);
        }
    }
    raw[i].version = ++versions;
    heap_caps_free(look[i]); look[i] = NULL;
    rawAt = fig_now();
    return true;
}
/// `app`, whose screen s is on top, is being left: what the panel shows is its picture (a board that doesn't keep a whole frame
/// draws s again, into a transition's frame).
void fig__recent_look(const fig_app_t *app, const fig_screen_t *s)
{
    extern void fig__nav_picture(const fig_screen_t *s);
    int i = 0;
    while (i < ringN && ring[i] != app) i++;
    if (i == ringN || take_hw(i)) return;
    uint8_t *t = heap_caps_malloc(PIC * (PIC * 2 + 4), MALLOC_CAP_SPIRAM);
    look_t *l = NULL;
    const uint8_t *px = gfx_shown();
    const bool own = !px && t && gfx_snap_begin();
    if (own) { fig__nav_picture(s); px = gfx_snap_px(); }
    if (t && px) {
        uint32_t at[PIC + 1];
        size_t n = 0;
        for (int y = 0; y < PIC; y++) {
            uint16_t row[PIC];
            const uint8_t *a = px + (size_t)y * 2 * FIG_W * 3, *b = a + FIG_W * 3;
            int x0, x1;
            disc(y, &x0, &x1);
            for (int x = 0; x < PIC; x++) {
                if (x < x0 || x > x1) { row[x] = 0; continue; }
                const uint8_t *p = a + x * 6, *q = b + x * 6;
                row[x] = (uint16_t)((p[0] + p[3] + q[0] + q[3]) >> 5 << 11 | (p[1] + p[4] + q[1] + q[4]) >> 4 << 5 | (p[2] + p[5] + q[2] + q[5]) >> 5);
            }
            at[y] = (uint32_t)n;
            n += pack(row, t + n);
        }
        at[PIC] = (uint32_t)n;
        l = heap_caps_malloc(sizeof *l + n, MALLOC_CAP_SPIRAM);
        if (l) { l->version = ++versions; l->bytes = (uint32_t)(sizeof *l + n); memcpy(l->row, at, sizeof at); memcpy(l->px, t, n); }
    }
    if (own) { gfx_snap_end(); gfx_snap_release(); }
    heap_caps_free(t);
    if (!l) return;
    heap_caps_free(look[i]);
    look[i] = l;
    raw_drop(i);
    trim(i);
}
/// Their memory for an installed app that found none: the ring keeps the apps, with their icons.
void fig__recents_drop(void)
{
    if (R) return;                       // (they are on the glass)
    for (int k = 0; k < ringN; k++) { heap_caps_free(look[k]); look[k] = NULL; raw_drop(k); }
}
/// The picture round, r about (cx, cy) (screen px).
#define RB(c) (((uint32_t)(c) >> 11) << 16 | ((c) & 31u))      // red and blue in one word, 16 bits each
static void picture(const look_t *l, float cx, float cy, float r, float a)
{
    cx = gfx_px(cx); cy = gfx_px(cy); r = gfx_px(r);
    const int alpha = (int)(a * 256);
    if (r < 2 || alpha <= 0) return;
    int y0 = (int)fmaxf(0, cy - r), y1 = (int)fminf(FIG_H, cy + r + 1), x0 = (int)fmaxf(0, cx - r), x1 = (int)fminf(FIG_W, cx + r + 1);
    if (x1 <= x0 || y1 <= y0) return;
    const float v[5] = { (float)(l->version & 0xFFFFF), cx, cy, r, (float)alpha };
    gfx_op((float)x0, (float)y0, (float)x1, (float)y1);
    gfx_hash_f(143, v, 5);
    if (gfx_op_skip()) return;
    int cx0 = 0, cy0 = 0, cx1 = FIG_W, cy1 = FIG_H;
    if (gfx__frame_clip_px(&cx0, &cy0, &cx1, &cy1)) { if (cy0 > y0) y0 = cy0; if (cy1 < y1) y1 = cy1; }
    const int step = (int)(65536.0f * PIC / (2 * r)), top = (PIC - 1) * 65536 - 1;
    const int ox = (int)(PIC * 32768.0f - cx * step) - 32768, oy = (int)(PIC * 32768.0f - cy * step) - 32768;
    uint16_t line[2][PIC];
    uint8_t last[2][PIC];
    int have[2] = { -1, -1 };
    uint8_t row[FIG_W * 4];
    for (int y = y0; y < y1; y++) {
        float dy = (float)y + 0.5f - cy, in = r * r - dy * dy;
        if (in <= 0) continue;
        int half = (int)sqrtf(in), a0 = (int)cx - half, a1 = (int)cx + half;
        if (a0 < cx0) a0 = cx0;
        if (a1 > cx1) a1 = cx1;
        if (a0 < 0) a0 = 0;
        if (a1 > FIG_W) a1 = FIG_W;
        if (a1 <= a0) continue;
        int sy = oy + y * step;
        sy = sy < 0 ? 0 : sy > top ? top : sy;
        const int j = sy >> 16;
        const uint32_t fy = (uint32_t)sy >> 11 & 31;
        for (int k = j; k <= j + 1; k++) if (have[k & 1] != k) { unpack(l, k, line[k & 1], last[k & 1]); have[k & 1] = k; }
        const uint16_t *p0 = line[j & 1], *p1 = line[(j + 1) & 1];
        const uint8_t *e0 = last[j & 1], *e1 = last[(j + 1) & 1];
        uint8_t *to = alpha >= 256 ? gfx_solid_row(a0, y, a1 - a0) : NULL, *o = to ? to : row;     // whole: straight into the frame
        const int n = to ? 3 : 4;
        uint32_t lrb = 0, lg = 0, qrb = 0, qg = 0;       // the two columns either side, blended down
        int was = -1;
        for (int x = a0, sx = ox + a0 * step; x < a1; x++, sx += step, o += n) {
            const int q = sx < 0 ? 0 : sx > top ? top : sx, i = q >> 16;
            const uint32_t fx = (uint32_t)q >> 11 & 31;
            if (i != was) {
                if (i == was + 1 && was >= 0) { lrb = qrb; lg = qg; }
                else { const uint32_t u = p0[i], d = p1[i]; lrb = RB(u) * (32 - fy) + RB(d) * fy; lg = (u >> 5 & 63) * (32 - fy) + (d >> 5 & 63) * fy; }
                const uint32_t u = p0[i + 1], d = p1[i + 1];
                qrb = RB(u) * (32 - fy) + RB(d) * fy; qg = (u >> 5 & 63) * (32 - fy) + (d >> 5 & 63) * fy;
                was = i;
                // one colour as far as both rows go (a screen is mostly its background): worked out once
                const int e = e0[i] < e1[i] ? e0[i] : e1[i];
                if (e - i > 2 && sx >= 0) {
                    int m = (int)((((int64_t)e << 16) - sx + step - 1) / step);
                    if (m > a1 - x) m = a1 - x;
                    const uint8_t r8 = (uint8_t)((lrb >> 16) * 33 >> 7), g8 = (uint8_t)(lg * 65 >> 9), b8 = (uint8_t)((lrb & 0xFFFF) * 33 >> 7);
                    if (to && r8 == g8 && g8 == b8) memset(o, r8, (size_t)m * 3);
                    else for (uint8_t *t = o, *te = o + m * n; t < te; t += n) { t[0] = r8; t[1] = g8; t[2] = b8; if (!to) t[3] = 255; }
                    x += m - 1; sx += step * (m - 1); o += n * (m - 1);
                    was = -1;
                    continue;
                }
            }
            const uint32_t rb = lrb * (32 - fx) + qrb * fx, g = lg * (32 - fx) + qg * fx;
            o[0] = (uint8_t)((rb >> 16) * 33 >> 12);
            o[1] = (uint8_t)(g * 65 >> 14);
            o[2] = (uint8_t)((rb & 0xFFFF) * 33 >> 12);
            if (!to) o[3] = 255;
        }
        if (!to) gfx_rgba_row(a0, y, row, a1 - a0, alpha > 256 ? 256 : alpha);
    }
    gfx_touch(x0, y0, x1, y1);
}

/// Picture i's pixels for the board to draw: as they were taken, or unpacked, those now out of sight giving theirs back.
static bool raw_here(int i)
{
    if (raw[i].px) return true;
    if (!look[i] || R->noRaw || !gfx_hw_img565) return false;
    int far = -1;
    for (int k = 0; k < ringN; k++) if (raw[k].px && look[k] && fabsf(k - R->pos.value) >= 1.6f) far = k;
    if (far >= 0) { raw[i].px = raw[far].px; raw[far].px = NULL; }
    else if (free_kb() < RAW_KB + 120 || !(raw[i].px = heap_caps_malloc(PIC * PIC * 2, MALLOC_CAP_SPIRAM))) { R->noRaw = true; return false; }
    uint8_t last[PIC];
    for (int y = 0; y < PIC; y++) unpack(look[i], y, raw[i].px + y * PIC, last);
    raw[i].version = ++versions;         // (the board knows a picture's pixels by it)
    rawAt = fig_now();
    return true;
}
/// The picture by the board, r about (cx, cy): its square, its corners black as what is round it.
static bool picture_hw(int i, float cx, float cy, float r, float a)
{
    if (!raw_here(i)) return false;
    int x0 = (int)floorf(cx - r + 0.5f), y0 = (int)floorf(cy - r + 0.5f);
    const int L = x0, T = y0, D = (int)(2 * r + 0.5f), alpha = (int)(a * 255 + 0.5f);
    int x1 = x0 + D, y1 = y0 + D, c0 = 0, d0 = 0, c1 = FIG_W, d1 = FIG_H;
    if (D < 8 || alpha <= 0) return true;
    const float v[5] = { (float)(raw[i].version & 0xFFFFF), (float)x0, (float)y0, (float)D, (float)alpha };
    gfx_op((float)x0, (float)y0, (float)x1, (float)y1);
    gfx_hash_f(144, v, 5);
    if (gfx_op_skip()) return true;
    gfx__frame_clip_px(&c0, &d0, &c1, &d1);
    if (x0 < c0) x0 = c0;
    if (x1 > c1) x1 = c1;
    if (y0 < d0) y0 = d0;
    if (y1 > d1) y1 = d1;
    if (x1 - x0 < 8 || y1 - y0 < 8) return true;                 // (a sliver at the rim)
    const int sx = (x0 - L) * PIC / D, sy = (y0 - T) * PIC / D;
    int sw = (x1 - x0) * PIC / D, sh = (y1 - y0) * PIC / D;
    if (sw < 4) sw = 4;
    if (sh < 4) sh = 4;
    if (sx + sw > PIC || sy + sh > PIC) return true;
    if (!gfx_hw_img565(gfx_rgb() + (y0 * FIG_W + x0) * 3, x1 - x0, y1 - y0, raw[i].px + sy * PIC + sx, PIC, sw, sh, alpha, false, raw[i].px, raw[i].version)) {
        R->noRaw = true;
        return false;
    }
    gfx_touch(x0, y0, x1, y1);
    return true;
}

// ----- the row of them -----

/// Where the one `d` places from the middle stands: its middle's x and its ring's radius.
static float place(float d, float *r)
{
    const float n = fminf(fabsf(d), 1);
    *r = R0 + (R1 - R0) * n;
    return FIG_REF_C + d * STEP;
}
/// What is round a picture: its ring, and its app's icon at the top.
#ifdef FIG_FRAME_HZ
#define ROUND(r, n, full, side) ((full) * (r) / R0)      // (in proportion: a card that moves is one picture, scaled, and mustn't change as it stops)
#else
#define ROUND(r, n, full, side) ((full) + ((side) - (full)) * (n))
#endif
static void round_it(const fig_xf_t *f, float a, int i, float x, float y, float r, float n)
{
    const fig_theme_t *th = fig_theme();
    const float w = ROUND(r, n, 3.0f, 3.0f), ir = ROUND(r, n, 22.0f, 14.0f), up = ROUND(r, n, 2.0f, 2.0f);
    fig_gfx_arc(FIG_X(f, x), FIG_Y(f, y), (r - w / 2) * f->k, w * f->k, 0, 2 * FIG_PI, ROUND(r, n, 0.0f, 1.0f) > 0 ? fig_color_mix(th->outline, th->surfaceContainerHigh, n) : th->outline, a);
    fig_circle(f, x, y - r + up, ir + ROUND(r, n, 5.0f, 3.0f), th->surfaceContainerHigh, a);
    fig_app_icon(f, a, ring[i], x, y - r + up, 2 * ir);
}
/// A card as it stands in the middle, drawn once a motion (gfx.h gfx_sprite): the row's own moves only scale it.
#define CARD_W (2 * (int)R0 + 2)
#define CARD_T ((int)R0 + 27)           // its rows over the middle
#define CARD_H (CARD_T + (int)R0 + 1)
static void card_draw(void *ctx, int x, int y)
{
    const fig_xf_t f = { 1, 0, 0 };
    const int i = *(const int *)ctx;
    const float cx = x + CARD_W / 2.0f, cy = (float)(y + CARD_T);
    if (look[i]) picture(look[i], cx, cy, R0 - 3, 1);
    else { fig_circle(&f, cx, cy, R0 - 3, fig_theme()->surfaceContainerLow, 1); fig_app_icon(&f, 1, ring[i], cx, cy, R0 * 0.9f); }
    round_it(&f, 1, i, cx, cy, R0, 0);
}
static uint32_t card_id(int i) { return GFX_SPRITE_RICH | ((((uint32_t)(uintptr_t)ring[i] >> 3) * 31 + (look[i] ? look[i]->version : 0)) & 0x7FFFFFFF); }
static void one(const fig_xf_t *f, float a, int i)
{
    const fig_theme_t *th = fig_theme();
    const float d = i - R->pos.value, n = fminf(fabsf(d), 1);
    float r, x = place(d, &r), y = CY;
    if (fabsf(d) >= 2 || x + r < 0 || x - r > FIG_REF_W) return;
    if (i == R->at) {                    // under the finger, on its way out
        const float up = R->up.value;
        y -= up;
        a *= 1 - lim(up / 220);
        r *= 1 - 0.18f * lim(up / 220);
    }
    if (a <= 0.004f) return;
    const float X = FIG_X(f, x), Y = FIG_Y(f, y), k = f->k;
    if (gfx_live_now()) {
        pack_raw(i);
        const float s = r / R0 * k;
        if (gfx_sprite(&R, card_id(i), CARD_W, CARD_H, card_draw, &i, X - CARD_W / 2.0f * s, Y - CARD_T * s, CARD_W * s, CARD_H * s, 0, FIG_H, a)) return;
    }
    const float pr = (r - ROUND(r, n, 3.0f, 3.0f)) * k;
    if (!R->noRaw && picture_hw(i, X, Y, pr, a)) { }
    else if (pack_raw(i)) picture(look[i], X, Y, pr, a);
    else { fig_circle(f, x, y, r - 3, th->surfaceContainerLow, a); fig_app_icon(f, a, ring[i], x, y, r * 0.9f); }
    round_it(f, a, i, x, y, r, n);
}
static void open_one(int i)
{
    const fig_app_t *a = ring[i];
    if (!fig__app_here(a)) { ring_clean(); return; }
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_jump(NULL);
    fig_nav_open_from(FIG_REF_C, CY, R0);
    a->on_open();
}
static void go(int i)
{
    i = i < 0 ? 0 : i >= ringN ? ringN - 1 : i;
    if (i != R->at) fig_sfx(FIG_SFX_CLICK);
    R->at = i;
    fig_spring_to(&R->pos, (float)i);
}

static void close_app(int i)
{
    uint32_t was = free_kb();
    fig__wasm_unload_id(ring[i]->id);    // (a built-in app: nothing to do, its screens are gone)
    ring_drop(i);
    uint32_t now = free_kb();
    R->said[0] = 0;
    if (now > was) { snprintf(R->said, sizeof R->said, "Freed %lu KB", (unsigned long)(now - was)); R->saidUntil = fig_now() + 2; }
    if (R->at >= ringN) R->at = ringN ? ringN - 1 : 0;
    fig_spring_to(&R->pos, (float)R->at);
}

static void close_all(void)
{
    uint32_t was = free_kb();
    while (ringN) ring_drop(ringN - 1);
    fig__wasm_unload_all_idle();
    text_flush();
    uint32_t now = free_kb(), kb = now > was ? now - was : 0;
    char t[32];
    if (kb >= 1024) snprintf(t, sizeof t, "Freed %lu.%lu MB", (unsigned long)(kb / 1024), (unsigned long)(kb % 1024 * 10 / 1024));
    else if (kb) snprintf(t, sizeof t, "Freed %lu KB", (unsigned long)kb);
    else snprintf(t, sizeof t, "All closed");
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_home();
    fig_confirm_show(true, t, NULL);
}

// For the assistant (voice_ui.c): an app closed by name, as a swipe up here does it; NULL: all of them.
bool fig__recent_has(const fig_app_t *app)
{
    for (int i = 0; i < ringN; i++) if (ring[i] == app) return true;
    return false;
}
void fig__recent_close(const fig_app_t *app)
{
    if (!app) { close_all(); return; }
    fig__wasm_unload_id(app->id);
    for (int i = ringN - 1; i >= 0; i--) if (ring[i] == app) ring_drop(i);
}

static void enter(void)
{
    if (!fig__screen_mem(&R, sizeof *R, &FIG_SCREEN_RECENTS)) return;
    ring_clean();
    R->at = 0;
    fig_spring_init(&R->pos, 0, FIG_SPRING_WEAR_STANDARD_DEFAULT_SPATIAL, 0.002f);
    fig_spring_init(&R->up, 0, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.3f);
}
static void step(float dt)
{
    if (!R || !ringN) return;
    fig_spring_step(&R->pos, dt);
    fig_spring_step(&R->up, dt);
    { extern void fig__list_moves(bool on); fig__list_moves(R->paging || R->pulling || fig_spring_moving(&R->pos) || fig_spring_moving(&R->up)); }
    if (R->going && R->up.value > 200) {
        R->going = false;
        fig_spring_init(&R->up, 0, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.3f);
        close_app(R->at);
    }
}
static void draw(const fig_xf_t *f, float a)
{
    if (!R) return;
    if (!ringN) { fig__phone_page(f, a, FIG_ICON_APPS, "No recent apps", "The apps you open are kept here"); return; }
    const fig_theme_t *th = fig_theme();
    // which of them, at the top (the bottom is "Close all"'s)
    fig_page_indicator_top(f, a, ringN, fminf(fmaxf(R->pos.value, 0), (float)(ringN - 1)));
    // the farther ones first: the middle one stands over them
    gfx_sprites_most(2);
    int mid = (int)(R->pos.value + 0.5f);
    for (int i = 0; i < ringN; i++) if (i != mid) one(f, a, i);
    if (mid >= 0 && mid < ringN) one(f, a, mid);
    gfx_sprites_most(0);
    // its name, gone halfway to the next one's; or what closing the last one gave back
    const float away = fabsf(R->pos.value - mid), na = a * lim(1 - away * 2.4f) * (1 - lim(R->up.value / 60));
    const char *t = R->said[0] && fig_now() < R->saidUntil ? R->said : mid >= 0 && mid < ringN ? ring[mid]->name : "";
    if (na > 0.004f && t) {
        const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_TITLE_LARGE, t, 270, 1, FIG_TEXT_CENTER);
        if (l) fig_layer(l, f, FIG_REF_C - 135 + (mid - R->pos.value) * 60, 52, th->onBackground, na);
    }
}
static void press(float x, float y, bool d) { if (R && d) { R->x0 = x; R->y0 = y; } }
static void tap(float x, float y)
{
    if (!R || !ringN || R->going || y < CY - R0 - 24 || y > CY + R0 + 4) return;
    if (fabsf(x - FIG_REF_C) <= R0) open_one(R->at);
    else go(R->at + (x > FIG_REF_C ? 1 : -1));
}
static bool drag(int p, int axis, float dx, float dy, float v)
{
    if (!R || R->going) return false;
    if (!ringN) { if (p == FIG_DRAG_END && axis == 0 && dx < -60 && !fig_nav_raw_cancel()) fig_nav_back(); return axis == 0; }
    if (p == FIG_DRAG_BEGIN) {
        R->pulling = axis == 1 && hypotf(R->x0 - FIG_REF_C, R->y0 - CY) < R0 + 20;
        R->paging = axis == 0;
        R->from = R->pos.value;
    }
    if (R->paging) {                     // the row follows the finger, less past its ends
        float q = R->from - dx / STEP, hi = (float)(ringN - 1);
        if (q < 0) q *= 0.35f;
        const float past = q - hi;       // left past the last one: they go
        if (past > 0) q = hi + past * 0.6f;
        if (p != FIG_DRAG_END) { fig_spring_snap(&R->pos, q); return true; }
        R->paging = false;
        // a flick: the next one, however fast; else the nearest
        const int near = (int)floorf(q + 0.5f), was = (int)floorf(R->from + 0.5f);
        const bool flick = !fig_nav_raw_cancel() && fabsf(v) > 350 && fabsf(dx) > 20 && (v < 0) == (dx < 0);
        if (was == ringN - 1 && !fig_nav_raw_cancel() && (past > 0.4f ? v < 350 : flick && dx < 0)) { go(was); fig_sfx(FIG_SFX_CLICK); fig_nav_back(); return true; }
        go(flick && near == was ? was + (dx < 0 ? 1 : -1) : near);
        return true;
    }
    if (!R->pulling) return false;
    float up = -dy > 0 ? -dy : dy > 0 ? -sqrtf(dy) : 0;
    if (p != FIG_DRAG_END) { fig_spring_snap(&R->up, up); return true; }
    R->pulling = false;
    if (!fig_nav_raw_cancel() && (up > THROW || (up > 24 && v < -600))) { R->going = true; fig_sfx(FIG_SFX_CLICK); fig_spring_to(&R->up, 260); }
    else fig_spring_to(&R->up, 0);
    return true;
}
static bool claim(float x, float y) { (void)x; (void)y; return R && ringN && R->at > 0; }      // (on the first one a swipe right is back)
static bool rotary(int n) { if (!R || !ringN || R->going) return false; int was = R->at; go(R->at + (n > 0 ? 1 : -1)); return R->at != was; }
static const char *edge(int *icon, bool *tonal) { (void)icon; *tonal = true; return ringN ? "Close all" : NULL; }

const fig_screen_t FIG_SCREEN_RECENTS = { .name = "recents", .enter = enter, .step = step, .draw = draw, .press = press, .tap = tap,
                                          .drag = drag, .swipe_claim = claim, .rotary = rotary, .edge_action = edge, .edge_tap = close_all };

void fig__recent_open(void)
{
    extern void fig__nav_shell(const fig_screen_t *to);
    fig_dialogs_close_now();
    fig__nav_shell(&FIG_SCREEN_RECENTS);     // the app in front goes as it does for the launcher, these come up under it
}
