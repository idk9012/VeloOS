// What was said to the assistant, read as a command for the watch: brightness, sound, music, apps. Only what is said as a
// command is one ("turn the volume up"), never a question that names one ("why is the volume so low"): everything else
// goes to Gemini. Pure: no OS calls (sys/voice_ui.c does what it says).
#pragma once
#include <stdbool.h>

typedef enum {
    VCMD_NONE,
    VCMD_BRIGHT_SET, VCMD_BRIGHT_STEP, VCMD_BRIGHT_AUTO,   // value: percent 0…100, or a level with `level`; ±1
    VCMD_VOL_SET, VCMD_VOL_STEP, VCMD_MUTE, VCMD_UNMUTE,   // the watch's own sound
    VCMD_MUSIC_VOL,                                        // the phone's music, ±1
    VCMD_PLAY, VCMD_PAUSE, VCMD_NEXT, VCMD_PREVIOUS,
    VCMD_OPEN, VCMD_CLOSE,                                 // name: the app as said; CLOSE with "": the one in front
    VCMD_CLOSE_ALL, VCMD_HOME,
} vcmd_kind_t;
typedef struct {
    vcmd_kind_t kind;
    int value;
    bool level;                          // value is a step of the scale, not a percent
    char name[32];                       // lower case, its spaces and punctuation gone
} vcmd_t;

/// False (kind VCMD_NONE): not a command.
bool vcmd_read(const char *said, vcmd_t *out);
/// An app's name as vcmd_t.name has one, to compare the two.
void vcmd_key(const char *name, char *out, int cap);
