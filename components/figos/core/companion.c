// IDK Companion's messages (companion.h, docs/r1-extensions.md). The state is one block in PSRAM, made at the first use.
#include "companion.h"
#include "letters.h"
#include "gfx.h"
#include "figos.h"
#include "../sys/face.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "fig_err.h"
#include "fig_notify.h"
#include "jpeg.h"
#include "voice_clip.h"

double fig_now(void);
bool fig__wall_set(const uint8_t *jpeg, int n);      // sys/wall.c
bool fig__wall_frame(int i, const uint8_t *jpeg, int n);
void fig__wall_play(void);

__attribute__((weak)) bool board_companion_link(void) { return false; }
__attribute__((weak)) int board_companion_recv(void *buf, int cap) { (void)buf; (void)cap; return 0; }

#define MSG 128                          // a message, at most
#define TXN 12                           // messages waiting for the link
#define OFFLINE_S 6                      // a link gone this long is gone (it drops and comes back within a few seconds)
#define ANSWER_S 12                      // a small request's answer
#define VOICE_S 45                       // a clip's transcription and its reply
#define ASK_S 60                         // Gemini's answer
#define SOS_AGAIN_S 3                    // an SOS nobody answered goes again
#define SOS_S 90                         // … for this long
#define MEDIA_AGAIN_S 5                  // the player asked for again while nothing has come

typedef struct { uint8_t n, b[MSG]; } tx_t;
typedef struct { cp_state_t state; cp_err_t err; double until; } req_t;
#define PICS 48
#define PIC_PART 117                     // a picture's bytes in one message
#define PIC_BYTES (48 * 1024)            // its JPEG, at most
#define PIC_SIDE 400
#define PIC_AGAIN_S 15                   // asked for again: a part was lost, or the phone has none
#define BLOB_MAX 4096                    // a notification, a list of chats, a chat: in parts of BLOB_PART bytes
#define BLOB_PART 118
#define NOTES_WAIT 6
// jpg: what came, kept (but for the camera's and the covers): its pixels are made from it when it is drawn, and only the last few of a kind
// have any. 32 icons of the store's were 330 KB of pixels, and its list had no memory left for its rows' pictures (a watch's report of 0x10041)
typedef struct { uint8_t kind, id, asked; uint16_t w, h; uint16_t *px; uint8_t *jpg; int len; uint32_t v; double at, used; uint8_t moves, shown; double from; } pic_t;
// moves: how many pictures it is (a sticker, a GIF; 0: one that stands still): jpg is then "MV", how many, 10 ms each, their lengths, their JPEGs
#define MOVES_MAX 20
#define MOVES_S 12                       // it plays so long from when it comes in sight, then stands still on its first

static struct {
    tx_t tx[TXN];
    int txn;
    double linkAt;                       // when the link was last there
    bool linked;
    // the clip on its way (one)
    voice_clip_t *clip;
    size_t clipN, clipAt;
    uint16_t seq;
    uint8_t again;                       // sent again after the phone missed a part
    uint32_t key;
    req_t reply;
    uint32_t noteKey;                    // the notification replies are for, and its first words (R1N): 0 told, or none
    char noteTitle[45], noteText[77];
    // Gemini
    req_t ask;
    uint32_t askV;
    int heardN, answerN, part;
    bool typed;                          // asked in words: what was asked is known here
    bool heardAll;                       // the phone's last part of what it heard came
    char heard[256], answer[CP_ANSWER_MAX];
    // the player
    bool heardOf;                        // it said something since the link came
    uint8_t noAccess;
    cp_media_t m;
    double posAt, askedAt, queueAskedAt;
    uint32_t queueHave;
    uint8_t queueTotal, queueTries;
    req_t find;
    cp_item_t found[CP_FOUND_MAX];
    uint16_t foundHave;
    uint8_t foundN;
    // pictures: those here, and the one coming
    pic_t *pic;
    int picN;
    uint32_t picV;
    uint8_t *jpg, jpgKind, jpgId, jpgSeq, jpgGot[PIC_BYTES / PIC_PART / 8 + 1];
    int jpgLen, jpgLeft;
    // the calendar
    req_t cal;
    cp_event_t *ev;
    int evN, evIn, evTotal;
    uint32_t evV;
    cp_item_t q[CP_QUEUE_MAX], qIn[CP_QUEUE_MAX];
    // calls
    req_t dial;
    cp_contact_t favs[CP_FAVS_MAX];
    int favsN;
    uint32_t favsV;
    // SOS
    req_t sos;
    uint8_t sosKind, sosId;
    cp_sos_how_t sosHow;
    double sosNext;
    // the weather
    cp_weather_t wx;
    req_t wxReq;
    uint32_t wxV;
    double wxAskedAt;
    // the phone's camera: the picture shown and the one coming, made while it's open
    cp_mouse_t mouse;
    cp_cam_t cam;
    double camAliveAt;
    // the store
    req_t store, get;
    cp_store_item_t *shelf;
    int shelfN;
    uint32_t shelfV, shelfHave;
    char getId[16];
    int getPct;
    req_t more;
    char *moreText;                      // STORE_TEXT
    int moreN, morePart, shots;
    // the firmware
    cp_update_t up;
    // notifications and chats: a blob on its way (R1K 0x10), the notifications not shown yet, the lists as they came
    uint8_t *blob, blobKind, blobSeq, blobGot[BLOB_MAX / BLOB_PART / 8 + 1];
    int blobLen, blobLeft;
    char *note[NOTES_WAIT];
    int noteN;
    uint32_t noteCame, noteLast, noteLastSum;
    req_t chats, lines;
    char *chatsText, *linesText;
    int chatsBytes, linesBytes;
    uint32_t chatsV, linesV, chatId;
    int chatsN, linesN;
    cp_chat_t chat[CP_CHATS_MAX];
    cp_line_t line[CP_LINES_MAX];
} *S;

static bool st(void)
{
    if (!S) {
        S = heap_caps_calloc(1, sizeof *S, MALLOC_CAP_SPIRAM);
        if (S) { S->linkAt = -1e9; S->m.volume = -1; }
    }
    return S != NULL;
}

static bool link_now(void) { return board_companion_link(); }
bool cp_on(void) { return link_now() || (S && fig_now() - S->linkAt < OFFLINE_S); }

const char *cp_err_title(cp_err_t e)
{
    switch (e) {
    case CP_ERR_OFFLINE: return "Phone not connected";
    case CP_ERR_NO_ANSWER: return "No answer from the phone";
    case CP_ERR_NO_SPEECH: return "Didn't catch that";
    case CP_ERR_NO_KEY: return "Add a Gemini key";
    case CP_ERR_NO_NET: return "Phone is offline";
    case CP_ERR_PERMISSION: return "Not allowed yet";
    case CP_ERR_MEMORY: return "Not enough memory";
    case CP_ERR_MIC: return "The mic didn't start";
    case CP_ERR_ROOM: return "Storage is full";
    case CP_ERR_BATTERY: return "Charge the watch first";
    case CP_ERR_SERVER: return "The site didn't answer";
    case CP_ERR_PLACE: return "Location unknown";
    default: return "That didn't work";
    }
}
const char *cp_err_text(cp_err_t e)
{
    switch (e) {
    case CP_ERR_OFFLINE: return "Open VeloOS on your phone";
    case CP_ERR_NO_ANSWER: return "Check that VeloOS runs on it";
    case CP_ERR_NO_SPEECH: return "Speak closer to the watch";
    case CP_ERR_NO_KEY: return "In VeloOS on your phone, under Gemini";
    case CP_ERR_NO_NET: return "It needs the internet for this";
    case CP_ERR_PERMISSION: return "Allow it in VeloOS on your phone";
    case CP_ERR_MEMORY: return "Close an app and try again";
    case CP_ERR_MIC: return "End any call and try again";
    case CP_ERR_ROOM: return "Remove an app in Storage";
    case CP_ERR_BATTERY: return "It needs 30% or the charger";
    case CP_ERR_SERVER: return "Try again in a few minutes";
    case CP_ERR_PLACE: return "Allow location in VeloOS on your phone";
    default: return "Try again in a moment";
    }
}

// ----- sending -----

static int tx_raw(const void *b, int n)
{
    int rc = board_phone_rpc(b, n);
    return rc;
}

static int send_at(const void *msg, int n, bool first)
{
    if (!st()) return FIG_ERR_NO_MEM;
    if (n < 1 || n > MSG) return FIG_ERR_ARG;
    if (!cp_on()) return FIG_ERR_OFFLINE;
    if (!S->txn && tx_raw(msg, n) == FIG_OK) return FIG_OK;
    if (S->txn == TXN) return FIG_ERR_BUSY;
    int at = first ? 0 : S->txn;
    memmove(&S->tx[at + 1], &S->tx[at], (size_t)(S->txn - at) * sizeof S->tx[0]);
    S->tx[at].n = (uint8_t)n;
    memcpy(S->tx[at].b, msg, (size_t)n);
    S->txn++;
    return FIG_OK;
}
int cp_send(const void *msg, int n) { return send_at(msg, n, false); }

static bool pump_tx(void)                // false: the link takes no more now
{
    while (S->txn) {
        if (tx_raw(S->tx[0].b, S->tx[0].n) != FIG_OK) return false;
        memmove(&S->tx[0], &S->tx[1], (size_t)--S->txn * sizeof S->tx[0]);
    }
    return true;
}

bool cp_sending(void) { return S && (S->txn || (S->clip && S->clipAt < S->clipN)); }
bool cp_waiting(void)
{
    if (!S) return false;
    const req_t *r[] = { &S->reply, &S->ask, &S->sos, &S->dial, &S->get };
    for (int i = 0; i < 5; i++) if (r[i]->state == CP_SENDING || r[i]->state == CP_WORKING) return true;
    return false;
}

static bool open_req(const req_t *r) { return r->state == CP_SENDING || r->state == CP_WORKING; }
static void fail(req_t *r, cp_err_t e) { r->state = CP_FAILED; r->err = e; }
static void done(req_t *r) { r->state = CP_DONE; r->err = CP_OK; }
static cp_err_t err_of(int rc) { return rc == FIG_ERR_OFFLINE ? CP_ERR_OFFLINE : rc == FIG_ERR_NO_MEM ? CP_ERR_MEMORY : CP_ERR_REFUSED; }

// ----- a clip (voice_clip.c), sent part by part -----
static void clip_free(void) { vc_free(S->clip); S->clip = NULL; S->clipN = S->clipAt = 0; }

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static bool asks(uint32_t key) { return key == CP_ASK || key == CP_DICTATE; }
static req_t *clip_req(void) { return asks(S->key) ? &S->ask : &S->reply; }

static void pump_clip(double t)
{
    while (S->clip && S->clipAt < S->clipN) {
        uint8_t m[MSG] = { 'R', '1', 'V' };
        bool first = S->clipAt == 0;
        int h = first ? 12 : 10;
        size_t k = S->clipN - S->clipAt;
        if (k > (size_t)(MSG - h)) k = (size_t)(MSG - h);
        m[3] = (uint8_t)((first ? 1 : 0) | (S->clipAt + k == S->clipN ? 2 : 0));
        put32(m + 4, S->key);
        m[8] = (uint8_t)S->seq; m[9] = (uint8_t)(S->seq >> 8);
        if (first) { m[10] = 8000 & 0xFF; m[11] = 8000 >> 8; }
        vc_read(S->clip, S->clipAt, m + h, k);
        if (tx_raw(m, h + (int)k) != FIG_OK) return;
        S->clipAt += k; S->seq++;
        if (S->clipAt == S->clipN) {     // all of it gone: kept until the phone says it has it
            clip_req()->state = CP_WORKING;
            clip_req()->until = t + ANSWER_S;     // to say it has it (R1V 2); then as long as the words take
        }
    }
}

static void cut(char *to, size_t cap, const char *s, int n);
void cp_reply_about(uint32_t key, const char *title, const char *text)
{
    if (!st()) return;
    S->noteKey = key;
    cut(S->noteTitle, sizeof S->noteTitle, title, (int)strlen(title));
    cut(S->noteText, sizeof S->noteText, text, (int)strlen(text));
}
// Which notification the reply is for, before the reply: the key is this watch's own (its clock, its cut of the words),
// so the phone finds the message by its words
static void tell_note(uint32_t key)
{
    if (S->noteKey != key || asks(key)) return;
    uint8_t m[MSG] = { 'R', '1', 'N' };
    int a = (int)strlen(S->noteTitle), b = (int)strlen(S->noteText);
    put32(m + 3, key);
    memcpy(m + 7, S->noteTitle, (size_t)a + 1);
    memcpy(m + 8 + a, S->noteText, (size_t)b);
    cp_send(m, 8 + a + b);
}

int cp_reply_voice(uint32_t key, voice_clip_t *c)
{
    if (!st()) { vc_free(c); return FIG_ERR_NO_MEM; }
    if (!c || !c->bytes) { vc_free(c); return FIG_ERR_ARG; }
    clip_free();
    S->key = key;
    req_t *r = clip_req();
    *r = (req_t){ .state = CP_SENDING };
    S->typed = false;
    if (asks(key)) { S->heardN = S->answerN = S->part = 0; S->heard[0] = S->answer[0] = 0; S->heardAll = false; S->askV++; }
    if (!cp_on()) { vc_free(c); fail(r, CP_ERR_OFFLINE); return FIG_ERR_OFFLINE; }
    S->clip = c; S->clipN = c->bytes;
    S->seq = 0; S->again = 0;
    tell_note(key);
    if (pump_tx()) pump_clip(fig_now());
    return FIG_OK;
}

int cp_reply_text(uint32_t key, const char *s)
{
    if (!st()) return FIG_ERR_NO_MEM;
    uint8_t m[MSG] = { 'R', '1', 'R', 0 };
    size_t n = s ? strlen(s) : 0;
    if (!n) return FIG_ERR_ARG;
    if (n > MSG - 8) { n = MSG - 8; while (n && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }    // never half a letter
    put32(m + 4, key);
    memcpy(m + 8, s, n);
    if (cp_on()) tell_note(key);
    int rc = cp_send(m, 8 + (int)n);
    S->key = key;
    S->reply = (req_t){ .state = CP_WORKING, .until = fig_now() + ANSWER_S };
    if (rc != FIG_OK) fail(&S->reply, err_of(rc));
    return rc;
}

cp_state_t cp_reply_state(cp_err_t *err, float *progress)
{
    if (err) *err = S ? S->reply.err : CP_OK;
    if (progress) *progress = S && S->clipN && !asks(S->key) ? (float)S->clipAt / S->clipN : 0;
    return S ? S->reply.state : CP_IDLE;
}
void cp_reply_cancel(void)
{
    if (!S) return;
    if (!asks(S->key)) clip_free();
    S->reply = (req_t){ 0 };
}

// ----- Gemini -----

static void append(char *to, int cap, int *n, const uint8_t *s, int k);

void cp_ask(cp_ask_t *o)
{
    memset(o, 0, sizeof *o);
    o->heard = o->answer = "";
    if (!S) return;
    o->state = S->ask.state; o->err = S->ask.err; o->version = S->askV;
    o->progress = S->clipN && asks(S->key) ? (float)S->clipAt / S->clipN : 0;
    o->heard = S->heard; o->answer = S->answer;
    o->heard_all = S->heardAll;
}
int cp_ask_text(const char *s)
{
    if (!st()) return FIG_ERR_NO_MEM;
    uint8_t m[MSG] = { 'R', '1', 'G', 4 };
    size_t n = s ? strlen(s) : 0;
    if (!n) return FIG_ERR_ARG;
    if (n > MSG - 4) { n = MSG - 4; while (n && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }
    memcpy(m + 4, s, n);
    clip_free();
    S->key = CP_ASK;
    S->heardN = S->answerN = S->part = 0; S->heard[0] = S->answer[0] = 0; S->heardAll = false; S->askV++;
    append(S->heard, sizeof S->heard, &S->heardN, m + 4, (int)n);
    S->typed = true;
    int rc = cp_send(m, 4 + (int)n);
    S->ask = (req_t){ .state = CP_WORKING, .until = fig_now() + ASK_S };
    if (rc != FIG_OK) fail(&S->ask, err_of(rc));
    return rc;
}
void cp_ask_cancel(void)
{
    if (!S) return;
    if (asks(S->key)) clip_free();
    if (open_req(&S->ask)) cp_send("R1G\x03", 4);        // (it stops asking)
    S->ask = (req_t){ 0 };
}
int cp_open_assistant(void) { return cp_send("R1G\0", 4); }

static void append(char *to, int cap, int *n, const uint8_t *s, int k)
{
    if (k > cap - 1 - *n) { k = cap - 1 - *n; while (k > 0 && (s[k] & 0xC0) == 0x80) k--; }
    if (k <= 0) return;
    memcpy(to + *n, s, (size_t)k);
    *n += k; to[*n] = 0;
}

static void on_gemini(const uint8_t *m, int n)           // m: after "R1G"
{
    if (!open_req(&S->ask)) return;                      // an answer to a question that was dropped
    S->ask.until = fig_now() + ASK_S;
    switch (m[0]) {
    case 0x20:                                           // what was heard: flags (bit 0: the last part), text
        if (n < 2) return;
        clip_free();                                     // (it has the clip)
        S->ask.state = CP_WORKING;
        if (!S->typed) append(S->heard, sizeof S->heard, &S->heardN, m + 2, n - 2);
        if (m[1] & 1) S->heardAll = true;
        break;
    case 0x21:                                           // the answer: part, flags (bit 0: the last), text
        if (n < 3) return;
        if (m[1] != (uint8_t)S->part) return;            // one sent twice
        S->part++;
        append(S->answer, sizeof S->answer, &S->answerN, m + 3, n - 3);
        if (m[2] & 1) { clip_free(); done(&S->ask); }
        break;
    case 0x2F: {
        static const cp_err_t E[] = { CP_ERR_REFUSED, CP_ERR_NO_KEY, CP_ERR_NO_SPEECH, CP_ERR_NO_NET, CP_ERR_REFUSED };
        clip_free();
        fail(&S->ask, n > 1 && m[1] < 5 ? E[m[1]] : CP_ERR_REFUSED);
        break;
    }
    default: return;
    }
    S->askV++;
}

// ----- the player -----

// "one|two" into two strings, each cut at a whole character
static void cut(char *to, size_t cap, const char *s, int n)
{
    if (n > (int)cap - 1) { n = (int)cap - 1; while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }
    memcpy(to, s, (size_t)n); to[n] = 0;
}
static void pair(const uint8_t *s, int n, char *a, size_t ac, char *b, size_t bc)
{
    const uint8_t *bar = memchr(s, '|', (size_t)n);
    int k = bar ? (int)(bar - s) : n;
    cut(a, ac, (const char *)s, k);
    cut(b, bc, bar ? (const char *)bar + 1 : "", bar ? n - k - 1 : 0);
}

static int pos_now(void)
{
    int p = S->m.pos_s;
    if (S->m.now.playing) p += (int)(fig_now() - S->posAt);
    return S->m.dur_s && p > S->m.dur_s ? S->m.dur_s : p;
}

static void queue_state(cp_queue_state_t q, int n)
{
    if (S->m.queue == q && S->m.queue_n == n) return;
    S->m.queue = q; S->m.queue_n = n; S->m.version++;
}

static void on_media(const uint8_t *m, int n)            // m: after "R1M"
{
    cp_media_t *M = &S->m;
    S->heardOf = true;
    if (m[0] == 0x10 && n >= 2) {                        // what plays: playing, "title|artist"
        fig_media_t f = { .available = true, .playing = m[1] != 0 };
        pair(m + 2, n - 2, f.title, sizeof f.title, f.artist, sizeof f.artist);
        S->noAccess = 0;
        if (strcmp(f.title, M->now.title) || strcmp(f.artist, M->now.artist)) { M->pos_s = M->dur_s = 0; S->posAt = fig_now(); cp_pic_drop(CP_PIC_COVER); }
        else if (f.playing != M->now.playing) { M->pos_s = pos_now(); S->posAt = fig_now(); }
        if (memcmp(&f, &M->now, sizeof f)) { M->now = f; M->version++; }
    } else if (m[0] == 0x11 && n >= 3) {                 // an item of the queue: which, how many, "title|artist"
        int i = m[1], total = m[2] > CP_QUEUE_MAX ? CP_QUEUE_MAX : m[2];
        S->queueAskedAt = 0;
        if (!total) { queue_state(CP_QUEUE_EMPTY, 0); return; }
        if (i >= total) return;
        if (i == 0 || total != S->queueTotal) { S->queueHave = 0; S->queueTotal = (uint8_t)total; }
        pair(m + 3, n - 3, S->qIn[i].title, sizeof S->qIn[i].title, S->qIn[i].artist, sizeof S->qIn[i].artist);
        S->queueHave |= 1u << i;
        if (S->queueHave != (1u << total) - 1) { S->queueAskedAt = fig_now(); return; }     // (the rest is asked for again if it doesn't come)
        if (memcmp(S->q, S->qIn, (size_t)total * sizeof S->q[0]) || M->queue_n != total) { M->version++; cp_pic_drop(CP_PIC_QUEUE); }
        memcpy(S->q, S->qIn, sizeof S->q);               // shown whole, never half a list
        queue_state(CP_QUEUE_ON, total);
    } else if (m[0] == 0x12 && n >= 2) {                 // 0 nothing plays, 1 no access to the players, 2 this player shares no queue
        if (m[1] == 2) { S->queueAskedAt = 0; queue_state(CP_QUEUE_UNSHARED, 0); return; }
        S->noAccess = m[1] == 1;
        memset(&M->now, 0, sizeof M->now);
        S->queueAskedAt = 0; queue_state(CP_QUEUE_EMPTY, 0);
        M->version++;
    } else if (m[0] == 0x13 && n >= 6) {                 // position s, length s (u16 each), volume 0…100
        int dur = m[3] | m[4] << 8, vol = m[5] > 100 ? -1 : m[5];
        if (dur != M->dur_s || vol != M->volume) M->version++;
        M->pos_s = m[1] | m[2] << 8; S->posAt = fig_now();
        M->dur_s = dur; M->volume = vol;
    } else if (m[0] == 0x14 && n >= 3 && open_req(&S->find)) {      // a song found: which, how many, "title|artist"
        int i = m[1], total = m[2] > CP_FOUND_MAX ? CP_FOUND_MAX : m[2];
        if (!total) { S->foundN = 0; done(&S->find); return; }
        if (i >= total) return;
        pair(m + 3, n - 3, S->found[i].title, sizeof S->found[i].title, S->found[i].artist, sizeof S->found[i].artist);
        S->foundN = (uint8_t)total; S->foundHave |= (uint16_t)(1u << i);
        if (S->foundHave == (1u << total) - 1) done(&S->find);
    } else if (m[0] == 0x15) {                           // the player's name
        char was[sizeof M->player];
        memcpy(was, M->player, sizeof was);
        cut(M->player, sizeof M->player, (const char *)m + 1, n - 1);
        if (strcmp(was, M->player)) M->version++;
    } else if (m[0] == 0x16 && n >= 2 && open_req(&S->find)) fail(&S->find, m[1] == 1 ? CP_ERR_NO_NET : CP_ERR_SERVER);
}
int cp_media_search(const char *s)
{
    if (!st()) return FIG_ERR_NO_MEM;
    uint8_t m[MSG] = { 'R', '1', 'M', 9 };
    char w[MSG - 4 + 1];
    cut(w, sizeof w, s, (int)strlen(s));
    int n = (int)strlen(w);
    if (!n) return FIG_ERR_ARG;
    memcpy(m + 4, w, (size_t)n);
    if (n == 1) m[4 + n++] = ' ';                        // (5 bytes is a button's message)
    cp_pic_drop(CP_PIC_FOUND);
    S->foundHave = 0; S->foundN = 0;
    int rc = cp_send(m, 4 + n);
    S->find = (req_t){ .state = CP_WORKING, .until = fig_now() + 2 * ANSWER_S };
    if (rc != FIG_OK) fail(&S->find, err_of(rc));
    return rc;
}
cp_state_t cp_media_found(cp_err_t *err, int *n)
{
    if (err) *err = S ? S->find.err : CP_OK;
    if (n) *n = S && S->find.state == CP_DONE ? S->foundN : 0;
    return S ? S->find.state : CP_IDLE;
}
bool cp_media_found_item(int i, cp_item_t *o)
{
    if (!S || i < 0 || i >= S->foundN) return false;
    *o = S->found[i];
    return true;
}
int cp_media_play_found(int i) { return cp_send((uint8_t[]){ 'R', '1', 'M', 10, (uint8_t)i }, 5); }

// ----- pictures -----

#define PIC_NONE 9                       // pic_t.asked: the phone has no such picture
#define PIC_WAIT_S 2.5                   // from asking, or its last part, before the next is asked for
static pic_t *pic_at(int kind, int id, bool make)
{
    if (!S->pic && (!make || !(S->pic = heap_caps_calloc(PICS, sizeof *S->pic, MALLOC_CAP_SPIRAM)))) return NULL;
    for (int i = 0; i < S->picN; i++) if (S->pic[i].kind == kind && S->pic[i].id == id) return &S->pic[i];
    if (!make || S->picN == PICS) return NULL;
    pic_t *p = &S->pic[S->picN++];
    *p = (pic_t){ .kind = (uint8_t)kind, .id = (uint8_t)id };
    return p;
}
static bool pic_have(const pic_t *p) { return p->px || p->jpg; }
/// Small ones are asked for three at a time: the phone sends them one after the other (Pictures.kt), so the next is on its way while
/// this one still comes. Larger ones one by one: the radio takes a second or so for each.
static bool pic_coming(int kind, double t)
{
    int n = 0;
    for (int i = 0; i < S->picN; i++) {
        const pic_t *p = &S->pic[i];
        if (p->kind == CP_PIC_CAMERA || pic_have(p) || !p->asked || p->asked >= PIC_NONE || t - p->at >= PIC_WAIT_S) continue;
        if (p->kind != kind) return true;
        n++;
    }
    return n >= (kind == CP_PIC_ICON || kind == CP_PIC_QUEUE || kind == CP_PIC_FOUND || kind == CP_PIC_FACE ? 3 : 1);
}
/// How many of a kind have pixels (0: as they came, all of them).
static const uint8_t *pic_jpeg(const pic_t *p, int i, int *len)
{
    *len = p->len;
    if (!p->moves) return p->jpg;
    const uint8_t *l = p->jpg + 4, *b = l + 2 * p->moves;
    for (int k = 0; k < i; k++) b += l[2 * k] | l[2 * k + 1] << 8;
    *len = l[2 * i] | l[2 * i + 1] << 8;
    return b;
}
static int pic_keep(int kind) { return kind == CP_PIC_ICON || kind == CP_PIC_QUEUE || kind == CP_PIC_FOUND || kind == CP_PIC_FACE ? 4 : kind == CP_PIC_SHOT || kind == CP_PIC_NOTE ? 2 : 0; }
static void pic_free(int i) { heap_caps_free(S->pic[i].px); heap_caps_free(S->pic[i].jpg); S->pic[i] = S->pic[--S->picN]; }
/// Its pixels, from its JPEG. The one of its kind drawn longest ago gives its own for them (not one of this moment's: those are on the glass).
static bool pic_pixels(pic_t *p, double t)
{
    int w, h, n = 0, old = -1, len;
    const uint8_t *jpg = pic_jpeg(p, 0, &len);
    if (!fig__jpeg_size(jpg, (size_t)len, &w, &h)) return false;
    for (int i = 0; i < S->picN; i++) {
        pic_t *q = &S->pic[i];
        if (q == p || q->kind != p->kind || !q->px || !q->jpg) continue;
        n++;
        if (t - q->used > 0.3 && (old < 0 || q->used < S->pic[old].used)) old = i;
    }
    uint16_t *px = NULL;
    if (n >= pic_keep(p->kind) && old >= 0) {
        pic_t *q = &S->pic[old];
        if (q->w == w && q->h == h) px = q->px; else heap_caps_free(q->px);
        q->px = NULL;
    }
    if (!px) px = heap_caps_malloc((size_t)(w * h) * 2, MALLOC_CAP_SPIRAM);
    if (!px) return false;
    if (!fig__jpeg(jpg, (size_t)len, px, w, h)) { heap_caps_free(px); return false; }
    p->shown = 0;
    p->px = px; p->w = (uint16_t)w; p->h = (uint16_t)h;
    return true;
}
/// The next of one that moves, when it is time: not while a list goes by, whose rows would all be drawn anew for it.
static void pic_move(pic_t *p, double t, double before)
{
    if (gfx_live_now() || fig_nav_moving()) { p->from = t; return; }
    if (t - before > 0.5) p->from = t;
    const int ms = p->jpg[3] * 10, k = t - p->from > MOVES_S ? 0 : (int)((t - p->from) * 1000 / ms) % p->moves;
    int len, w, h;
    if (k == p->shown) return;
    const uint8_t *b = pic_jpeg(p, k, &len);
    if (fig__jpeg_size(b, (size_t)len, &w, &h) && w == p->w && h == p->h && fig__jpeg(b, (size_t)len, p->px, w, h)) p->v = ++S->picV;
    p->shown = (uint8_t)k;
}
const uint16_t *cp_pic(cp_pic_kind_t kind, int id, int *w, int *h, uint32_t *version)
{
    if (!st()) return NULL;
    pic_t *p = pic_at(kind, id, true);
    if (!p) return NULL;
    const double t = fig_now(), before = p->used;
    p->used = t;
    if (!p->px && p->jpg) pic_pixels(p, t);
    if (p->px && p->moves) pic_move(p, t, before);
    if (!pic_have(p) && p->asked < 3 && (!p->asked || t - p->at > PIC_AGAIN_S) && cp_on() && S->txn < TXN / 2 && !pic_coming(kind, t))   // (a list's icons don't fill the queue the buttons use)
        if (cp_send((uint8_t[]){ 'R', '1', 'J', 1, (uint8_t)kind, (uint8_t)id }, 6) == FIG_OK) { p->asked++; p->at = t; }
    if (w) *w = p->w;
    if (h) *h = p->h;
    if (version) *version = p->v;
    return p->px;
}
void cp_pic_drop(cp_pic_kind_t kind)
{
    if (!S || !S->pic) return;
    for (int i = S->picN - 1; i >= 0; i--)
        if (S->pic[i].kind == kind) pic_free(i);
    if (!S->picN) { heap_caps_free(S->pic); S->pic = NULL; }
    if (S->jpgKind == kind) { heap_caps_free(S->jpg); S->jpg = NULL; S->jpgKind = 0; }
}
void cp_pic_trim(cp_pic_kind_t kind, int keep)
{
    for (;;) {
        int old = -1, n = 0;
        for (int i = 0; S && S->pic && i < S->picN; i++) {
            if (S->pic[i].kind != kind) continue;
            n++;
            if (old < 0 || S->pic[i].used < S->pic[old].used) old = i;
        }
        if (n <= keep || fig_now() - S->pic[old].used < 0.5) return;      // (that one is on the glass)
        pic_free(old);
    }
}
bool cp_pic_here(cp_pic_kind_t kind, int id) { const pic_t *p = S ? pic_at(kind, id, false) : NULL; return p && (pic_have(p) || p->asked >= 3); }
bool cp_pic_want(cp_pic_kind_t kind, int id)
{
    if (!st() || pic_coming(kind, fig_now())) return false;
    pic_t *p = pic_at(kind, id, true);
    if (!p || pic_have(p) || p->asked) return false;
    cp_pic(kind, id, NULL, NULL, NULL);
    return p->asked != 0;
}
const uint8_t *cp_pic_jpeg(cp_pic_kind_t kind, int id, int *n) { const pic_t *p = S ? pic_at(kind, id, false) : NULL; *n = p && p->jpg ? p->len : 0; return p ? p->jpg : NULL; }
bool cp_pic_put(cp_pic_kind_t kind, int id, const void *jpeg, int n)
{
    int w, h;
    pic_t *p;
    if (n < 1 || n > PIC_BYTES || !fig__jpeg_size(jpeg, (size_t)n, &w, &h) || w > PIC_SIDE || h > PIC_SIDE || !st() || !(p = pic_at(kind, id, true)) || pic_have(p)) return false;
    if (!(p->jpg = heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM))) return false;
    memcpy(p->jpg, jpeg, (size_t)n);
    p->len = n; p->w = (uint16_t)w; p->h = (uint16_t)h; p->v = ++S->picV;
    return true;
}
static bool pic_whole(int kind, int id)                  // all of the JPEG is here
{
    if (kind == CP_PIC_WALL) return id ? fig__wall_frame(id, S->jpg, S->jpgLen) : fig__wall_set(S->jpg, S->jpgLen);
    int w, h;
    if (S->jpgLen > 8 && S->jpg[0] == 'M' && S->jpg[1] == 'V') {        // one that moves: in place of the still one that came first
        pic_t *p = pic_at(kind, id, false), was = { 0 };
        const int n = S->jpg[2];
        int all = 4 + 2 * n, len;
        if (!p || !pic_keep(kind) || n < 2 || n > MOVES_MAX || S->jpg[3] < 4 || S->jpgLen < all) return false;
        for (int i = 0; i < n; i++) all += S->jpg[4 + 2 * i] | S->jpg[5 + 2 * i] << 8;
        was.jpg = S->jpg; was.len = S->jpgLen; was.moves = (uint8_t)n;
        const uint8_t *b = pic_jpeg(&was, 0, &len);
        if (all != S->jpgLen || !fig__jpeg_size(b, (size_t)len, &w, &h) || w > PIC_SIDE || h > PIC_SIDE) return false;
        heap_caps_free(p->px); heap_caps_free(p->jpg);
        p->px = NULL; p->jpg = S->jpg; p->len = S->jpgLen; p->moves = (uint8_t)n; p->from = fig_now(); S->jpg = NULL;
        p->w = (uint16_t)w; p->h = (uint16_t)h; p->v = ++S->picV;
        gfx_sprites_recheck();
        return true;
    }
    if (!fig__jpeg_size(S->jpg, (size_t)S->jpgLen, &w, &h) || w > PIC_SIDE || h > PIC_SIDE) return false;
    pic_t *p = pic_at(kind, id, false);
    if (!p) return false;                                // (nobody waits for it any more)
    if (pic_keep(kind)) {                                // it is kept as it came
        heap_caps_free(p->px); heap_caps_free(p->jpg);
        p->px = NULL; p->jpg = S->jpg; p->len = S->jpgLen; p->moves = 0; S->jpg = NULL;
        p->w = (uint16_t)w; p->h = (uint16_t)h; p->v = ++S->picV;
        return true;
    }
    if (p->w != w || p->h != h || !p->px) {
        heap_caps_free(p->px);
        p->px = heap_caps_malloc((size_t)(w * h) * 2, MALLOC_CAP_SPIRAM);
        p->w = (uint16_t)w; p->h = (uint16_t)h;
        if (!p->px) { p->w = p->h = 0; return false; }
    }
    bool ok = fig__jpeg(S->jpg, (size_t)S->jpgLen, p->px, w, h);
    p->v = ++S->picV;
    return ok;
}
bool cp_pic_arriving(void) { return S && S->jpg; }
static void on_picture(const uint8_t *m, int n)          // m: after "R1J": 0x10, kind, id, number, length, where, bytes
{
    if (m[0] == 0x14 && m[1] == CP_PIC_WALL) {           // the wallpaper taken away
        cp_send((uint8_t[]){ 'R', '1', 'J', 0x13, CP_PIC_WALL, 0, fig__wall_set(NULL, 0) }, 7);
        return;
    }
    if (m[0] == 0x15) { fig__wall_play(); fig_comp_changed("figos.wall"); return; }   // all its frames are here: shown once now
    if (m[0] == 0x11) {                                  // it has none
        pic_t *p = pic_at(m[1], m[2], false);
        if (p && !pic_have(p)) p->asked = PIC_NONE;
        return;
    }
    if (m[0] != 0x10 || n < 9) return;
    pic_t *wait = pic_at(m[1], m[2], false);
    if (wait) for (int i = 0; i < S->picN; i++) if (S->pic[i].kind == m[1] && S->pic[i].asked && !pic_have(&S->pic[i])) S->pic[i].at = fig_now();   // (it is on its way, those asked for after it behind it: waited for)
    int len = m[4] | m[5] << 8, at = m[6] | m[7] << 8, k = n - 8;
    if (!len || len > PIC_BYTES || at % PIC_PART || at + k > len || (k != PIC_PART && at + k != len)) return;
    if (!S->jpg || m[1] != S->jpgKind || m[2] != S->jpgId || m[3] != S->jpgSeq || len != S->jpgLen) {
        heap_caps_free(S->jpg);
        S->jpg = heap_caps_malloc((size_t)len, MALLOC_CAP_SPIRAM);
        S->jpgKind = m[1]; S->jpgId = m[2]; S->jpgSeq = m[3]; S->jpgLen = S->jpgLeft = len;
        memset(S->jpgGot, 0, sizeof S->jpgGot);
        if (!S->jpg) { S->jpgKind = 0; return; }
    }
    int part = at / PIC_PART;
    if (S->jpgGot[part >> 3] >> (part & 7) & 1) return;
    S->jpgGot[part >> 3] |= (uint8_t)(1 << (part & 7));
    memcpy(S->jpg + at, m + 8, (size_t)k);
    if (S->jpgLeft -= k) return;
    bool ok = pic_whole(m[1], m[2]);
    if (m[1] == CP_PIC_WALL) cp_send((uint8_t[]){ 'R', '1', 'J', 0x13, m[1], m[2], ok }, 7);
    heap_caps_free(S->jpg); S->jpg = NULL; S->jpgKind = 0;
}

// ----- the calendar -----

int cp_events_ask(int days)
{
    if (!st()) return FIG_ERR_NO_MEM;
    if (!S->ev) S->ev = heap_caps_calloc(CP_EVENTS_MAX, sizeof *S->ev, MALLOC_CAP_SPIRAM);
    S->cal = (req_t){ .state = CP_WORKING, .until = fig_now() + ANSWER_S };
    S->evIn = S->evTotal = 0;
    if (!S->ev) { fail(&S->cal, CP_ERR_MEMORY); return FIG_ERR_NO_MEM; }
    int rc = cp_send((uint8_t[]){ 'R', '1', 'E', 1, (uint8_t)days }, 5);
    if (rc != FIG_OK) fail(&S->cal, err_of(rc));
    S->evV++;
    return rc;
}
cp_state_t cp_events(cp_err_t *err, int *n, uint32_t *version)
{
    if (err) *err = S ? S->cal.err : CP_OK;
    if (n) *n = S ? S->evN : 0;
    if (version) *version = S ? S->evV : 0;
    return S ? S->cal.state : CP_IDLE;
}
bool cp_event(int i, cp_event_t *o)
{
    if (!S || !S->ev || i < 0 || i >= S->evN) return false;
    *o = S->ev[i];
    return true;
}
static void on_calendar(const uint8_t *m, int n)         // m: after "R1E": events in order, by when they start
{
    if (!S->ev || !open_req(&S->cal)) return;
    if (m[0] == 0x10 && n >= 12) {                       // which, how many, start, end, flags (bit 0: all day; 4…6: hue), "title|place"
        int total = m[2] > CP_EVENTS_MAX ? CP_EVENTS_MAX : m[2];
        if (m[1] != S->evIn || m[1] >= total) return;
        cp_event_t *e = &S->ev[S->evIn++];
        e->start = get32(m + 3); e->end = get32(m + 7);
        e->all_day = m[11] & 1; e->hue = m[11] >> 4 & 7;
        pair(m + 12, n - 12, e->title, sizeof e->title, e->place, sizeof e->place);
        S->cal.until = fig_now() + ANSWER_S;
        if (S->evIn == total) { S->evN = total; done(&S->cal); }
    } else if (m[0] == 0x10 && n >= 3 && !m[2]) { S->evN = 0; done(&S->cal); }
    else if (m[0] == 0x12 && n >= 2) fail(&S->cal, m[1] == 1 ? CP_ERR_PERMISSION : CP_ERR_REFUSED);
    else return;
    S->evV++;
}

void cp_media(cp_media_t *o)
{
    if (!st()) { memset(o, 0, sizeof *o); return; }
    *o = S->m;
    o->pos_s = pos_now();
    o->state = !cp_on() ? CP_MEDIA_OFFLINE : S->noAccess ? CP_MEDIA_NO_ACCESS : S->m.now.available ? CP_MEDIA_ON
             : S->heardOf || (S->askedAt && fig_now() - S->askedAt > 2 * MEDIA_AGAIN_S) ? CP_MEDIA_NONE : CP_MEDIA_ASKING;
}
bool cp_media_item(int i, cp_item_t *out)
{
    if (!S || i < 0 || i >= S->m.queue_n) return false;
    *out = S->q[i];
    return true;
}
int cp_media_cmd(int cmd, int arg)
{
    uint8_t m[5] = { 'R', '1', 'M', (uint8_t)cmd, (uint8_t)arg };
    int rc = cp_send(m, sizeof m);
    if (rc != FIG_OK) return rc;
    double t = fig_now();
    if (cmd == CP_MEDIA_REFRESH) {
        S->askedAt = S->queueAskedAt = t; S->queueTries = 0;
        if (S->m.queue != CP_QUEUE_ON) queue_state(CP_QUEUE_ASKING, 0);
    }
    if (cmd == FIG_MEDIA_PLAY || cmd == FIG_MEDIA_PAUSE) {      // as if it had: the phone's word, a moment later, is what counts
        S->m.pos_s = pos_now(); S->posAt = t;
        S->m.now.playing = cmd == FIG_MEDIA_PLAY; S->m.version++;
    }
    return FIG_OK;
}

// ----- calls -----

int cp_dial(const char *number)
{
    if (!st()) return FIG_ERR_NO_MEM;
    size_t n = number ? strlen(number) : 0;
    if (!n || n > 24) return FIG_ERR_ARG;
    uint8_t m[4 + 24] = { 'R', '1', 'D', 1 };
    memcpy(m + 4, number, n);
    int rc = cp_send(m, 4 + (int)n);
    S->dial = (req_t){ .state = CP_WORKING, .until = fig_now() + ANSWER_S };
    if (rc != FIG_OK) fail(&S->dial, err_of(rc));
    return rc;
}
cp_state_t cp_dial_state(cp_err_t *err) { if (err) *err = S ? S->dial.err : CP_OK; return S ? S->dial.state : CP_IDLE; }
int cp_favs(cp_contact_t *out, int max_n)
{
    int n = S ? S->favsN < max_n ? S->favsN : max_n : 0;
    if (n > 0) memcpy(out, S->favs, (size_t)n * sizeof *out);
    return n;
}
uint32_t cp_favs_version(void) { return S ? S->favsV : 0; }
int cp_favs_ask(void) { return cp_send("R1D\x02", 4); }

static void on_calls(const uint8_t *m, int n)            // m: after "R1D"
{
    if (m[0] == 0x11 && n >= 2) {                        // the call: 1 dials, 2 may not (the number is shown there), 0 failed
        if (!open_req(&S->dial)) return;
        if (m[1] == 1) done(&S->dial); else fail(&S->dial, m[1] == 2 ? CP_ERR_PERMISSION : CP_ERR_REFUSED);
    } else if (m[0] == 0x10 && n >= 3) {                 // a favourite: which, how many, "name|number"
        int i = m[1], total = m[2] > CP_FAVS_MAX ? CP_FAVS_MAX : m[2];
        if (!total) { S->favsN = 0; S->favsV++; return; }
        if (i >= total) return;
        pair(m + 3, n - 3, S->favs[i].name, sizeof S->favs[i].name, S->favs[i].number, sizeof S->favs[i].number);
        if (S->favsN > total) S->favsN = total;
        if (i + 1 > S->favsN) S->favsN = i + 1;
        S->favsV++;
    }
}

// ----- SOS -----

static void sos_send(double t)
{
    uint8_t m[5] = { 'R', '1', 'F', S->sosKind, S->sosId };      // (the same id each time: one call, however often it came)
    if (send_at(m, sizeof m, true) == FIG_OK) S->sosNext = t + SOS_AGAIN_S;
}
int cp_sos(uint8_t kind)
{
    if (!st()) return FIG_ERR_NO_MEM;
    double t = fig_now();
    S->sosKind = kind;
    S->sosId = S->sosId == 255 ? 1 : (uint8_t)(S->sosId + 1);
    S->sosHow = CP_SOS_ALARM;
    S->sos = (req_t){ .state = CP_SENDING, .until = t + SOS_S };
    S->sosNext = 0;
    sos_send(t);
    return FIG_OK;
}
cp_state_t cp_sos_state(cp_err_t *err, cp_sos_how_t *how)
{
    if (err) *err = S ? S->sos.err : CP_OK;
    if (how) *how = S ? S->sosHow : CP_SOS_ALARM;
    return S ? S->sos.state : CP_IDLE;
}
void cp_sos_end(void) { if (S) S->sos = (req_t){ 0 }; }

// ----- the weather -----

bool cp_weather(cp_weather_t *o)
{
    if (!S || !S->wx.w.received) { memset(o, 0, sizeof *o); return false; }
    *o = S->wx;
    return true;
}
uint32_t cp_weather_version(void) { return S ? S->wxV : 0; }
int cp_weather_ask(void)
{
    if (!st()) return FIG_ERR_NO_MEM;
    double t = fig_now();
    if (S->wxAskedAt && t - S->wxAskedAt < 10) return FIG_OK;
    int rc = cp_send("R1P\x01", 4);
    S->wxReq = (req_t){ .state = CP_WORKING, .until = t + ANSWER_S + 10 };        // (it asks its own server)
    if (rc == FIG_OK) S->wxAskedAt = t; else fail(&S->wxReq, err_of(rc));
    return rc;
}
cp_state_t cp_weather_state(cp_err_t *err) { if (err) *err = S ? S->wxReq.err : CP_OK; return S ? S->wxReq.state : CP_IDLE; }
static int wmo(uint8_t c) { return 100 + c; }
static void on_weather(const uint8_t *m, int n)          // m: after "R1P"
{
    cp_weather_t *x = &S->wx;
    if (m[0] == 0x10 && n >= 17) {                       // now: °C, code, feels, humidity, wind, flags (bit 0: day), first
        x->w.temp_c = (int8_t)m[1]; x->w.code = wmo(m[2]);          // hour, sunrise, sunset (UTC), the place
        x->feels_c = (int8_t)m[3]; x->humidity = m[4]; x->wind_kmh = m[5]; x->day = m[6] & 1;
        x->w.first_hour = m[7] % 24;
        x->w.sunrise = (time_t)get32(m + 8); x->w.sunset = (time_t)get32(m + 12);
        cut(x->w.city, sizeof x->w.city, (const char *)m + 16, n - 16);
        x->w.received = time(NULL);
        if (open_req(&S->wxReq)) done(&S->wxReq);
    } else if (m[0] == 0x11 && n >= 1 + 2 * FIG_WEATHER_HOURS) {
        for (int i = 0; i < FIG_WEATHER_HOURS; i++) { x->w.hour[i].temp_c = (int8_t)m[1 + 2 * i]; x->w.hour[i].code = wmo(m[2 + 2 * i]); }
    } else if (m[0] == 0x12 && n >= 1 + 3 * FIG_WEATHER_DAYS) {
        for (int i = 0; i < FIG_WEATHER_DAYS; i++) { x->w.day[i].lo_c = (int8_t)m[1 + 3 * i]; x->w.day[i].hi_c = (int8_t)m[2 + 3 * i]; x->w.day[i].code = wmo(m[3 + 3 * i]); }
    } else if (m[0] == 0x13 && n >= 2) {                 // it couldn't: 1 no internet, 2 the site, 5 it doesn't know where it is
        if (open_req(&S->wxReq)) fail(&S->wxReq, m[1] == 1 ? CP_ERR_NO_NET : m[1] == 5 ? CP_ERR_PLACE : CP_ERR_SERVER);
    } else return;
    S->wxV++;
}

// ----- the phone's camera -----
// (what it sees comes as pictures do: CP_PIC_CAMERA)
#define CAM_ALIVE_S 4                    // the phone is told the watch still looks

static void cam_off(void)
{
    cp_pic_drop(CP_PIC_CAMERA);
    S->cam = (cp_cam_t){ 0 };
}
int cp_cam_cmd(int cmd, int arg)
{
    if (!st()) return FIG_ERR_NO_MEM;
    uint8_t m[5] = { 'R', '1', 'C', (uint8_t)cmd, (uint8_t)arg };
    int rc = cp_send(m, sizeof m);
    if (cmd == CP_CAM_CLOSE) { cam_off(); return rc; }
    if (cmd == CP_CAM_OPEN) {
        cam_off();
        S->cam.state = CP_CAM_OPENING;
        S->cam.zoom = 10;
        pic_t *p = pic_at(CP_PIC_CAMERA, 0, true);       // (they come by themselves)
        if (p) p->asked = true;
        S->camAliveAt = fig_now();
        if (rc != FIG_OK) { S->cam.state = CP_CAM_FAILED; S->cam.err = err_of(rc); }
    }
    return rc;
}
void cp_cam(cp_cam_t *o)
{
    if (!S) { memset(o, 0, sizeof *o); return; }
    *o = S->cam;
    o->px = o->state != CP_CAM_OFF ? cp_pic(CP_PIC_CAMERA, 0, &o->w, &o->h, &o->frame) : NULL;
}
static void on_camera(const uint8_t *m, int n)           // m: after "R1C"
{
    cp_cam_t *c = &S->cam;
    if (c->state == CP_CAM_OFF) return;                  // (its screen went)
    if (m[0] == 0x10 && n >= 4) {                        // how it stands: state, a number, flags (bit 0: the front camera)
        cp_cam_state_t was = c->state;
        c->state = m[1] >= CP_CAM_OPENING && m[1] <= CP_CAM_OWN ? (cp_cam_state_t)m[1] : CP_CAM_FAILED;
        c->front = m[3] & 1; c->video = m[3] >> 1 & 1; c->lamp = m[3] >> 2 & 1;
        c->count = c->state == CP_CAM_COUNTING || c->state == CP_CAM_RECORDING ? m[2] | (n > 5 ? m[5] << 8 : 0) : 0;
        if (n > 4 && m[4]) c->zoom = m[4];
        if (c->state == CP_CAM_TAKEN && was != CP_CAM_TAKEN) c->photos++;
        if (c->state == CP_CAM_FAILED) c->err = m[2] == 1 ? CP_ERR_PERMISSION : CP_ERR_REFUSED;
    }
}

// ----- the mouse -----

int cp_mouse_open(bool on)
{
    if (!st()) return FIG_ERR_NO_MEM;
    S->mouse = (cp_mouse_t){ 0 };
    return cp_send((uint8_t[]){ 'R', '1', 'X', on ? 1 : 2 }, 4);
}
int cp_mouse_move(int dx, int dy, int buttons, int wheel)
{
    if (!S || S->txn) return FIG_ERR_BUSY;               // (nothing waits behind it: an old move is worth nothing)
    const uint8_t m[8] = { 'R', '1', 'X', 3, (uint8_t)dx, (uint8_t)dy, (uint8_t)buttons, (uint8_t)wheel };
    return board_phone_rpc(m, sizeof m);
}
void cp_mouse(cp_mouse_t *o) { if (S) *o = S->mouse; else memset(o, 0, sizeof *o); }
static void on_mouse(const uint8_t *m, int n)            // m: after "R1X": 0x10, its state, the computer's name
{
    if (m[0] != 0x10 || n < 2 || m[1] > CP_MOUSE_ON) return;
    S->mouse.state = (cp_mouse_state_t)m[1];
    snprintf(S->mouse.name, sizeof S->mouse.name, "%.*s", n - 2, (const char *)m + 2);
}

// ----- the store -----

int cp_store_ask(void)
{
    if (!st()) return FIG_ERR_NO_MEM;
    if (!S->shelf) S->shelf = heap_caps_calloc(CP_STORE_MAX, sizeof *S->shelf, MALLOC_CAP_SPIRAM);
    S->store = (req_t){ .state = CP_WORKING, .until = fig_now() + VOICE_S };      // (the phone asks the site)
    S->shelfHave = 0;
    if (!S->shelf) { fail(&S->store, CP_ERR_MEMORY); return FIG_ERR_NO_MEM; }
    int rc = cp_send("R1S\x01", 4);
    if (rc != FIG_OK) fail(&S->store, err_of(rc));
    S->shelfV++;
    return rc;
}
cp_state_t cp_store(cp_err_t *err, int *n, uint32_t *version)
{
    if (err) *err = S ? S->store.err : CP_OK;
    if (n) *n = S && S->shelf && S->store.state == CP_DONE ? S->shelfN : 0;
    if (version) *version = S ? S->shelfV : 0;
    return S ? S->store.state : CP_IDLE;
}
bool cp_store_item(int i, cp_store_item_t *out)
{
    if (!S || !S->shelf || i < 0 || i >= S->shelfN) return false;
    *out = S->shelf[i];
    return true;
}
int cp_store_get(const char *id)
{
    if (!st()) return FIG_ERR_NO_MEM;
    size_t n = id ? strlen(id) : 0;
    if (!n || n > 15) return FIG_ERR_ARG;
    if (open_req(&S->get)) return FIG_ERR_BUSY;          // one at a time
    uint8_t m[4 + 16] = { 'R', '1', 'S', 2 };
    memcpy(m + 4, id, n);
    int rc = cp_send(m, 4 + (int)n);
    memcpy(S->getId, id, n + 1);
    S->getPct = 0;
    S->get = (req_t){ .state = CP_WORKING, .until = fig_now() + VOICE_S };
    if (rc != FIG_OK) fail(&S->get, err_of(rc));
    S->shelfV++;
    return rc;
}
cp_state_t cp_store_got(cp_err_t *err, int *pct, char *id)
{
    if (err) *err = S ? S->get.err : CP_OK;
    if (pct) *pct = S ? S->getPct : 0;
    if (id) memcpy(id, S ? S->getId : (char[16]){ 0 }, 16);
    return S ? S->get.state : CP_IDLE;
}
void cp_store_free(void)
{
    if (!S) return;
    heap_caps_free(S->shelf); S->shelf = NULL; S->shelfN = 0;
    heap_caps_free(S->moreText); S->moreText = NULL;
    S->store = S->more = (req_t){ 0 };
    cp_pic_drop(CP_PIC_ICON); cp_pic_drop(CP_PIC_SHOT);
}
#define STORE_TEXT 1200
int cp_store_about(const char *id)
{
    if (!st()) return FIG_ERR_NO_MEM;
    size_t n = id ? strlen(id) : 0;
    if (!n || n > 15) return FIG_ERR_ARG;
    if (!S->moreText) S->moreText = heap_caps_malloc(STORE_TEXT, MALLOC_CAP_SPIRAM);
    cp_pic_drop(CP_PIC_SHOT);
    S->more = (req_t){ .state = CP_WORKING, .until = fig_now() + ANSWER_S };
    S->moreN = S->morePart = S->shots = 0;
    if (!S->moreText) { fail(&S->more, CP_ERR_MEMORY); return FIG_ERR_NO_MEM; }
    S->moreText[0] = 0;
    uint8_t m[4 + 16] = { 'R', '1', 'S', 3 };
    memcpy(m + 4, id, n);
    int rc = cp_send(m, 4 + (int)n);
    if (rc != FIG_OK) fail(&S->more, err_of(rc));
    return rc;
}
cp_state_t cp_store_more(const char **text, int *shots)
{
    if (text) *text = S && S->moreText && S->more.state == CP_DONE ? S->moreText : "";
    if (shots) *shots = S && S->more.state == CP_DONE ? S->shots : 0;
    return S ? S->more.state : CP_IDLE;
}
static cp_err_t phone_err(uint8_t e)                      // 1 no internet, 2 the site, 3 no room here, 4 the battery
{
    static const cp_err_t E[] = { CP_ERR_REFUSED, CP_ERR_NO_NET, CP_ERR_SERVER, CP_ERR_ROOM, CP_ERR_BATTERY };
    return e < 5 ? E[e] : CP_ERR_REFUSED;
}
static void on_store(const uint8_t *m, int n)            // m: after "R1S"
{
    if (m[0] == 0x10 && n >= 6) {                        // an item: which, how many, flags, KB, "id|name|about"
        int i = m[1], total = m[2] > CP_STORE_MAX ? CP_STORE_MAX : m[2];
        if (!S->shelf || !open_req(&S->store)) return;
        if (!total) { S->shelfN = 0; done(&S->store); S->shelfV++; return; }
        if (i >= total) return;
        cp_store_item_t *t = &S->shelf[i];
        char rest[96], was[sizeof t->id];
        memcpy(was, t->id, sizeof was);
        pair(m + 6, n - 6, t->id, sizeof t->id, rest, sizeof rest);
        if (strcmp(was, t->id)) for (int k = S->picN - 1; k >= 0; k--) if (S->pic[k].kind == CP_PIC_ICON && S->pic[k].id == i) pic_free(k);   // (another app's place now)
        pair((const uint8_t *)rest, (int)strlen(rest), t->name, sizeof t->name, t->about, sizeof t->about);
        t->flags = m[3]; t->kb = (uint16_t)(m[4] | m[5] << 8);
        S->shelfN = total;
        S->shelfHave |= 1u << i;
        S->store.until = fig_now() + ANSWER_S;
        if (S->shelfHave == (total == 32 ? 0xFFFFFFFFu : (1u << total) - 1)) { done(&S->store); S->shelfV++; }
    } else if (m[0] == 0x11 && n >= 3) {                 // the app on its way: 1 going (percent), 2 installed, 0 failed (why)
        if (!open_req(&S->get)) return;
        S->get.until = fig_now() + VOICE_S;
        if (m[1] == 1) S->getPct = m[2] > 100 ? 100 : m[2];
        else if (m[1] == 2) {
            S->getPct = 100;
            done(&S->get);
            for (int i = 0; S->shelf && i < S->shelfN; i++)
                if (!strcmp(S->shelf[i].id, S->getId)) S->shelf[i].flags = (uint8_t)((S->shelf[i].flags & ~CP_APP_UPDATE) | CP_APP_INSTALLED);
        } else fail(&S->get, phone_err(m[2]));
        S->shelfV++;
    } else if (m[0] == 0x13 && n >= 3 && S->moreText && open_req(&S->more)) {      // about an app: part, flags (bit 0: the last; 4…7: its pictures), text
        if (m[1] != (uint8_t)S->morePart) return;
        S->morePart++; S->shots = m[2] >> 4;
        append(S->moreText, STORE_TEXT, &S->moreN, m + 3, n - 3);
        if (m[2] & 1) { done(&S->more); S->shelfV++; }
    } else if (m[0] == 0x12 && n >= 2 && open_req(&S->store)) { fail(&S->store, phone_err(m[1])); S->shelfV++; }
}

// ----- a new firmware -----

void cp_update(cp_update_t *o) { if (S) *o = S->up; else memset(o, 0, sizeof *o); }
int cp_update_cmd(int cmd)
{
    if (!st()) return FIG_ERR_NO_MEM;
    uint8_t m[4] = { 'R', '1', 'U', (uint8_t)cmd };
    return cp_send(m, sizeof m);
}
static void on_update(const uint8_t *m, int n)           // m: after "R1U": state, percent (or why it failed), "version|notes"
{
    if (m[0] != 0x10 || n < 3 || m[1] > CP_UP_FAILED) return;
    cp_update_t u = { .state = (cp_up_state_t)m[1], .v = S->up.v + 1 };
    if (u.state == CP_UP_FAILED) u.err = phone_err(m[2]); else u.pct = m[2] > 100 ? 100 : m[2];
    pair(m + 3, n - 3, u.version, sizeof u.version, u.notes, sizeof u.notes);
    S->up = u;
}

// ----- the phone's notifications and chats (R1K) -----

__attribute__((weak)) bool board_notes(void) { return false; }   // the board shows them itself (it wakes its panel first)

bool cp_note_next(cp_note_t *o)
{
    if (!S || !S->noteN) return false;
    const char *b = S->note[0];                          // flags, wall, id, then four strings (ended by on_blob)
    o->silent = b[0] & 1; o->reply = b[0] & 2; o->pic = (uint8_t)b[0] >> 2 & 31; o->sticker = b[0] & 0x80;
    o->wall = get32((const uint8_t *)b + 1); o->id = get32((const uint8_t *)b + 5);
    o->pkg = b + 9; o->app = o->pkg + strlen(o->pkg) + 1; o->title = o->app + strlen(o->app) + 1; o->text = o->title + strlen(o->title) + 1;
    return true;
}
void cp_note_done(void)
{
    if (!S || !S->noteN) return;
    heap_caps_free(S->note[0]);
    memmove(&S->note[0], &S->note[1], (size_t)--S->noteN * sizeof S->note[0]);
}
uint32_t cp_notes_came(void) { return S ? S->noteCame : 0; }
void cp_notes_cleared(const uint32_t *id, int n)
{
    uint8_t m[MSG] = { 'R', '1', 'K', 0x23 };
    if (n > (MSG - 4) / 4) n = (MSG - 4) / 4;
    for (int i = 0; i < n; i++) put32(m + 4 + 4 * i, id[i]);
    if (n > 0) cp_send(m, 4 + 4 * n);
}

static int blob_ask(req_t *r, const void *m, int n)
{
    *r = (req_t){ .state = CP_WORKING, .until = fig_now() + ANSWER_S };
    int rc = cp_send(m, n);
    if (rc != FIG_OK) fail(r, err_of(rc));
    return rc;
}
int cp_chats_ask(int app)
{
    if (!st()) return FIG_ERR_NO_MEM;
    S->chatsV++;
    return blob_ask(&S->chats, (uint8_t[]){ 'R', '1', 'K', 0x21, (uint8_t)app }, 5);
}
int cp_lines_ask(uint32_t id)
{
    if (!st()) return FIG_ERR_NO_MEM;
    if (id != S->chatId) cp_lines_drop();
    S->chatId = id;
    S->linesV++;
    uint8_t m[8] = { 'R', '1', 'K', 0x22 };
    put32(m + 4, id);
    return blob_ask(&S->lines, m, 8);
}
uint32_t cp_chat_open(void) { return S ? S->chatId : 0; }
static cp_state_t list_of(const req_t *r, int have, uint32_t v, cp_err_t *err, int *n, uint32_t *version)
{
    if (err) *err = r->err;
    if (n) *n = have;
    if (version) *version = v;
    return r->state;
}
cp_state_t cp_chats(cp_err_t *err, int *n, uint32_t *v)
{
    if (!S) { if (err) *err = CP_OK; if (n) *n = 0; if (v) *v = 0; return CP_IDLE; }
    return list_of(&S->chats, S->chatsN, S->chatsV, err, n, v);
}
cp_state_t cp_lines(cp_err_t *err, int *n, uint32_t *v)
{
    if (!S) { if (err) *err = CP_OK; if (n) *n = 0; if (v) *v = 0; return CP_IDLE; }
    return list_of(&S->lines, S->linesN, S->linesV, err, n, v);
}
bool cp_chat(int i, cp_chat_t *o) { if (!S || i < 0 || i >= S->chatsN) return false; *o = S->chat[i]; return true; }
bool cp_line(int i, cp_line_t *o) { if (!S || i < 0 || i >= S->linesN) return false; *o = S->line[i]; return true; }
void cp_lines_drop(void)
{
    if (!S) return;
    heap_caps_free(S->linesText); S->linesText = NULL;
    S->linesBytes = 0; S->linesN = 0; S->chatId = 0; S->lines = (req_t){ 0 }; S->linesV++;
}
void cp_chats_drop(void)
{
    if (!S) return;
    cp_lines_drop();
    heap_caps_free(S->chatsText); S->chatsText = NULL;
    S->chatsBytes = 0; S->chatsN = 0; S->chats = (req_t){ 0 }; S->chatsV++;
}

// the string at *p, and *p past it; b[end] is 0 (on_blob), so one is always ended
static const char *word(const char **p, const char *end)
{
    if (*p >= end) return end;
    const char *s = *p;
    *p += strlen(s) + 1;
    return s;
}

// (b: taken over; b[n] == 0)
static void chats_take(char *b, int n)
{
    const char *p = b, *end = b + n;
    heap_caps_free(S->chatsText); S->chatsText = b; S->chatsBytes = n; S->chatsN = 0;
    while (end - p >= 11 && S->chatsN < CP_CHATS_MAX) {      // id, wall, unread, flags (1: a group; the next five bits: its face's number), name, last
        cp_chat_t *c = &S->chat[S->chatsN++];
        c->id = get32((const uint8_t *)p); c->wall = get32((const uint8_t *)p + 4);
        c->unread = (uint8_t)p[8]; c->group = p[9] & 1; c->face = (uint8_t)p[9] >> 1 & 31;
        p += 10;
        c->name = word(&p, end); c->last = word(&p, end);
    }
    S->chatsV++;
}
static void lines_take(char *b, int n)
{
    const char *p = b + 4, *end = b + n;
    heap_caps_free(S->linesText); S->linesText = b; S->linesBytes = n; S->linesN = 0;
    while (end - p >= 6 && S->linesN < CP_LINES_MAX) {       // wall, flags (1: mine; five bits: a picture's number; 64: a sticker), who, text
        cp_line_t *l = &S->line[S->linesN++];
        l->wall = get32((const uint8_t *)p); l->mine = p[4] & 1; l->pic = (uint8_t)p[4] >> 1 & 31; l->sticker = p[4] & 64;
        p += 5;
        l->who = word(&p, end); l->text = word(&p, end);
    }
    S->linesV++;
}
const void *cp_chats_blob(int *n) { *n = S ? S->chatsBytes : 0; return *n ? S->chatsText : NULL; }
const void *cp_lines_blob(int *n) { *n = S ? S->linesBytes : 0; return *n ? S->linesText : NULL; }
static char *copy(const void *b, int n)
{
    char *c = n > 0 && n <= BLOB_MAX ? heap_caps_malloc((size_t)n + 1, MALLOC_CAP_SPIRAM) : NULL;
    if (c) { memcpy(c, b, (size_t)n); c[n] = 0; }
    return c;
}
void cp_chats_put(const void *b, int n) { char *c = st() ? copy(b, n) : NULL; if (c) chats_take(c, n); }
void cp_lines_put(const void *b, int n)
{
    char *c = S && n >= 4 && get32(b) == S->chatId ? copy(b, n) : NULL;
    if (c) lines_take(c, n);
}

// A whole blob of n bytes, b[n] == 0; taken over (freed here when it isn't kept)
static void on_blob(int kind, char *b, int n)
{
    if (kind == 1 && n >= 13) {
        uint32_t id = get32((uint8_t *)b + 5), sum = 2166136261u;
        for (int i = 0; i < n; i++) sum = (sum ^ (uint8_t)b[i]) * 16777619u;
        uint8_t ack[8] = { 'R', '1', 'K', 0x20 };
        put32(ack + 4, id);
        cp_send(ack, 8);
        if (id == S->noteLast && sum == S->noteLastSum) { heap_caps_free(b); return; }   // sent again: the ack was lost
        int words = 0;
        for (int i = 9; i <= n; i++) words += !b[i];
        if (words < 4) { heap_caps_free(b); return; }
        S->noteLast = id; S->noteLastSum = sum; S->noteCame++;
        if (S->noteN == NOTES_WAIT) cp_note_done();      // (the panel didn't come on for six of them)
        S->note[S->noteN++] = b;
        return;
    }
    if (kind == 2 && open_req(&S->chats)) {
        chats_take(b, n);
        done(&S->chats);
        return;
    }
    if (kind == 3 && n >= 4 && open_req(&S->lines) && get32((uint8_t *)b) == S->chatId) {
        lines_take(b, n);
        done(&S->lines);
        return;
    }
    heap_caps_free(b);
}

static void on_notes(const uint8_t *m, int n)            // m: after "R1K"
{
    if (m[0] == 0x11 && n >= 5) {                        // cleared on the phone
        uint32_t id = get32(m + 1);
        for (int i = 0; i < S->noteN; i++) if (get32((uint8_t *)S->note[i] + 5) == id) S->note[i][0] |= 1;
        fig_note_phone_gone(id);
        return;
    }
    if (m[0] == 0x12 && n >= 2) {                        // it can't: 1 notification access is off
        cp_err_t e = m[1] == 1 ? CP_ERR_PERMISSION : CP_ERR_REFUSED;
        if (open_req(&S->chats)) { fail(&S->chats, e); S->chatsV++; }
        if (open_req(&S->lines)) { fail(&S->lines, e); S->linesV++; }
        return;
    }
    if (m[0] != 0x10 || n < 8) return;                   // kind, number, the whole's length, where, bytes
    int len = m[3] | m[4] << 8, at = m[5] | m[6] << 8, k = n - 7;
    if (!len || len > BLOB_MAX || at % BLOB_PART || at + k > len || (k != BLOB_PART && at + k != len)) return;
    if (!S->blob || m[1] != S->blobKind || m[2] != S->blobSeq || len != S->blobLen) {
        heap_caps_free(S->blob);
        S->blob = heap_caps_malloc((size_t)len + 1, MALLOC_CAP_SPIRAM);
        if (!S->blob) return;
        S->blobKind = m[1]; S->blobSeq = m[2]; S->blobLen = S->blobLeft = len;
        memset(S->blobGot, 0, sizeof S->blobGot);
    }
    int part = at / BLOB_PART;
    if (S->blobGot[part >> 3] >> (part & 7) & 1) return;
    S->blobGot[part >> 3] |= (uint8_t)(1 << (part & 7));
    memcpy(S->blob + at, m + 7, (size_t)k);
    if (S->blobLeft -= k) return;
    char *b = (char *)S->blob;
    b[len] = 0;
    S->blob = NULL;
    on_blob(m[1], b, len);
}

// ----- what the health apps do by themselves, and their goals: the phone reads and changes them (R1H 0x20, 0x21) -----

extern const fig_app_t *fig__app_any(const char *id);
static void on_health(const uint8_t *m, int n)           // m: after "R1H": 0x20 all of them; 0x21 which, its value (16 bits)
{
    const fig_app_t *a = fig__app_any("activity");
    if (m[0] == 0x21 && n >= 4 && a) fig_health_set(a, (fig_health_setting_t)m[1], (int16_t)(m[2] | m[3] << 8));
    uint8_t o[5 + 2 * FIG_HEALTH_SETTINGS] = { 'R', '1', 'H', 0x13, FIG_HEALTH_SETTINGS };
    const bool may = a && fig_has(FIG_HW_HEALTH) && fig_permission(a, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED;
    for (int i = 0; i < FIG_HEALTH_SETTINGS; i++) {
        const int v = may ? fig_health_setting((fig_health_setting_t)i) : -1;
        o[5 + 2 * i] = (uint8_t)v; o[6 + 2 * i] = (uint8_t)(v >> 8);
    }
    cp_send(o, (int)sizeof o);
}

// ----- the phone's messages -----

bool cp_msg(const void *msg, int n)
{
    const uint8_t *m = msg;
    if (n < 4 || m[0] != 'R' || m[1] != '1' || !st()) return false;
    switch (m[2]) {
    case 'M': if (n >= 5) on_media(m + 3, n - 3); return true;
    case 'D': on_calls(m + 3, n - 3); return true;
    case 'G': if (n >= 5) on_gemini(m + 3, n - 3); return true;   // (4 bytes: Gemini opened on the phone, or not)
    case 'P': on_weather(m + 3, n - 3); return true;
    case 'C': if (m[3] >= ' ') return false;             // "R1C" and an app's id: that app's (sys/wasm_apps.c)
              on_camera(m + 3, n - 3); return true;
    case 'S': on_store(m + 3, n - 3); return true;
    case 'U': on_update(m + 3, n - 3); return true;
    case 'L': fig__letters_msg(m + 3, n - 3); return true;
    case 'H': on_health(m + 3, n - 3); return true;
    case 'X': on_mouse(m + 3, n - 3); return true;
    case 'J': on_picture(m + 3, n - 3); return true;
    case 'B': fig__face_msg(m + 3, n - 3); return true;   // the watch faces (sys/face.c)
    case 'E': on_calendar(m + 3, n - 3); return true;
    case 'K': on_notes(m + 3, n - 3); return true;
    case 'R':                                             // a reply's: 1 sent, 0 no such notification, 2 it takes no reply
        if (n < 8 || !open_req(&S->reply) || get32(m + 4) != S->key) return true;
        if (m[3] == 1) done(&S->reply); else fail(&S->reply, CP_ERR_REFUSED);
        return true;
    case 'V': {                                           // a clip's: 1 its words are sent, 0 not, 2 it has all of it,
        if (n < 8 || get32(m + 4) != S->key) return true; // 3 no words in it, 4 no key, 5 a part is missing, 6 no internet
        req_t *r = clip_req();
        if (!open_req(r)) return true;
        if (m[3] == 5 && S->clip && !S->again) { S->again = 1; S->clipAt = 0; S->seq = 0; r->state = CP_SENDING; return true; }
        clip_free();
        if (m[3] == 2) r->until = fig_now() + (asks(S->key) ? ASK_S : VOICE_S);
        else if (m[3] == 1) { if (r == &S->reply) done(r); }
        else fail(r, m[3] == 3 ? CP_ERR_NO_SPEECH : m[3] == 4 ? CP_ERR_NO_KEY : m[3] == 6 ? CP_ERR_NO_NET : CP_ERR_REFUSED);
        return true;
    }
    case 'F':                                             // an SOS's (5 bytes; 4: find my phone): 1 it calls, 2 only the alarm,
        // 3 the alarm and its dial screen (an emergency number: Android leaves the last press to the user), 0 failed
        if (n != 5 || m[3] != 0x10) return false;
        if (!open_req(&S->sos)) return true;
        if (m[4] >= CP_SOS_CALLS && m[4] <= CP_SOS_DIALLED) { S->sosHow = (cp_sos_how_t)m[4]; done(&S->sos); }
        else fail(&S->sos, CP_ERR_REFUSED);
        return true;
    default: return false;
    }
}

// ----- each pass -----

static void timeout(req_t *r, double t)
{
    if (!open_req(r)) return;
    if (r->state == CP_WORKING && t > r->until) fail(r, CP_ERR_NO_ANSWER);
    else if (!cp_on()) fail(r, CP_ERR_OFFLINE);
}

void cp_step(void)
{
    fig__letters_step();
    if (!S && !link_now()) return;                        // no companion yet: nothing kept, nothing to do
    if (!st()) return;
    double t = fig_now();
    bool on = link_now();
    if (on) S->linkAt = t;
    uint8_t in[MSG];
    for (int n; (n = board_companion_recv(in, sizeof in)) > 0; ) cp_msg(in, n);
    bool here = cp_on();
    if (here != S->linked) {
        S->linked = here;
        S->m.version++;
        ESP_LOGI("companion", "%s", here ? "connected" : "gone");
        if (here) { S->heardOf = false; S->askedAt = 0; }
        else {                                           // what it said is no longer known
            S->txn = 0; S->noAccess = 0;
            memset(&S->m.now, 0, sizeof S->m.now);
            S->m.pos_s = S->m.dur_s = 0; S->m.volume = -1;
            S->queueAskedAt = 0; queue_state(CP_QUEUE_ASKING, 0);
            S->m.player[0] = 0;
            cp_pic_drop(CP_PIC_COVER); cp_pic_drop(CP_PIC_QUEUE);
            if (S->cam.state != CP_CAM_OFF) { cam_off(); S->cam.state = CP_CAM_FAILED; S->cam.err = CP_ERR_OFFLINE; }
            S->up.state = CP_UP_UNKNOWN; S->up.v++;
        }
    }
    timeout(&S->reply, t); timeout(&S->ask, t); timeout(&S->dial, t); timeout(&S->wxReq, t);
    timeout(&S->find, t); timeout(&S->more, t);
    cp_state_t cal = S->cal.state;
    timeout(&S->cal, t);
    if (cal != S->cal.state) S->evV++;
    cp_state_t shelf = S->store.state, get = S->get.state;
    timeout(&S->store, t); timeout(&S->get, t);
    if (shelf != S->store.state || get != S->get.state) S->shelfV++;
    cp_state_t chats = S->chats.state, lines = S->lines.state;
    timeout(&S->chats, t); timeout(&S->lines, t);
    if (chats != S->chats.state) S->chatsV++;
    if (lines != S->lines.state) S->linesV++;
    if (!board_notes()) for (cp_note_t nt; cp_note_next(&nt); cp_note_done()) fig_note_phone(&nt, true);
    if (S->cam.state != CP_CAM_OFF && S->cam.state != CP_CAM_FAILED && on && t - S->camAliveAt > CAM_ALIVE_S) {
        S->camAliveAt = t;                               // (the phone closes its camera when this stops coming)
        cp_send("R1C\x05\0", 5);
    }
    if (S->clip && !open_req(clip_req())) clip_free();
    if (open_req(&S->sos)) {                              // the phone may only be out of reach for a moment: kept trying
        if (t > S->sos.until) fail(&S->sos, here ? CP_ERR_NO_ANSWER : CP_ERR_OFFLINE);
        else if (t >= S->sosNext && on) sos_send(t);
    }
    if (here && S->queueAskedAt && t - S->queueAskedAt > MEDIA_AGAIN_S) {   // a queue that didn't come, or not all of it
        S->queueAskedAt = 0;
        if (S->queueTries++ < 2) { cp_send("R1M\x08\0", 5); S->queueAskedAt = t; }
        else queue_state(CP_QUEUE_UNSHARED, 0);
    }
    if (on) fig__face_pump(cp_send);
    if (on && pump_tx()) pump_clip(t);
}
