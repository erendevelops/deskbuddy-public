#include "audio.h"
#include <Arduino.h>
#include <math.h>
#include "config.h"
#include "driver/dac_continuous.h"
#include "flashstore.h"
#include "streamdec.h"

namespace {

constexpr uint32_t DAC_RATE = 24000;          // DAC sample clock, everything is converted to this
constexpr int BLOCK = 256;                    // output samples per DMA write (~10.7 ms)

enum CmdType : uint8_t { CMD_BEEP, CMD_CLIP };

struct Cmd {
  uint8_t type;
  uint8_t kind;
  const uint8_t *buf;                            // CMD_CLIP: memory-mapped IMA ADPCM
  uint32_t n;                                    // CMD_CLIP: samples
  uint32_t rate;
};

FlashRegion clip;                                // the speech clip (written by the net worker, then read by the audio task)
uint32_t clipRate = 0;
volatile bool clipOpen = false, clipPlaying = false;

// Background pre-erase of the speech flash region: a flash sector erase takes ~45 ms, so doing it while a clip streams in (over the
// USB link: the UART ISR cannot run during a flash operation) forced stop-and-wait. Started when the AI starts thinking.
constexpr uint32_t SECTOR_BYTES = 4096;
volatile int preState = 0;                       // 0 none, 1 erasing, 2 whole region erased
volatile uint32_t preDone = 0;                   // bytes erased from the region start so far
volatile bool preStop = false;

uint32_t speechRegionBytes() {
  uint32_t cap = FLASH_SPEECH_CAP < AUDIO_CLIP_MAX ? FLASH_SPEECH_CAP : (uint32_t)AUDIO_CLIP_MAX;
  return (cap + SECTOR_BYTES - 1) / SECTOR_BYTES * SECTOR_BYTES;
}

void preEraseTask(void *) {
  uint32_t total = speechRegionBytes(), t0 = millis();
  uint32_t done = 0;
  bool ok = true;
  while (done < total && !preStop) {
    if (!flashEraseRange(FLASH_SPEECH_BASE + done, SECTOR_BYTES)) { ok = false; break; }
    done += SECTOR_BYTES;
    preDone = done;
    vTaskDelay(pdMS_TO_TICKS(8));                // let the UI / link tasks run between the ~45 ms erases
  }
  Serial.printf("[AUDIO] speech pre-erase %s: %u of %u bytes in %u ms\n", done >= total ? "done" : ok ? "stopped" : "FAILED", (unsigned)done,
                (unsigned)total, (unsigned)(millis() - t0));
  preState = done >= total ? 2 : 0;
  if (done < total && done) preDone = done;      // keep the erased prefix usable
  vTaskDelete(nullptr);
}

dac_continuous_handle_t dac = nullptr;
QueueHandle_t queue = nullptr;
volatile int volume = VOLUME_DEFAULT;
volatile float level = 0;
volatile int pending = 0;                     // queued + playing commands
volatile bool speaking = false;
volatile bool stopFlag = false;

// first order error feedback quantiser: 16 bit signed * volume -> 8 bit unsigned around 128.
// At volume 5 only a few DAC steps are used, noise shaping keeps that listenable.
int32_t qerr = 0;
constexpr int32_t QDIV = 100 * 256;           // volume(1..100) * 256 (16 bit -> 8 bit)

inline uint8_t quant(int32_t x16) {
  int32_t t = x16 * volume + qerr;
  int32_t q = t >= 0 ? (t + QDIV / 2) / QDIV : -((-t + QDIV / 2) / QDIV);
  qerr = t - q * QDIV;
  q += 128;
  return (uint8_t)(q < 0 ? 0 : q > 255 ? 255 : q);
}

// ---- output stage -------------------------------------------------------------------------------------------------
// The DAC is only powered up while something plays. Idle = DAC channel disabled (nothing is clocked out of the chip),
// the output is ramped smoothly 128 -> 0 before it is disabled and 0 -> 128 after it is enabled, so there is no click.
bool dacOn = false;
uint8_t lastOut = 0;                          // last byte written (the ramps start from here)
uint32_t idleSince = 0;
constexpr int RAMP_MS = 80;                   // slow smoothstep: the amp / supply never sees a fast step
constexpr uint32_t IDLE_OFF_MS = 300;
constexpr int FADE = 120;                     // 5 ms fades at DAC_RATE (underrun / start of data)

uint32_t dacTimeouts = 0;
bool dacBroken = false;

void dacWrite(const uint8_t *p, size_t n) {
  if (!dac || !dacOn || !n || dacBroken) return;
  if (dac_continuous_write(dac, (uint8_t *)p, n, nullptr, 200) != ESP_OK) {   // never block forever
    dacTimeouts++;
    dacBroken = true;                          // stop feeding this instance; it is rebuilt before the next sound
    Serial.println("[AUDIO] DAC write timeout: channel will be rebuilt");
  }
  lastOut = p[n - 1];
}

void writeSilence() {
  uint8_t z[BLOCK];
  memset(z, 128, sizeof(z));
  qerr = 0;
  dacWrite(z, sizeof(z));
}

// Smoothstep ramp from the last written byte to `target`.
void rampTo(uint8_t target, int ms) {
  int total = (int)((uint64_t)DAC_RATE * ms / 1000);
  if (total < 1) total = 1;
  float from = (float)lastOut, to = (float)target;
  uint8_t out[BLOCK];
  int done = 0;
  qerr = 0;
  while (done < total) {
    int n = total - done < BLOCK ? total - done : BLOCK;
    for (int i = 0; i < n; i++) {
      float t = (float)(done + i + 1) / total;
      float sm = t * t * (3.0f - 2.0f * t);
      out[i] = (uint8_t)(from + (to - from) * sm + 0.5f);
    }
    dacWrite(out, n);
    done += n;
  }
}

// The DAC channel is CREATED fresh for every sound and DELETED when idle. Re-enabling a disabled
// dac_continuous channel left dac_continuous_write() stalled on the board (2nd clip hung / crawled), and a deleted
// channel also means nothing is clocked to the amp at idle (no hum).
bool parked = false;                          // kept for the idle loop; true never happens with the delete scheme

bool dacCreate() {
  dac_continuous_config_t cfg = {
    .chan_mask = DAC_CHANNEL_MASK_CH1,         // GPIO26
    .desc_num = 4,
    .buf_size = 1024,
    .freq_hz = DAC_RATE,
    .offset = 0,
    .clk_src = DAC_DIGI_CLK_SRC_DEFAULT,
    .chan_mode = DAC_CHANNEL_MODE_SIMUL,
  };
  if (dac_continuous_new_channels(&cfg, &dac) != ESP_OK) { dac = nullptr; return false; }
  if (dac_continuous_enable(dac) != ESP_OK) { dac_continuous_del_channels(dac); dac = nullptr; return false; }
  dacBroken = false;
  return true;
}

void dacDestroy() {
  if (!dac) return;
  if (dacOn) dac_continuous_disable(dac);
  dac_continuous_del_channels(dac);
  dac = nullptr;
  dacOn = false;
  dacBroken = false;
  pinMode(PIN_SPEAKER, OUTPUT);               // hold the amp input at 0 V while idle (no floating pin, no hum)
  digitalWrite(PIN_SPEAKER, LOW);
}

void dacUp() {
  if (dacOn && dacBroken) dacDestroy();
  if (dacOn) return;
  if (!dacCreate()) { Serial.println("[AUDIO] DAC create failed"); return; }
  dacOn = true;
  lastOut = 0;
  parked = false;
  rampTo(128, RAMP_MS);
}

void dacDown() {
  if (!dacOn) return;
  if (!dacBroken) {
    rampTo(0, RAMP_MS);
    uint8_t z[1024];
    memset(z, 0, sizeof(z));
    for (int i = 0; i < 5; i++) dacWrite(z, sizeof(z));    // > the 4 DMA buffers: the ramp really plays before the delete
  }
  dacDestroy();
  level = 0;
}

void writeZeros() {
  uint8_t z[BLOCK];
  memset(z, 0, sizeof(z));
  dacWrite(z, sizeof(z));
}

void settle() {                               // after any sound: glide to the midpoint, never jump
  if (lastOut != 128) rampTo(128, 8);
  qerr = 0;
  idleSince = millis();
}

// 16 bit soft limiter: linear up to LIM_KNEE, then an asymptotic curve towards full scale (no wraparound, no hard clip edge).
constexpr int32_t LIM_KNEE = 22000;
inline int32_t limit16(int32_t x) {
  int32_t a = x < 0 ? -x : x;
  if (a > LIM_KNEE) {
    int64_t over = a - LIM_KNEE, room = 32767 - LIM_KNEE;
    a = LIM_KNEE + (int32_t)(over * room / (over + room));
  }
  return x < 0 ? -a : a;
}

// A tone with short fade in/out (no clicks). Returns false when speech/stop interrupts (never for beeps).
void tone(float freq, int ms, float amp) {
  int total = (int)((uint64_t)DAC_RATE * ms / 1000);
  int fade = (int)(DAC_RATE / 200);           // 5 ms
  if (fade * 2 > total) fade = total / 2;
  uint8_t out[BLOCK];
  float ph = 0, dph = 2.0f * (float)M_PI * freq / DAC_RATE;
  int done = 0;
  while (done < total) {
    int n = total - done < BLOCK ? total - done : BLOCK;
    float lvl = 0;
    for (int i = 0; i < n; i++) {
      int k = done + i;
      float env = 1.0f;
      if (k < fade) env = (float)k / fade;
      else if (total - k < fade) env = (float)(total - k) / fade;
      float v = sinf(ph) * amp * env;
      ph += dph;
      if (ph > 6.2831853f) ph -= 6.2831853f;
      lvl += fabsf(v);
      out[i] = quant(limit16((int32_t)(v * 32000.0f)));
    }
    level = lvl / n * 3.0f > 1.0f ? 1.0f : lvl / n * 3.0f;
    dacWrite(out, n);
    done += n;
  }
}

// Soft chime note: pure sine, smoothstep attack (10 ms) and a smoothstep decay down to silence at the end of the note
// (no click at either edge). Same output path / volume handling as tone().
void chime(float freq, int ms, float amp) {
  int total = (int)((uint64_t)DAC_RATE * ms / 1000);
  int att = (int)(DAC_RATE / 100);            // 10 ms
  if (att * 2 > total) att = total / 2;
  if (att < 1) att = 1;
  uint8_t out[BLOCK];
  float ph = 0, dph = 2.0f * (float)M_PI * freq / DAC_RATE;
  int done = 0;
  while (done < total) {
    int n = total - done < BLOCK ? total - done : BLOCK;
    float lvl = 0;
    for (int i = 0; i < n; i++) {
      int k = done + i;
      float a = k < att ? (float)k / att : 1.0f;
      a = a * a * (3.0f - 2.0f * a);
      float d = (float)(total - k) / (float)(total - att);
      if (d > 1.0f) d = 1.0f;
      d = d * d * (3.0f - 2.0f * d);
      float v = sinf(ph) * amp * a * d;
      ph += dph;
      if (ph > 6.2831853f) ph -= 6.2831853f;
      lvl += fabsf(v);
      out[i] = quant(limit16((int32_t)(v * 32000.0f)));
    }
    level = lvl / n * 3.0f > 1.0f ? 1.0f : lvl / n * 3.0f;
    dacWrite(out, n);
    done += n;
  }
}

void gap(int ms) {
  int total = (int)((uint64_t)DAC_RATE * ms / 1000);
  for (int d = 0; d < total; d += BLOCK) writeSilence();
}

void playBeep(uint8_t kind) {
  const float A = 0.6f;
  switch (kind) {
    case BEEP_STARTUP: tone(1047, 60, A); tone(1568, 90, A); break;
    case BEEP_TAP:     tone(1318, 22, A * 0.7f); break;
    case BEEP_LISTEN:  tone(880, 45, A); tone(1175, 70, A); break;
    case BEEP_ERROR:   tone(392, 110, A); gap(20); tone(262, 200, A); break;
    case BEEP_DONE:    tone(1568, 50, A * 0.8f); tone(1047, 80, A * 0.8f); break;
    case BEEP_POMO_FOCUS_END: chime(988, 200, A * 0.7f); chime(784, 200, A * 0.7f); chime(659, 200, A * 0.7f); break;   // B5 G5 E5, 600 ms
    case BEEP_POMO_BREAK_END: chime(784, 180, A * 0.7f); chime(1047, 220, A * 0.7f); break;                          // G5 C6, 400 ms
    default: break;
  }
  level = 0;
}

// Plays the whole stored clip: IMA ADPCM decoded on the fly, linearly interpolated up to the DAC rate. Everything is in flash already,
// so the only real-time constraint is the decode speed (measured and logged).
void playClip(const Cmd &c) {
  const uint8_t *d = c.buf;
  const uint32_t n = c.n;
  uint32_t t0 = millis();
  // pass 1: loudest sample -> one fixed gain for the whole clip (volume 1..100 spans the DAC range whatever the TTS level was)
  int peak = 1;
  {
    ImaState st;
    for (uint32_t i = 0; i < n; i++) {
      int a = imaDecode(st, (i & 1) ? (uint8_t)(d[i >> 1] >> 4) : (uint8_t)(d[i >> 1] & 0x0F));
      if (a < 0) a = -a;
      if (a > peak) peak = a;
    }
  }
  float gain = 30000.0f / peak;
  if (gain > 6.0f) gain = 6.0f;
  const uint64_t step = ((uint64_t)c.rate << 16) / DAC_RATE;               // 16.16 fixed point
  const uint64_t outTotal = n > 1 ? ((uint64_t)(n - 1) << 16) / step : 0;
  const uint32_t fadeOut = DAC_RATE * 80 / 1000;                           // last 80 ms fade out
  ImaState dec;
  uint32_t decoded = 0;
  auto nextSample = [&]() -> int {
    if (decoded >= n) return 0;
    uint32_t i = decoded++;
    return imaDecode(dec, (i & 1) ? (uint8_t)(d[i >> 1] >> 4) : (uint8_t)(d[i >> 1] & 0x0F));
  };
  int s0 = nextSample(), s1 = nextSample();
  uint32_t cur = 0;                                                        // index of s0
  uint64_t pos = 0, outCount = 0;
  uint8_t out[BLOCK];
  speaking = true;
  stopFlag = false;
  qerr = 0;
  int fadeIn = 0;
  uint32_t maxUs = 0, blocks = 0, slow = 0;
  const uint32_t budgetUs = (uint32_t)((uint64_t)BLOCK * 1000000 / DAC_RATE);
  Serial.printf("[AUDIO] clip start: %u samples @%u Hz (%.1f s), peak %d, gain %.2f, prep %u ms\n", (unsigned)n, (unsigned)c.rate, (float)n / c.rate, peak, gain, (unsigned)(millis() - t0));
  bool done = false;
  while (!stopFlag && !done) {
    uint32_t tb = micros();
    float lsum = 0;
    int i = 0;
    for (; i < BLOCK; i++) {
      uint32_t idx = (uint32_t)(pos >> 16);
      if (idx + 1 >= n) { done = true; break; }
      while (cur < idx) { s0 = s1; s1 = nextSample(); cur++; }
      int s = s0 + (int)(((int64_t)(s1 - s0) * (int64_t)(pos & 0xFFFF)) >> 16);
      int32_t x = limit16((int32_t)((float)s * gain));
      if (fadeIn < FADE) x = x * fadeIn++ / FADE;
      uint64_t left = outTotal > outCount ? outTotal - outCount : 0;
      if (left < fadeOut) x = (int32_t)((int64_t)x * (int64_t)left / fadeOut);
      lsum += fabsf((float)x);
      out[i] = quant(x);
      pos += step;
      outCount++;
    }
    uint32_t us = micros() - tb;
    if (us > maxUs) maxUs = us;
    if (us > budgetUs) slow++;
    blocks++;
    float l = (lsum / (i ? i : 1)) / 32768.0f * 5.0f;
    level = l > 1.0f ? 1.0f : l;
    dacWrite(out, i);
  }
  speaking = false;
  settle();
  level = 0;
  Serial.printf("[AUDIO] clip done: %u blocks, max block compute %u us (budget %u us), over-budget blocks (underruns) %u, played %u ms\n", (unsigned)blocks,
                (unsigned)maxUs, (unsigned)budgetUs, (unsigned)slow, (unsigned)(millis() - t0));
  Serial.printf("[STACK] audio=%u free\n", (unsigned)uxTaskGetStackHighWaterMark(nullptr));
}

void audioTask(void *) {
  Cmd c;
  idleSince = millis();
  for (;;) {
    if (xQueueReceive(queue, &c, dacOn ? 0 : pdMS_TO_TICKS(10)) == pdTRUE) {
      dacUp();
      if (c.type == CMD_BEEP) {
        if (volume > 0) playBeep(c.kind);
        settle();
      } else {
        playClip(c);
        flashRegionReset(clip);                 // unmap + forget
        clipPlaying = false;
      }
      __atomic_fetch_sub(&pending, 1, __ATOMIC_SEQ_CST);
    } else if (dacOn) {
      if (parked) writeZeros();                // parked at 0 V, paced by the DMA
      else if (millis() - idleSince > IDLE_OFF_MS) dacDown();
      else writeSilence();                     // constant midpoint, paced by the DMA
      level = level * 0.7f;
    }
  }
}

}  // namespace

void audioBegin() {
  flashStoreInit();
  queue = xQueueCreate(6, sizeof(Cmd));
  xTaskCreatePinnedToCore(audioTask, "audio", 4096, nullptr, 5, nullptr, 0);
  Serial.printf("[AUDIO] DAC on IO%d, %u Hz, volume %d\n", PIN_SPEAKER, (unsigned)DAC_RATE, (int)volume);
}

void audioSetVolume(int v) { volume = v < 1 ? 1 : v > 100 ? 100 : v; }
int audioVolume() { return volume; }
float audioLevel() { return level; }
bool audioBusy() { return pending > 0; }

void audioBeep(uint8_t kind) {
  if (!queue || speaking || kind >= BEEP_COUNT) return;
  Cmd c = {CMD_BEEP, kind, nullptr, 0, 0};
  __atomic_fetch_add(&pending, 1, __ATOMIC_SEQ_CST);
  if (xQueueSend(queue, &c, 0) != pdTRUE) __atomic_fetch_sub(&pending, 1, __ATOMIC_SEQ_CST);
}

bool audioSpeaking() { return speaking; }

bool audioClipReady() { return queue && !clipOpen && !clipPlaying && flashStoreInit(); }

void audioClipPreErase() {
  if (!queue || clipOpen || clipPlaying || pending > 0 || preState != 0 || !flashStoreInit()) return;
  preState = 1;
  preDone = 0;
  preStop = false;
  if (xTaskCreatePinnedToCore(preEraseTask, "preerase", 3072, nullptr, 1, nullptr, 0) != pdPASS) preState = 0;
}

bool audioClipBegin(uint32_t rate) {
  if (!queue || clipOpen || clipPlaying || rate < 4000 || !flashStoreInit()) return false;
  clipOpen = true;
  flashRegionInit(clip, FLASH_SPEECH_BASE, FLASH_SPEECH_CAP < AUDIO_CLIP_MAX ? FLASH_SPEECH_CAP : AUDIO_CLIP_MAX);
  clipRate = rate;
  if (preState == 1) {                           // still erasing: wait a bounded time, then take what is erased so far
    uint32_t t0 = millis();
    while (preState == 1 && millis() - t0 < 1500) vTaskDelay(pdMS_TO_TICKS(5));
    if (preState == 1) {
      preStop = true;
      while (preState == 1) vTaskDelay(pdMS_TO_TICKS(5));
    }
  }
  if (preDone) flashRegionMarkErased(clip, preDone);   // the rest (if any) is erased on the fly by the writes
  preState = 0;                                  // the region is dirty again after this clip
  preDone = 0;
  return true;
}

bool audioClipWrite(const uint8_t *p, size_t n) {
  if (!clipOpen) return false;
  return flashRegionWrite(clip, p, n);
}

size_t audioClipBytes() { return clipOpen ? clip.size : 0; }

void audioClipAbort() {
  if (!clipOpen) return;
  flashRegionReset(clip);
  clipOpen = false;
}

bool audioClipPlay() {
  if (!clipOpen) return false;
  clipOpen = false;
  size_t bytes = clip.size;
  const uint8_t *ptr = bytes >= 16 ? flashRegionMap(clip) : nullptr;
  if (!ptr) { flashRegionReset(clip); return false; }
  Cmd c = {CMD_CLIP, 0, ptr, (uint32_t)(bytes * 2), clipRate};
  clipPlaying = true;
  __atomic_fetch_add(&pending, 1, __ATOMIC_SEQ_CST);
  if (xQueueSend(queue, &c, 0) != pdTRUE) {
    __atomic_fetch_sub(&pending, 1, __ATOMIC_SEQ_CST);
    clipPlaying = false;
    flashRegionReset(clip);
    return false;
  }
  return true;
}

void audioStop() { stopFlag = true; }
