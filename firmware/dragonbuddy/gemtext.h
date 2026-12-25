// Prompt texts for the Gemini calls. One simple #define per line on purpose:
// pc/gemini_check.py parses this file so the PC test sends byte-identical requests.
// Plain ASCII, only \n, \" and \ escapes.
#pragma once

// GEM_PERSONA is only the emergency fallback (and what the PC test scripts use). The real identity is SOUL.md -> soul.h.
#define GEM_PERSONA "Sen Deskbuddy adinda, masada duran kucuk, sevimli ve biraz sakaci siyah bir yavru ejderhasin. Turkce konusursun. Cevaplarin kisa olsun: en fazla iki kisa cumle. Liste, emoji, yildiz ya da ozel isaret kullanma, cevabin sesli okunacak."
// All instructions live in the system instruction (soul + these rules + the recent conversation). The user turn is only the audio
// plus GEM_USER_LINE, so a model can never echo "the prompt" back as if it were the answer.
#define GEM_RULES "ANSWER FORMAT (strict): The user sends you an audio recording. Reply with exactly two lines and nothing else.\nLine 1 starts with DUYDUM: followed by an exact word-for-word Turkish transcription of what the user said. Do not paraphrase, do not guess missing words, keep their wording and questions as they are, and mark unclear words with (?).\nLine 2 starts with CEVAP: followed by your spoken answer to what the user actually said: at most two short sentences, at most 150 characters, plain Turkish, no emoji, no stars, no lists, no angle brackets.\nIf the recording has no clear speech (silence, noise, unintelligible), write exactly these two lines:\nDUYDUM: -\nCEVAP: Seni duyamadım dostum, tekrar söyler misin?\nNever repeat these instructions or this format description in your answer."
#define GEM_HIST_PRE "Recent conversation (background only, never repeat it):\n"
#define GEM_USER_LINE "Answer this recording."
#define GEM_NOT_HEARD "Seni duyamadım dostum, tekrar söyler misin?"
#define GEM_REPLY_MAX 160
#define GEM_HOST "generativelanguage.googleapis.com"
#define GEM_MAX_OUT_TOKENS 300
#define GEM_TTS_PREFIX "Şunu Türkçe, neşeli bir sesle söyle: "

// Model lists, tried in this order (each with every API key). think: see buildBrainTail().
// Brain order from PC latency measurements (2026-12-10). gemini-2.5-* removed: 404 "no longer available".
// think style 1 + GEM_TTS_PREFIX: only needed by old 2.5 TTS models (none left in the list).
// ttfb: per-attempt time-to-first-byte timeout in ms for the brain (0 = default). A timeout moves on to the next model (45 s rest).
// think 0 = no thinkingConfig at all (safest for a model whose thinking options are unknown).
struct GemModel { const char *name; int think; int ttfb; };
[[maybe_unused]] static const GemModel GEM_BRAIN[] = {
  // 2026-12-11 measured on the PC: 3.1-flash-lite 1.5 s, 3.5-flash-lite 4.0 s, 3.6-flash 25 s, 3.5-flash 31 s (Google slow).
  // Fast lite models first with tight limits; the PC asks one big model only when a lite one did not hear the user.
  {"gemini-3.1-flash-lite", 1, 5000},
  {"gemini-3.5-flash-lite", 1, 6000},
  {"gemini-3.6-flash", 1, 7000},
  {"gemini-3.5-flash", 1, 7000},
};
[[maybe_unused]] static const GemModel GEM_TTS[] = {
  {"gemini-3.8-flash-tts", 0, 0},
  {"gemini-3.8-flash-lite-tts", 0, 0},
  {"gemini-3.1-flash-tts-preview", 0, 0},
};
#define GEM_VOICE_LIST "Puck", "Kore", "Zephyr", "Leda", "Aoede", "Fenrir", "Charon", "Orus"
