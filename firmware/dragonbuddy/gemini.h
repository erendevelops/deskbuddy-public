// Gemini over HTTPS (generateContent), streaming both ways. Call only from ONE task (the net worker):
// the module keeps static scratch buffers instead of using the stack.
#pragma once
#include <stddef.h>
#include <stdint.h>

constexpr uint32_t GEM_PLAY_RATE = 12000;    // speech is stored as IMA ADPCM (4 bit) at this rate = 6 KB/s

struct GemBrainResult {
  char heard[160];
  char reply[260];
};

// Recording: IMA ADPCM mono samples (what POST /audio stored, 2 per byte), `rate` Hz (8000 from pc_mic.py).
// Tries model x key fallbacks. true = result filled.
bool geminiBrain(const uint8_t *rec, size_t samples, uint32_t rate, GemBrainResult &out);

// Text -> speech, stored as a whole clip (IMA ADPCM at GEM_PLAY_RATE, flash scratch store, max AUDIO_CLIP_MAX bytes, audio.h) and
// then handed to the speaker in one piece: playback starts only when the download is complete, so it can never stutter.
// A reply longer than the store is cut (fade-out of the last 80 ms) and the download stops early.
// Returns the clip bytes queued for playback (playback is running or queued: audioBusy()), 0 on failure.
size_t geminiSpeak(const char *text, const char *voice);

const char *geminiLastError();     // short, human readable ("429 rate limit", "TLS connect failed", ...)
const char *geminiLastModel();     // model that answered last
int geminiKeyCount();
