// Speaker on DAC IO26: one task (core 0) owns the DAC, everything here is thread-safe and never blocks the caller.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum BeepKind : uint8_t { BEEP_STARTUP = 0, BEEP_TAP, BEEP_LISTEN, BEEP_ERROR, BEEP_DONE, BEEP_POMO_FOCUS_END, BEEP_POMO_BREAK_END, BEEP_COUNT };

void audioBegin();                 // call once from setup()
void audioSetVolume(int v);        // 1..100 (clamped)
int audioVolume();
void audioBeep(uint8_t kind);      // BeepKind; dropped while speech is playing
float audioLevel();                // 0..1 loudness of what is playing right now (for the eyes / talk animation)
bool audioBusy();                  // beep or speech queued / playing

// Speech clip: the WHOLE reply is stored first (IMA ADPCM 4 bit mono, 2 samples per byte, low nibble first, in the flash scratch
// store, see flashstore.h) and only then played, decoded on the fly by the audio task. Nothing is played while it downloads.
// Sequence (net worker): audioClipBegin -> audioClipWrite* -> audioClipPlay (or audioClipAbort on failure).
constexpr size_t AUDIO_CLIP_MAX = 60000;                    // bytes: 10 s at 12 kHz
void audioClipPreErase();              // erase the speech flash region in the background (core 0 task) so the next clip write needs no erases; no-op while busy
bool audioClipReady();                 // speech store free (no clip open / playing)
bool audioClipBegin(uint32_t rate);
bool audioClipWrite(const uint8_t *p, size_t n);            // false = the clip store is full (the part that fits IS kept)
size_t audioClipBytes();
bool audioClipPlay();                                       // queue the stored clip; the audio task releases it when done
void audioClipAbort();                                      // drop a clip that is being written
void audioStop();                                           // abort the current speech
bool audioSpeaking();                                       // a speech is playing right now
