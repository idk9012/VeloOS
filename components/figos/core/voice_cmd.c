#include "voice_cmd.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// the words in lower case, one space apart, none at the ends; "%" as the word "percent"
static void plain(const char *s, char *o, int cap)
{
    int n = 0;
    for (; *s && n < cap - 10; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c >= 0x80) o[n++] = (char)tolower(c);
        else if (c == '%') n += snprintf(o + n, (size_t)(cap - n), " percent");
        else if (c != '\'' && n && o[n - 1] != ' ') o[n++] = ' ';
    }
    while (n && o[n - 1] == ' ') n--;
    o[n] = 0;
}
// `w` taken off the start, when whole words of it are there
static bool lead(char **s, const char *w)
{
    size_t n = strlen(w);
    if (strncmp(*s, w, n) || ((*s)[n] && (*s)[n] != ' ')) return false;
    *s += n + ((*s)[n] == ' ');
    return true;
}
static bool tail(char *s, const char *w)
{
    size_t n = strlen(s), k = strlen(w);
    if (n < k || strcmp(s + n - k, w) || (n > k && s[n - k - 1] != ' ')) return false;
    s[n > k ? n - k - 1 : 0] = 0;
    return true;
}
static bool has(const char *s, const char *w)
{
    size_t n = strlen(w);
    for (const char *p = s; (p = strstr(p, w)); p++)
        if ((p == s || p[-1] == ' ') && (!p[n] || p[n] == ' ')) return true;
    return false;
}
static bool is(const char *s, const char *list)     // list: "|a|b|"
{
    char k[64];
    int n = snprintf(k, sizeof k, "|%s|", s);
    return s[0] && n < (int)sizeof k && strstr(list, k);
}
// the number said, −1: none; *pct: it was a percentage
static int number(const char *s, bool *pct)
{
    static const char *const N[] = { "zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten" };
    *pct = has(s, "percent");
    for (const char *p = s; *p; p++)
        if (isdigit((unsigned char)*p)) { int v = atoi(p); return v > 100 ? 100 : v; }
    for (int i = 0; i <= 10; i++) if (has(s, N[i])) return i;
    if (has(s, "hundred")) return 100;
    return -1;
}

void vcmd_key(const char *name, char *out, int cap)
{
    int n = 0;
    for (; *name && n < cap - 1; name++)
        if (isalnum((unsigned char)*name) || (unsigned char)*name >= 0x80) out[n++] = (char)tolower((unsigned char)*name);
    out[n] = 0;
}

static bool set(vcmd_t *c, vcmd_kind_t k, int value, bool level)
{
    c->kind = k; c->value = value; c->level = level;
    return true;
}
// "max", "half", "to 5", "up" … said of a brightness or a volume
static bool amount(const char *s, vcmd_t *c, vcmd_kind_t to, vcmd_kind_t step)
{
    bool pct;
    const int v = number(s, &pct);
    if (v >= 0) return set(c, to, v, !pct && v <= 10);
    if (has(s, "max") || has(s, "maximum") || has(s, "full") || has(s, "all the way up") || has(s, "highest")) return set(c, to, 100, false);
    if (has(s, "min") || has(s, "minimum") || has(s, "lowest") || has(s, "all the way down")) return set(c, to, 0, false);
    if (has(s, "half")) return set(c, to, 50, false);
    if (has(s, "up") || has(s, "increase") || has(s, "raise") || has(s, "higher") || has(s, "brighter") || has(s, "brighten") || has(s, "louder")) return set(c, step, 1, false);
    if (has(s, "down") || has(s, "decrease") || has(s, "lower") || has(s, "reduce") || has(s, "dim") || has(s, "dimmer") || has(s, "quieter")) return set(c, step, -1, false);
    return false;
}
static int words(const char *s) { int n = *s != 0; for (; *s; s++) n += *s == ' '; return n; }

bool vcmd_read(const char *said, vcmd_t *c)
{
    memset(c, 0, sizeof *c);
    if (!said) return false;
    char b[160];
    if (strlen(said) >= sizeof b - 12) return false;          // a long one is a question
    plain(said, b, sizeof b);
    char *s = b;
    static const char *const BEFORE[] = { "hey", "ok", "okay", "gemini", "please", "can you", "could you", "would you", "will you",
                                          "i want you to", "i want to", "just" };
    static const char *const AFTER[] = { "please", "thanks", "thank you", "for me", "now", "gemini" };
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < (int)(sizeof BEFORE / sizeof BEFORE[0]); i++) again |= lead(&s, BEFORE[i]);
    }
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < (int)(sizeof AFTER / sizeof AFTER[0]); i++) again |= tail(s, AFTER[i]);
    }
    if (!*s || words(s) > 9) return false;

    char first[16];
    snprintf(first, sizeof first, "%.*s", (int)strcspn(s, " "), s);

    if (is(s, "|go home|go back home|go to the home screen|go to home|home screen|")) return set(c, VCMD_HOME, 0, false);
    if (is(s, "|close all|close all apps|close all the apps|close everything|clear all apps|clear recent apps|"))
        return set(c, VCMD_CLOSE_ALL, 0, false);
    if (is(s, "|mute|mute the watch|mute sound|mute the sound|mute volume|silence|be quiet|")) return set(c, VCMD_MUTE, 0, false);
    if (is(s, "|unmute|unmute the watch|unmute sound|unmute the sound|unmute volume|")) return set(c, VCMD_UNMUTE, 0, false);
    if (is(s, "|play|resume|play music|play the music|resume music|resume the music|resume playback|play some music|")) return set(c, VCMD_PLAY, 0, false);
    if (is(s, "|pause|pause music|pause the music|stop music|stop the music|pause playback|pause the song|stop playing|")) return set(c, VCMD_PAUSE, 0, false);
    if (is(s, "|next|skip|next song|next track|skip song|skip this song|skip the song|play the next song|")) return set(c, VCMD_NEXT, 0, false);
    if (is(s, "|previous|previous song|previous track|last song|go back a song|play the previous song|")) return set(c, VCMD_PREVIOUS, 0, false);

    const bool verb = is(first, "|set|turn|make|put|change|increase|raise|decrease|lower|reduce|dim|brighten|max|maximum|half|full|");
    const bool light = has(s, "brightness") || has(s, "screen") || has(s, "display");
    const bool sound = has(s, "volume") || has(s, "sound") || has(s, "audio") || has(s, "music");
    if ((light || is(s, "|brighter|dimmer|dim|brighten|")) && (verb || is(first, "|brightness|screen|display|brighter|dimmer|auto|automatic|"))) {
        if ((has(s, "auto") || has(s, "automatic")) && !has(s, "off")) return set(c, VCMD_BRIGHT_AUTO, 0, false);
        if (has(s, "turn off") || has(s, "timeout")) return false;
        return amount(s, c, VCMD_BRIGHT_SET, VCMD_BRIGHT_STEP);
    }
    const bool loud = is(s, "|louder|quieter|turn it up|turn it down|make it louder|make it quieter|");
    if ((sound && (verb || is(first, "|volume|sound|audio|music|"))) || loud) {
        if (has(s, "music") || has(s, "phone")) {
            if (!amount(s, c, VCMD_VOL_SET, VCMD_MUSIC_VOL)) return false;
            if (c->kind == VCMD_MUSIC_VOL) return true;
            memset(c, 0, sizeof *c);     // (the phone's volume only steps)
            return false;
        }
        return amount(s, c, VCMD_VOL_SET, VCMD_VOL_STEP);
    }

    char *rest = s;
    vcmd_kind_t k = VCMD_NONE;
    if (lead(&rest, "open") || lead(&rest, "open up") || lead(&rest, "launch") || lead(&rest, "start") || lead(&rest, "go to") || lead(&rest, "show me"))
        k = VCMD_OPEN;
    else if (lead(&rest, "close") || lead(&rest, "quit") || lead(&rest, "exit") || lead(&rest, "kill")) k = VCMD_CLOSE;
    if (k == VCMD_NONE) return false;
    lead(&rest, "up");
    if (!lead(&rest, "the")) lead(&rest, "my");
    if (k == VCMD_CLOSE && is(rest, "|this|it|app|this app|current app|")) rest[0] = 0;
    else { tail(rest, "app"); if (!*rest) return false; }
    vcmd_key(rest, c->name, sizeof c->name);
    return set(c, k, 0, false);
}
