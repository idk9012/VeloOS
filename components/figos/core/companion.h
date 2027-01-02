// The paired phone's IDK Companion, over the board's link (board_phone_rpc and board_companion_link; its messages are
// docs/r1-extensions.md's "R1…"). One file serves every board and the simulator: what is sent waits its turn (the
// link takes a few messages at a time), what the phone says is kept with when it said it, and each request ends in an
// answer or in "no answer": nothing here reports a send as done because it was queued. All of it on the frame loop.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board.h"

typedef struct { char title[48], artist[40]; } cp_item_t;        // an item of the queue
typedef struct { char name[36], number[24]; } cp_contact_t;

/// The companion answers now (its link has a host listening).
bool cp_on(void);
/// Every pass of the frame loop, and of a board's own poll while the frame loop waits: what waits is sent, what got no
/// answer ends.
void cp_step(void);
/// One of the phone's messages ("R1…"). False: not the companion service's (an app's RPC: fig__wasm_phone).
bool cp_msg(const void *msg, int n);
/// Something waits to be sent: the board polls its link often.
bool cp_sending(void);
/// The user waits for the phone (a clip on its way, an answer, an SOS): the screen stays on.
bool cp_waiting(void);
/// A message to the phone, sent now or as soon as the link takes it. FIG_OK, FIG_ERR_OFFLINE, FIG_ERR_BUSY (too many
/// already wait).
int cp_send(const void *msg, int n);

/// Where a request stands.
typedef enum { CP_IDLE, CP_SENDING, CP_WORKING /* the phone has it */, CP_DONE, CP_FAILED } cp_state_t;
/// Why it failed.
typedef enum { CP_OK, CP_ERR_OFFLINE, CP_ERR_NO_ANSWER, CP_ERR_REFUSED /* the phone couldn't */, CP_ERR_NO_SPEECH,
               CP_ERR_NO_KEY /* no Gemini key in the companion */, CP_ERR_NO_NET, CP_ERR_PERMISSION, CP_ERR_MEMORY,
               CP_ERR_MIC /* the watch's own mic gave nothing */, CP_ERR_ROOM /* the watch's storage is full */,
               CP_ERR_BATTERY, CP_ERR_SERVER /* the site didn't answer */, CP_ERR_PLACE } cp_err_t;
/// The error in the user's words: a title and what to do about it.
const char *cp_err_title(cp_err_t e);
const char *cp_err_text(cp_err_t e);

// ----- a reply to a notification: text (R1R) or a voice clip (R1V). One at a time. -----
/// The notification note_key is: its title and words (their beginnings go with the reply, the phone finds it by them).
void cp_reply_about(uint32_t note_key, const char *title, const char *text);
int cp_reply_text(uint32_t note_key, const char *utf8);
/// The recording (audio_rec_take, fig_mic_take), sent in the background and freed here, whatever becomes of it.
/// note_key CP_ASK: a question for Gemini.
struct voice_clip;
int cp_reply_voice(uint32_t note_key, struct voice_clip *clip);
/// progress: how much of a clip has gone, 0…1.
cp_state_t cp_reply_state(cp_err_t *err, float *progress);
/// Dropped (the screen went): nothing more is sent.
void cp_reply_cancel(void);

// ----- the phone's own notifications (R1K): what the companion sends, with no other app of the phone's needed. The strings
// live until cp_note_done -----
typedef struct {
    uint32_t id, wall;                   // the phone's id of the notification: a reply's key; when it came (UTC)
    bool silent, reply;                  // kept in the list only; it takes a reply
    uint8_t pic;                         // the picture with it: cp_pic(CP_PIC_NOTE, …), 0: none
    bool sticker;                        // that is a sticker: shown with nothing round it
    const char *pkg, *app, *title, *text;
} cp_note_t;
/// The oldest one that waits to be shown, false: none. The same one until cp_note_done.
bool cp_note_next(cp_note_t *o);
void cp_note_done(void);
/// These were put away on the watch: the phone may clear them too.
void cp_notes_cleared(const uint32_t *id, int n);
/// Counts the notifications that came (a chat on screen asks for its messages again).
uint32_t cp_notes_came(void);

// ----- chats (R1K): the ones whose messages came to the phone as notifications. Each id is a reply's key -----
#define CP_CHATS_MAX 20
#define CP_LINES_MAX 40
typedef struct { uint32_t id, wall; uint8_t unread, face; bool group; const char *name, *last; } cp_chat_t;     // face: cp_pic(CP_PIC_FACE, …), 0: none
typedef struct { uint32_t wall; bool mine, sticker; uint8_t pic; const char *who, *text; } cp_line_t;          // pic: cp_pic(CP_PIC_NOTE, …), 0: none; its text may be empty
/// The chats of an app: 1 WhatsApp. Strings live until the next answer or cp_chats_drop.
int cp_chats_ask(int app);
cp_state_t cp_chats(cp_err_t *err, int *n, uint32_t *version);
bool cp_chat(int i, cp_chat_t *o);
/// One chat's messages, the oldest first. While it's the one asked for, its new messages come without a card.
int cp_lines_ask(uint32_t id);
cp_state_t cp_lines(cp_err_t *err, int *n, uint32_t *version);
bool cp_line(int i, cp_line_t *o);
uint32_t cp_chat_open(void);
/// What came, as it came (valid as its strings are), to keep for when the phone is away; and given back: shown until an
/// answer comes, or when none does (cp_lines_put: the chat asked for last). NULL: nothing is here.
const void *cp_chats_blob(int *n);
const void *cp_lines_blob(int *n);
void cp_chats_put(const void *b, int n);
void cp_lines_put(const void *b, int n);
void cp_lines_drop(void);
void cp_chats_drop(void);

// ----- Gemini: a spoken question (cp_reply_voice(CP_ASK, …)) answered here, or opened on the phone -----
#define CP_ASK 0xFFFFFFFFu
/// The same with this key: the words are written down and come back as the answer (Notes); Gemini isn't asked anything.
#define CP_DICTATE 0xFFFFFFFEu
#define CP_ANSWER_MAX 2048
typedef struct {
    cp_state_t state;                    // CP_WORKING: sent, being answered; CP_DONE: the whole answer is here
    cp_err_t err;
    float progress;                      // of the clip, while CP_SENDING
    uint32_t version;                    // changes with the words
    const char *heard, *answer;          // UTF-8, "" until they come
    bool heard_all;                      // heard is whole (a spoken one: the phone said so)
} cp_ask_t;
/// A question in words (≤ 124 bytes): answered as a spoken one is.
int cp_ask_text(const char *utf8);
void cp_ask(cp_ask_t *out);
void cp_ask_cancel(void);
/// Gemini on the phone itself.
int cp_open_assistant(void);

// ----- the player (R1M) -----
#define CP_QUEUE_MAX 20
#define CP_FOUND_MAX 10
typedef enum {
    CP_MEDIA_OFFLINE,                    // the companion isn't connected
    CP_MEDIA_ASKING,                     // connected, its word on the way
    CP_MEDIA_NONE,                       // nothing plays
    CP_MEDIA_NO_ACCESS,                  // the companion may not see the players (notification access is off)
    CP_MEDIA_ON,
} cp_media_state_t;
typedef enum { CP_QUEUE_ASKING, CP_QUEUE_ON, CP_QUEUE_EMPTY, CP_QUEUE_UNSHARED /* the player doesn't share one */ } cp_queue_state_t;
typedef struct {
    cp_media_state_t state;
    fig_media_t now;
    int pos_s, dur_s;                    // where it is now, how long it is (0: not given)
    int volume;                          // 0…100 (−1: not given)
    cp_queue_state_t queue;
    int queue_n;
    char player[24];                     // whose queue it is: Spotify, YouTube Music ("": not said)
    uint32_t version;                    // changes with anything above but pos_s
} cp_media_t;
void cp_media(cp_media_t *out);
bool cp_media_item(int i, cp_item_t *out);
/// cmd: fig_media_cmd_t, or play item arg of the queue, or send all of it again. FIG_OK: on its way.
enum { CP_MEDIA_PLAY_ITEM = 7, CP_MEDIA_REFRESH = 8 };
int cp_media_cmd(int cmd, int arg);
/// Songs by words. cp_media_found: CP_DONE with *n of them (0: none); cp_media_play_found plays one there.
int cp_media_search(const char *utf8);
cp_state_t cp_media_found(cp_err_t *err, int *n);
bool cp_media_found_item(int i, cp_item_t *out);
int cp_media_play_found(int i);

// ----- pictures (R1J): a cover, an icon, what the camera sees; a JPEG on the way, RGB565 here -----
typedef enum { CP_PIC_CAMERA = 1, CP_PIC_COVER, CP_PIC_QUEUE, CP_PIC_FOUND, CP_PIC_WALL, CP_PIC_ICON, CP_PIC_SHOT, CP_PIC_NOTE, CP_PIC_FACE } cp_pic_kind_t;
/// The picture, once it is here; the first time it is asked for, the phone is asked. NULL: not yet, or it has none.
/// version changes with its pixels. The pixels last until cp_pic_drop, or a newer one comes.
const uint16_t *cp_pic(cp_pic_kind_t kind, int id, int *w, int *h, uint32_t *version);
/// All of a kind given back (its screen went), or what they show changed: asked for anew.
void cp_pic_drop(cp_pic_kind_t kind);
/// cp_pic_here: it came, or won't. cp_pic_want: asked for before it is drawn, when nothing else of its kind is on its way (true: it was).
bool cp_pic_here(cp_pic_kind_t kind, int id);
bool cp_pic_want(cp_pic_kind_t kind, int id);
/// A picture as it came, to be kept by who shows it (NULL: not here), and one given back from there: then the phone isn't asked.
const uint8_t *cp_pic_jpeg(cp_pic_kind_t kind, int id, int *n);
bool cp_pic_put(cp_pic_kind_t kind, int id, const void *jpeg, int n);
/// The same but for the last few asked for: a long list's pictures.
void cp_pic_trim(cp_pic_kind_t kind, int keep);
/// Some of a picture is here, not all: nothing to draw yet, and more is on its way.
bool cp_pic_arriving(void);

// ----- calls (R1D) -----
#define CP_FAVS_MAX 12
/// Rings the number from the phone. cp_dial_state: CP_DONE: it dials; CP_ERR_PERMISSION: it may not, and shows it instead.
int cp_dial(const char *number);
cp_state_t cp_dial_state(cp_err_t *err);
int cp_favs(cp_contact_t *out, int max_n);
uint32_t cp_favs_version(void);
int cp_favs_ask(void);

// ----- the calendar (R1E): the phone's events, from midnight today on -----
#define CP_EVENTS_MAX 40
typedef struct { uint32_t start, end; /* UTC s */ bool all_day; uint8_t hue; /* its calendar's, of 8 */ char title[60], place[40]; } cp_event_t;
/// The events of days from now on. CP_ERR_PERMISSION: the companion may not read the calendar.
int cp_events_ask(int days);
cp_state_t cp_events(cp_err_t *err, int *n, uint32_t *version);
bool cp_event(int i, cp_event_t *out);

// ----- SOS (R1F): sent until the phone answers -----
enum { CP_SOS_FALL = 0x10, CP_SOS_ASKED = 0x11 };
int cp_sos(uint8_t kind);
/// CP_DONE: *how the phone helps. It calls; only its alarm rings (no number, or calls off); or the alarm rings and its
/// dial screen has the number (a public emergency number: Android has the user press Call).
typedef enum { CP_SOS_CALLS = 1, CP_SOS_ALARM = 2, CP_SOS_DIALLED = 3 } cp_sos_how_t;
cp_state_t cp_sos_state(cp_err_t *err, cp_sos_how_t *how);
void cp_sos_end(void);

// ----- the weather (R1P): fig_weather_get gives it too, a condition's code as 100 + its WMO code -----
typedef struct {
    fig_weather_t w;                     // w.received 0: none came yet
    int feels_c, humidity, wind_kmh;     // now (−999, −1, −1: not given)
    bool day;                            // the sun is up there
} cp_weather_t;
bool cp_weather(cp_weather_t *out);
uint32_t cp_weather_version(void);
/// Asked for again (at most once in ten seconds).
int cp_weather_ask(void);
/// The last asking: CP_WORKING, CP_DONE, or why it failed (CP_ERR_PLACE: the phone doesn't know where it is).
cp_state_t cp_weather_state(cp_err_t *err);

/// The phone as a computer's Bluetooth mouse (R1X): what it says of it, and what the finger does.
typedef enum { CP_MOUSE_ASKS, CP_MOUSE_CANT, CP_MOUSE_OFF, CP_MOUSE_WAITS, CP_MOUSE_GOING, CP_MOUSE_ON } cp_mouse_state_t;
typedef struct { cp_mouse_state_t state; char name[40]; } cp_mouse_t;      // name: the computer's
int cp_mouse_open(bool on);
int cp_mouse_move(int dx, int dy, int buttons, int wheel);     // −127…127; FIG_ERR_BUSY: again with the next
void cp_mouse(cp_mouse_t *o);

// ----- the phone's camera, seen and pressed from here (R1C) -----
typedef enum {
    CP_CAM_OFF, CP_CAM_OPENING, CP_CAM_READY,
    CP_CAM_COUNTING,                     // a timer runs: cp_cam_t.count
    CP_CAM_TAKEN,                        // a photo was saved on the phone (then READY again)
    CP_CAM_TOUCH,                        // Android wants a tap on the phone first
    CP_CAM_FAILED,
    CP_CAM_RECORDING,                    // a video: cp_cam_t.count seconds of it so far
    CP_CAM_OWN,                          // the phone's own camera app is open there: nothing to see from here
} cp_cam_state_t;
typedef struct {
    cp_cam_state_t state;
    cp_err_t err;
    int count, photos;                   // seconds left; photos taken since it opened
    bool front, video, lamp;             // the front camera; it takes videos; the light is on
    int zoom;                            // × 10
    int w, h;                            // the picture (0: none yet), RGB565, whole frames only
    const uint16_t *px;
    uint32_t frame;                      // changes with the picture
} cp_cam_t;
enum { CP_CAM_OPEN = 1, CP_CAM_SHOOT = 2 /* arg: seconds to wait */, CP_CAM_FLIP = 3, CP_CAM_CLOSE = 4,
       CP_CAM_VIDEO = 6 /* arg 1: videos, 0: photos */, CP_CAM_RECORD = 7 /* arg 1: start, 0: stop */, CP_CAM_OPEN_OWN = 8,
       CP_CAM_ZOOM = 9 /* arg: × 10 */, CP_CAM_LAMP = 10 /* arg 1: on */ };
int cp_cam_cmd(int cmd, int arg);
void cp_cam(cp_cam_t *out);

// ----- the store (R1S): its list, and an app installed from it (the phone fetches it and sends it over) -----
#define CP_STORE_MAX 32
enum { CP_APP_INSTALLED = 1, CP_APP_UPDATE = 2, CP_APP_FACE = 4, CP_APP_GAME = 8 };
#define CP_APP_CAT(flags) (((flags) >> 4) & 7)      // an app's category: 0 none, 1 productivity, 2 health, 3 faith, 4 tools
typedef struct { char id[16], name[28], about[60]; uint16_t kb; uint8_t flags; } cp_store_item_t;
int cp_store_ask(void);
/// The list: CP_DONE when all of it is here.
cp_state_t cp_store(cp_err_t *err, int *n, uint32_t *version);
bool cp_store_item(int i, cp_store_item_t *out);
int cp_store_get(const char *id);
/// The app on its way: pct 0…100; id (16 bytes) which.
cp_state_t cp_store_got(cp_err_t *err, int *pct, char *id);
/// The list given back (its screen went).
void cp_store_free(void);
/// More about an app: its long description and how many screenshots it has (cp_pic CP_PIC_SHOT, 0…). CP_DONE: all of it.
int cp_store_about(const char *id);
cp_state_t cp_store_more(const char **text, int *shots);

// ----- a new firmware (R1U): the phone finds it, fetches it and hands it to the watch's own updater -----
typedef enum { CP_UP_UNKNOWN, CP_UP_NONE, CP_UP_AVAILABLE, CP_UP_FETCHING, CP_UP_READY, CP_UP_INSTALLING, CP_UP_FAILED } cp_up_state_t;
typedef struct { cp_up_state_t state; cp_err_t err; int pct; char version[20], notes[90]; uint32_t v; } cp_update_t;
void cp_update(cp_update_t *out);
enum { CP_UP_CHECK = 1, CP_UP_INSTALL = 2 };
int cp_update_cmd(int cmd);
