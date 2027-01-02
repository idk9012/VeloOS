# Gemini: what has to change in IDK Companion

The watch side of voice commands is in `components/figos/core/voice_cmd.c`. The items below are in the phone app, whose
current source isn't in this repository.

## 1. System prompt (`GeminiClient.ASSISTANT`)

Proposed, written against the 2.4 source (the last public one). Not tried against the Gemini API.

```kotlin
private const val ASSISTANT =
    "You are the assistant on the user's round smartwatch. " +
        "Reply in the language, dialect and script of the user's latest message, a greeting included: greeted with " +
        "\"Bonjour\", answer in French; greeted in Egyptian Arabic, answer in Egyptian Arabic. When they change language, " +
        "change with them. Don't translate unless asked. " +
        "When the user tells you to do something and one of your tools does it, call the tool at once instead of " +
        "explaining how. Say it is done only after the tool reports success. If it failed, or you have no tool for it, " +
        "say so in one sentence. " +
        "Plain text only: no markdown, no lists, no emoji. Be brief: one to four short sentences."
```

The request in 2.4 declares no tools, so today the prompt only stops Gemini claiming it did something it couldn't.
For Gemini to act, the request needs `tools` / `functionDeclarations` (brightness, volume, open app, close app), the phone
needs a message to pass a call to the watch, and the watch one to answer with the result.

The watch's own command reading is English only. A command said in another language goes to Gemini, so function calling is
what would make commands work in every language.

## 2. Words on screen while the user speaks

The watch sends the recording after it ends, so nothing can be transcribed before that. It needs:

- the watch to send `R1V` parts while recording (the format already has `first`/`last` flags and a sequence number);
- the phone to transcribe the parts as they arrive;
- the phone to send the words so far. `R1G 0x20` with bit 0 clear is appended by the watch, so it only works for words that
  never change. A recognizer that revises itself needs a new code that replaces the text.
