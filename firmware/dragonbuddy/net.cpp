#include "net.h"
#include "serial_link.h"
#include <Arduino.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include "audio.h"
#include "config.h"
#include "flashstore.h"
#include "gemini.h"
#include "gemtext.h"
#include "secrets.h"
#include "soul.h"
#include "streamdec.h"

namespace {

constexpr uint32_t REC_RATE_MAX = 48000;
constexpr size_t REC_MAX_SAMPLES = 100000;     // recording cap: IMA ADPCM in flash (2 samples per byte = 50 KB) = 12.5 s @ 8 kHz, independent of the heap
static_assert(REC_MAX_SAMPLES / 2 <= FLASH_REC_CAP, "recording does not fit its flash region");
constexpr uint32_t LISTEN_TIMEOUT_MS = 30000;
constexpr uint32_t ERROR_HOLD_MS = 5000;
constexpr uint32_t THINK_MAX_MS = 30000;        // PC-side AI: a 'thinking' announcement expires by itself if the PC never delivers
constexpr size_t PLAY_PREFIX = 8;               // POST /play body: u32 rate, u16 heardLen, u16 replyLen (little endian), heard, reply, ADPCM

const char *const VOICES[] = {GEM_VOICE_LIST};
constexpr int VOICE_N = sizeof(VOICES) / sizeof(VOICES[0]);

enum JobType : uint8_t { JOB_NONE, JOB_VOICE, JOB_SAY, JOB_PLAYWAIT };   // PLAYWAIT: a clip from the PC (POST /play) is playing, hold the job slot until it ends
struct Job {
  JobType type;
  const uint8_t *rec;                          // memory-mapped IMA ADPCM recording (flash), valid until recRelease()
  size_t samples;
  uint32_t rate;
  char text[260];
};

enum AiPhase : uint8_t { PH_IDLE, PH_THINKING, PH_SPEAKING };

WiFiServer server(80);
TaskHandle_t workerTask = nullptr, netTask = nullptr;
SemaphoreHandle_t mx = nullptr;                // guards the strings below
Job job;
volatile bool jobBusy = false;                 // a job is queued or running
volatile AiPhase phase = PH_IDLE;
volatile uint32_t listenUntil = 0, errorUntil = 0;
volatile uint32_t thinkUntil = 0;              // the PC says it is working on an answer (POST /state thinking): eyes show 'thinking' until then
volatile bool pttHeld = false;                 // listening toggle is on (dragon page long hold), polled by the PC via GET /ptt
FlashRegion recRegion;                         // the recording of the current job
volatile uint32_t pttSeq = 0, pttDeadline = 0, lastPollMs = 0;
volatile uint32_t deckSeq = 0;                 // deck page: bumped per queued click (UI core 1 writes, net core 0 reads)
volatile uint8_t deckId = 0;
portMUX_TYPE deckMux = portMUX_INITIALIZER_UNLOCKED;
constexpr uint32_t PTT_MAX_MS = 15000;         // listening toggle: the PC records until it hears the user stop (VAD) and uploads; give up after this
constexpr uint32_t PTT_UPLOAD_MS = 12000;      // once the upload started the buddy keeps 'listening' until the job is queued
volatile int voiceIdx = 0;
volatile int wifiReason = 0;
volatile bool serverUp = false;
char lastHeard[160] = "", lastReply[260] = "", lastError[48] = "";

void lock() { xSemaphoreTake(mx, portMAX_DELAY); }
void unlock() { xSemaphoreGive(mx); }

void setLastError(const char *e) {
  lock();
  snprintf(lastError, sizeof(lastError), "%s", e);
  unlock();
}

const char *wifiReasonText(int r) {
  switch (r) {
    case 201: return "WiFi not found (2.4 GHz?)";
    case 202: case 15: case 204: case 2: case 6: case 7: return "WiFi wrong password";
    case 0: return "connecting...";
    default: return "WiFi lost, retrying";
  }
}

void memNote(const char *tag) {
  Serial.printf("[MEM] %s free8=%u largest=%u minEver=%u\n", tag, (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
}

void recRelease() { flashRegionReset(recRegion); }

// ------------------------------------------------------------------ worker: brain -> TTS -> speaker
void failJob(const char *why) {
  setLastError(why);
  errorUntil = millis() + ERROR_HOLD_MS;
  audioBeep(BEEP_ERROR);
  Serial.printf("[AI] job failed: %s\n", why);
}

void speakText(const char *text) {
  // The reply is downloaded completely into the flash clip store and played afterwards (gemini.cpp / audio.cpp): no RAM buffer,
  // so the TLS session has the whole heap, and the speaker can never run dry while the download is still going.
  memNote("speak");
  size_t n = geminiSpeak(text, VOICES[voiceIdx]);
  if (n == 0) { failJob(geminiLastError()); return; }
  phase = PH_SPEAKING;
  uint32_t t0 = millis();
  while (audioBusy() && millis() - t0 < 30000) vTaskDelay(pdMS_TO_TICKS(40));
}

void runJob(Job &j) {
  phase = PH_THINKING;
  if (j.type == JOB_VOICE) {
    static GemBrainResult res;
    audioClipPreErase();                                    // background erase of the speech flash during the brain call
    bool ok = geminiBrain(j.rec, j.samples, j.rate, res);
    recRelease();
    j.rec = nullptr;
    if (!ok) { failJob(geminiLastError()); return; }
    lock();
    snprintf(lastHeard, sizeof(lastHeard), "%s", res.heard);
    snprintf(lastReply, sizeof(lastReply), "%s", res.reply);
    lastError[0] = 0;
    unlock();
    speakText(res.reply);
  } else if (j.type == JOB_SAY) {
    lock();
    snprintf(lastReply, sizeof(lastReply), "%s", j.text);
    lastError[0] = 0;
    unlock();
    speakText(j.text);
  } else if (j.type == JOB_PLAYWAIT) {
    phase = PH_SPEAKING;
    uint32_t t0 = millis();
    while (audioBusy() && millis() - t0 < 30000) vTaskDelay(pdMS_TO_TICKS(40));
  }
}

void workerMain(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    Job j = job;
    job.type = JOB_NONE;
    if (j.type != JOB_NONE) runJob(j);
    Serial.printf("[STACK] ai=%u net=%u free\n", (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)uxTaskGetStackHighWaterMark(netTask));
    phase = PH_IDLE;
    jobBusy = false;
  }
}

bool queueJob(const Job &j) {
  if (jobBusy) return false;
  jobBusy = true;
  job = j;
  xTaskNotifyGive(workerTask);
  return true;
}

// ------------------------------------------------------------------ tiny HTTP server
bool tcpReadLine(WiFiClient &c, char *buf, int n, uint32_t timeoutMs) {
  int l = 0;
  uint32_t t = millis();
  while (millis() - t < timeoutMs) {
    if (!c.available()) { if (!c.connected()) return false; delay(1); continue; }
    int ch = c.read();
    if (ch < 0) continue;
    if (ch == '\n') { buf[l] = 0; return true; }
    if (ch != '\r' && l < n - 1) buf[l++] = (char)ch;
  }
  return false;
}

// Reads exactly n bytes (or fails after timeoutMs without progress).
bool tcpReadExact(WiFiClient &c, uint8_t *p, size_t n, uint32_t timeoutMs) {
  size_t got = 0;
  uint32_t t = millis();
  while (got < n) {
    int a = c.available();
    if (a <= 0) {
      if (!c.connected() || millis() - t > timeoutMs) return false;
      delay(1);
      continue;
    }
    int r = c.read(p + got, a > (int)(n - got) ? n - got : (size_t)a);
    if (r > 0) { got += (size_t)r; t = millis(); }
  }
  return true;
}

void tcpDrain(WiFiClient &c, size_t n) {
  uint8_t tmp[256];
  uint32_t t = millis();
  while (n && millis() - t < 4000) {
    int a = c.available();
    if (a <= 0) { if (!c.connected()) return; delay(1); continue; }
    int r = c.read(tmp, a > (int)sizeof(tmp) ? sizeof(tmp) : a);
    if (r > 0) { n -= (size_t)r > n ? n : (size_t)r; t = millis(); }
  }
}

void tcpReply(WiFiClient &c, int code, const char *type, const char *body) {
  c.printf("HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n", code,
           code == 200 ? "OK" : "Error", type, (unsigned)strlen(body));
  c.print(body);
  c.flush();
}

struct HttpIo : NetIo {
  WiFiClient &c;
  explicit HttpIo(WiFiClient &cl) : c(cl) {}
  bool readExact(uint8_t *p, size_t n, uint32_t t) override { return tcpReadExact(c, p, n, t); }
  void drain(size_t n) override { tcpDrain(c, n); }
  void reply(int code, const char *type, const char *body) override { tcpReply(c, code, type, body); }
  bool isHttp() const override { return true; }
};
// handler helpers: same call shape as before the transport split
inline bool readExact(NetIo &io, uint8_t *p, size_t n, uint32_t t) { return io.readExact(p, n, t); }
inline void drain(NetIo &io, size_t n) { io.drain(n); }
inline void reply(NetIo &io, int code, const char *type, const char *body) { io.reply(code, type, body); }

const char *stateName(BuddyState s) {
  static const char *const N[] = {"offline", "idle", "listening", "thinking", "speaking", "error"};
  return N[s];
}

void sendStatus(NetIo &c) {
  char heard[200], rep[320], err[80], model[48];
  lock();
  jsonEscape(lastHeard, heard, sizeof(heard));
  jsonEscape(lastReply, rep, sizeof(rep));
  jsonEscape(lastError[0] ? lastError : geminiLastError(), err, sizeof(err));
  unlock();
  jsonEscape(geminiLastModel(), model, sizeof(model));
  char j[1000];
  snprintf(j, sizeof(j),
           "{\"state\":\"%s\",\"heap\":%u,\"maxblock\":%u,\"rssi\":%d,\"ip\":\"%s\",\"volume\":%d,\"voice\":\"%s\","
           "\"model\":\"%s\",\"error\":\"%s\",\"heard\":\"%s\",\"reply\":\"%s\",\"keys\":%d,\"uptime\":%u,\"api\":2}\n",
           stateName(netState()), (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), netRssi(),
           WiFi.localIP().toString().c_str(), audioVolume(), VOICES[voiceIdx], model, err, heard, rep, geminiKeyCount(),
           (unsigned)(millis() / 1000));
  reply(c, 200, "application/json", j);
}

// POST /audio: 16 bit mono PCM WAV streamed from the socket into IMA ADPCM in the flash scratch store (no RAM buffer: the heap is
// shared with the TLS session). The size limit is a fixed constant (REC_MAX_SAMPLES), the same number /info reports.
void handleAudio(NetIo &c, long len) {
  memNote("/audio");
  if (jobBusy) { drain(c, len > 0 ? (size_t)len : 0); reply(c, 503, "text/plain", "busy\n"); return; }
  const size_t cap = REC_MAX_SAMPLES;
  if (len <= 44 || (size_t)len > 44 + cap * 2 + 64) {
    Serial.printf("[NET] /audio rejected: len=%ld max=%u bytes\n", len, (unsigned)(44 + cap * 2));
    drain(c, len > 0 ? (size_t)len : 0);
    reply(c, 413, "text/plain", "too big\n");
    return;
  }
  pttHeld = false;                                        // upload started: the PC stopped recording (listen -> 0)
  thinkUntil = 0;
  listenUntil = millis() + PTT_UPLOAD_MS;                 // still 'listening' until the job is queued
  size_t left = (size_t)len;
  uint8_t hdr[16];
  uint32_t rate = 0;
  size_t dataLen = 0;
  bool haveFmt = false, haveData = false, fmtOk = false;
  if (!readExact(c, hdr, 12, 5000) || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) { reply(c, 400, "text/plain", "not a WAV\n"); return; }
  left -= 12;
  while (!haveData && left >= 8) {
    if (!readExact(c, hdr, 8, 5000)) { reply(c, 400, "text/plain", "incomplete\n"); return; }
    left -= 8;
    uint32_t sz = hdr[4] | (hdr[5] << 8) | (hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
    if (!memcmp(hdr, "data", 4)) {
      dataLen = sz > left ? left : sz;
      haveData = true;
      break;
    }
    uint32_t skip = sz + (sz & 1);
    if (!memcmp(hdr, "fmt ", 4) && sz >= 16) {
      uint8_t f[16];
      if (!readExact(c, f, 16, 5000)) { reply(c, 400, "text/plain", "incomplete\n"); return; }
      rate = f[4] | (f[5] << 8) | (f[6] << 16) | ((uint32_t)f[7] << 24);
      fmtOk = (f[0] | (f[1] << 8)) == 1 && (f[2] | (f[3] << 8)) == 1 && (f[14] | (f[15] << 8)) == 16;
      haveFmt = true;
      skip -= 16;
    }
    if (skip > left) { reply(c, 400, "text/plain", "bad WAV\n"); return; }
    drain(c, skip);
    left -= skip;
  }
  if (!haveFmt || !haveData || !fmtOk || rate < 4000 || rate > REC_RATE_MAX) {
    drain(c, left);
    reply(c, 415, "text/plain", "need 16 bit mono PCM WAV, 4-48 kHz\n");
    return;
  }
  size_t samples = dataLen / 2;
  if (samples < rate / 4) { drain(c, left); reply(c, 400, "text/plain", "too short\n"); return; }
  if (samples > cap) samples = cap;
  flashRegionInit(recRegion, FLASH_REC_BASE, FLASH_REC_CAP);
  if (!flashStoreInit()) { drain(c, left); reply(c, 503, "text/plain", "no storage\n"); setLastError("no flash store"); return; }
  uint8_t buf[512], pack[260];
  size_t done = 0, np = 0;
  ImaState ima;
  bool ok = true;
  uint32_t tu = millis();
  while (done < samples) {
    size_t want = (samples - done) * 2;
    if (want > sizeof(buf)) want = sizeof(buf);
    if (!readExact(c, buf, want, 8000)) { ok = false; break; }
    for (size_t i = 0; i + 1 < want; i += 2, done++) {
      uint8_t code = imaEncode(ima, (int16_t)(buf[i] | (buf[i + 1] << 8)));
      if (done & 1) { pack[np - 1] |= (uint8_t)(code << 4); }
      else pack[np++] = code;
    }
    // a chunk is 256 samples (an even number) except the last one, so a byte is never split across two writes
    if (!flashRegionWrite(recRegion, pack, np)) { ok = false; break; }
    np = 0;
  }
  const uint8_t *rec = ok ? flashRegionMap(recRegion) : nullptr;     // finishes the last page, maps the whole recording
  if (!ok || !rec) {
    recRelease();
    Serial.printf("[NET] /audio incomplete or flash error: %u/%u samples\n", (unsigned)done, (unsigned)samples);
    reply(c, ok ? 500 : 400, "text/plain", ok ? "flash error\n" : "incomplete\n");
    return;
  }
  Job j = {JOB_VOICE, rec, samples, rate, ""};
  listenUntil = 0;
  if (!queueJob(j)) { recRelease(); reply(c, 503, "text/plain", "busy\n"); return; }
  Serial.printf("[NET] /audio ok: %u samples @%u Hz (%.1f s) -> %u bytes ADPCM in flash, stored in %u ms, heap=%u\n", (unsigned)samples, (unsigned)rate,
                (float)samples / rate, (unsigned)recRegion.size, (unsigned)(millis() - tu), (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
  reply(c, 200, "text/plain", "ok\n");
}

// POST /state: the PC tells the dragon what it is doing. Body "thinking" (eyes show the spinner until the clip arrives, max 30 s),
// "idle" (clear it), "error" or "error:text" (shown like a failed job). 503 while a job runs.
void handleState(NetIo &c, long len) {
  char b[48] = "";
  size_t n = len > 0 && len < (long)sizeof(b) ? (size_t)len : 0;
  if (len >= (long)sizeof(b)) { drain(c, (size_t)len); reply(c, 413, "text/plain", "too long\n"); return; }
  if (n && !readExact(c, (uint8_t *)b, n, 2000)) { reply(c, 400, "text/plain", "incomplete\n"); return; }
  b[n] = 0;
  if (!strcmp(b, "idle")) { thinkUntil = 0; reply(c, 200, "text/plain", "ok\n"); return; }
  if (jobBusy) { reply(c, 503, "text/plain", "busy\n"); return; }
  if (!strcmp(b, "thinking")) {
    pttHeld = false;                                       // the PC stopped recording
    listenUntil = 0;
    thinkUntil = (millis() + THINK_MAX_MS) | 1;
    reply(c, 200, "text/plain", "ok\n");
    audioClipPreErase();                                   // while the PC thinks: erase the speech flash so /play only programs pages
  } else if (!strncmp(b, "error", 5)) {
    thinkUntil = 0;
    pttHeld = false;
    listenUntil = 0;
    failJob(b[5] == ':' && b[6] ? b + 6 : "PC AI failed");
    reply(c, 200, "text/plain", "ok\n");
  } else {
    reply(c, 400, "text/plain", "thinking | idle | error[:text]\n");
  }
}

// POST /play: a finished speech clip from the PC (IMA ADPCM, see audio.h) streamed straight into the flash speech store (no RAM
// buffer), then played. Sets heard/reply for /status. 503 while a job runs, 413 when the clip is larger than AUDIO_CLIP_MAX.
void handlePlay(NetIo &c, long len) {
  memNote("/play");
  if (jobBusy || audioSpeaking() || !audioClipReady()) { drain(c, len > 0 ? (size_t)len : 0); reply(c, 503, "text/plain", "busy\n"); return; }
  if (len < (long)PLAY_PREFIX + 16 || (size_t)len > PLAY_PREFIX + 160 + 260 + AUDIO_CLIP_MAX) {
    drain(c, len > 0 ? (size_t)len : 0);
    reply(c, 413, "text/plain", "bad size\n");
    return;
  }
  jobBusy = true;                                           // the job slot is ours until the clip has been played (JOB_PLAYWAIT)
  uint8_t pre[PLAY_PREFIX];
  char heard[160], rep[260];
  uint32_t rate = 0;
  size_t hl = 0, rl = 0, left = (size_t)len, clip = 0;
  bool ok = readExact(c, pre, PLAY_PREFIX, 5000);
  if (ok) {
    rate = pre[0] | (pre[1] << 8) | (pre[2] << 16) | ((uint32_t)pre[3] << 24);
    hl = pre[4] | (pre[5] << 8);
    rl = pre[6] | (pre[7] << 8);
    left -= PLAY_PREFIX;
    ok = rate >= 4000 && rate <= 48000 && hl < sizeof(heard) && rl < sizeof(rep) && hl + rl + 16 <= left && left - hl - rl <= AUDIO_CLIP_MAX;
    if (!ok) { jobBusy = false; drain(c, left); reply(c, 400, "text/plain", "bad header\n"); return; }
    ok = readExact(c, (uint8_t *)heard, hl, 3000) && readExact(c, (uint8_t *)rep, rl, 3000);
    heard[hl] = 0;
    rep[rl] = 0;
    left -= hl + rl;
    clip = left;
  }
  if (!ok || !audioClipBegin(rate)) {
    jobBusy = false;
    if (ok) drain(c, left);
    reply(c, ok ? 503 : 400, "text/plain", ok ? "busy\n" : "incomplete\n");
    return;
  }
  thinkUntil = (millis() + THINK_MAX_MS) | 1;
  uint8_t buf[512];
  uint32_t tu = millis();
  while (ok && left) {
    size_t want = left < sizeof(buf) ? left : sizeof(buf);
    ok = readExact(c, buf, want, 8000) && audioClipWrite(buf, want);
    left -= want;
  }
  if (!ok) {
    audioClipAbort();
    thinkUntil = 0;
    jobBusy = false;
    Serial.printf("[NET] /play incomplete or flash error\n");
    reply(c, 400, "text/plain", "incomplete\n");
    return;
  }
  lock();
  snprintf(lastHeard, sizeof(lastHeard), "%s", heard);
  snprintf(lastReply, sizeof(lastReply), "%s", rep);
  lastError[0] = 0;
  unlock();
  phase = PH_SPEAKING;
  thinkUntil = 0;
  if (!audioClipPlay()) {
    phase = PH_IDLE;
    jobBusy = false;
    failJob("clip play failed");
    reply(c, 500, "text/plain", "play failed\n");
    return;
  }
  job.type = JOB_PLAYWAIT;                                  // the worker keeps the slot until playback ends, then frees it
  xTaskNotifyGive(workerTask);
  Serial.printf("[NET] /play ok: %u ADPCM bytes @%u Hz (%.1f s) stored in %u ms, heap=%u\n", (unsigned)clip, (unsigned)rate, (float)clip * 2 / rate,
                (unsigned)(millis() - tu), (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
  reply(c, 200, "text/plain", "ok\n");
}

// GET /soul -> the active identity text. POST /soul -> save it (empty body = back to the compiled default); used from the next question.
void handleSoul(NetIo &c, bool post, long len) {
  if (!post) {
    char *copy = nullptr;
    const char *t = soulLoad(&copy);
    reply(c, 200, "text/plain; charset=utf-8", t);
    free(copy);
    return;
  }
  if (jobBusy) { drain(c, len > 0 ? (size_t)len : 0); reply(c, 503, "text/plain", "busy\n"); return; }
  if (len < 0 || len > (long)SOUL_MAX) { drain(c, len > 0 ? (size_t)len : 0); reply(c, 413, "text/plain", "soul must be at most 3500 bytes\n"); return; }
  char *b = (char *)malloc((size_t)len + 1);
  if (!b) { drain(c, (size_t)len); reply(c, 503, "text/plain", "no memory\n"); return; }
  if (len > 0 && !readExact(c, (uint8_t *)b, (size_t)len, 5000)) { free(b); reply(c, 400, "text/plain", "incomplete\n"); return; }
  b[len] = 0;
  size_t n = strlen(b);                                   // a NUL inside the text would cut it: treat as the end
  bool ok = soulSave(b, n);
  free(b);
  if (!ok) { reply(c, 500, "text/plain", "NVS write failed\n"); return; }
  Serial.printf("[NET] soul %s (%u bytes)\n", n ? "saved" : "reset to default", (unsigned)n);
  reply(c, 200, "text/plain", n ? "soul saved\n" : "soul reset to default\n");
}

SemaphoreHandle_t dispMx = nullptr;            // one request at a time across HTTP + USB serial (flash store, job slot, soul)

// The request router, shared by the HTTP server and the USB serial link.
void dispatch(bool post, const char *path, NetIo &c, long len) {
  if (!strcmp(path, "/info")) {
    char b[32];
    snprintf(b, sizeof(b), "max=%u\n", (unsigned)(44 + REC_MAX_SAMPLES * 2));
    reply(c, 200, "text/plain", b);
  } else if (!strcmp(path, "/ptt")) {
    if (c.isHttp()) lastPollMs = millis() | 1;
    char b[80];
    uint8_t li, di;
    uint32_t sq, dq;
    netPttSnapshot(&li, &sq, &di, &dq);
    snprintf(b, sizeof(b), "{\"listen\":%d,\"seq\":%u,\"deck\":%u,\"dseq\":%u}\n", (int)li, (unsigned)sq, (unsigned)di, (unsigned)dq);
    reply(c, 200, "application/json", b);
  } else if (!strcmp(path, "/status")) {
    sendStatus(c);
  } else if (post && !strcmp(path, "/start")) {
    if (jobBusy) { reply(c, 503, "text/plain", "busy\n"); return; }
    listenUntil = millis() + LISTEN_TIMEOUT_MS;
    audioBeep(BEEP_LISTEN);
    reply(c, 200, "text/plain", "ok\n");
  } else if (!strcmp(path, "/cancel")) {          // GET or POST: back to idle at once
    pttHeld = false;
    listenUntil = 0;
    reply(c, 200, "text/plain", "ok\n");
  } else if (post && !strcmp(path, "/audio")) {
    handleAudio(c, len);
  } else if (post && !strcmp(path, "/play")) {
    handlePlay(c, len);
  } else if (post && !strcmp(path, "/state")) {
    handleState(c, len);
  } else if (!strcmp(path, "/soul")) {
    handleSoul(c, post, len);
  } else if (post && !strcmp(path, "/say")) {
    Job j = {JOB_SAY, nullptr, 0, 0, ""};
    size_t n = len > 0 && len < (long)sizeof(j.text) ? (size_t)len : 0;
    if (!n || !readExact(c, (uint8_t *)j.text, n, 3000)) { reply(c, 400, "text/plain", "text 1..250 bytes\n"); return; }
    j.text[n] = 0;
    reply(c, queueJob(j) ? 200 : 503, "text/plain", "ok\n");
  } else {
    reply(c, 200, "text/plain", "deskbuddy\n");
  }
}

void handleClient(WiFiClient &c) {
  char line[200];
  if (!tcpReadLine(c, line, sizeof(line), 3000)) return;
  char method[8] = "", path[64] = "";
  sscanf(line, "%7s %63s", method, path);
  long len = 0;
  for (int i = 0; i < 30; i++) {
    char h[200];
    if (!tcpReadLine(c, h, sizeof(h), 3000)) return;
    if (h[0] == 0) break;
    if (strncasecmp(h, "content-length:", 15) == 0) len = atol(h + 15);
  }
  HttpIo io(c);
  netDispatch(strcmp(method, "POST") == 0, path, io, len);
}

void netMain(void *) {
  uint32_t downSince = millis(), lastKick = 0;
  bool wasUp = false;
  for (;;) {
    bool up = WiFi.status() == WL_CONNECTED;
    if (up && !wasUp) {
      wifiReason = 0;
      if (MDNS.begin(MDNS_NAME)) MDNS.addService("http", "tcp", 80);
      if (!serverUp) { server.begin(); serverUp = true; }
      Serial.printf("[NET] WiFi up: %s  http://%s.local/  rssi=%d heap=%u\n", WiFi.localIP().toString().c_str(), MDNS_NAME, WiFi.RSSI(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    }
    if (!up) {
      if (wasUp) downSince = millis();
      if (millis() - downSince > 30000 && millis() - lastKick > 30000) {   // auto-reconnect should handle it; this is the safety net
        lastKick = millis();
        Serial.println("[NET] WiFi still down, restarting connection");
        WiFi.disconnect();
        WiFi.begin(WIFI_SSID, WIFI_PASS);
      }
    }
    wasUp = up;
    if (listenUntil && (int32_t)(millis() - listenUntil) > 0) listenUntil = 0;
    if (pttHeld && (int32_t)(millis() - pttDeadline) > 0) { pttHeld = false; listenUntil = 0; }   // the PC never answered: give up
    if (up && serverUp) {
      WiFiClient c = server.accept();
      if (c) {
        c.setTimeout(5000);
        handleClient(c);
        delay(5);
        c.stop();
      }
    }
    vTaskDelay(pdMS_TO_TICKS(up ? 8 : 200));
  }
}

}  // namespace

void netBegin() {
  mx = xSemaphoreCreateMutex();
  dispMx = xSemaphoreCreateMutex();
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(MDNS_NAME);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) { wifiReason = info.wifi_sta_disconnected.reason; },
               ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  xTaskCreatePinnedToCore(workerMain, "ai", 8192, nullptr, 3, &workerTask, 0);
  xTaskCreatePinnedToCore(netMain, "net", 6144, nullptr, 2, &netTask, 0);
  Serial.printf("[NET] connecting to \"%s\" (keys: %d)\n", WIFI_SSID, geminiKeyCount());
}

bool netWifiUp() { return WiFi.status() == WL_CONNECTED; }
int netRssi() { return netWifiUp() ? WiFi.RSSI() : 0; }

BuddyState netState() {
  if (phase == PH_SPEAKING || audioSpeaking()) return BUDDY_SPEAKING;
  if (phase == PH_THINKING) return BUDDY_THINKING;
  if (thinkUntil && (int32_t)(millis() - thinkUntil) < 0) return BUDDY_THINKING;
  if (!netWifiUp() && !serialLinkUp()) return BUDDY_OFFLINE;
  if (listenUntil) return BUDDY_LISTENING;
  if (errorUntil && (int32_t)(millis() - errorUntil) < 0) return BUDDY_ERROR;
  return BUDDY_IDLE;
}

bool netPttBegin() {
  uint32_t now = millis();
  if (jobBusy || phase != PH_IDLE || (!netWifiUp() && !serialLinkUp()) || audioSpeaking() || (thinkUntil && (int32_t)(millis() - thinkUntil) < 0)) return false;
  if (!(lastPollMs && now - lastPollMs <= 3000) && !serialLinkUp()) return false;   // pc_mic.py is not running (polls /ptt every ~80 ms over WiFi, or heartbeats over USB)
  pttDeadline = now + PTT_MAX_MS;
  pttSeq = pttSeq + 1;
  listenUntil = now + LISTEN_TIMEOUT_MS;
  pttHeld = true;
  return true;
}

void netPttEnd() {                                              // cancel: the PC discards what it recorded (its poll sees listen=0 without an upload)
  if (!pttHeld) return;
  pttHeld = false;
  listenUntil = 0;
}

void netDeckEvent(uint8_t id) {
  portENTER_CRITICAL(&deckMux); deckId = id; deckSeq = deckSeq + 1; portEXIT_CRITICAL(&deckMux);
}
bool netPcConnected() {                                        // pc_mic.py is polling /ptt over WiFi, or its heartbeat arrives over USB
  uint32_t t = lastPollMs;
  return (t && (millis() - t) < 2000) || serialLinkUp();
}
bool netPttHeld() { return pttHeld; }                           // legacy name: true while the listening toggle is on
bool netPttActive() { return pttHeld; }

void netStatusText(char *wifiLine, int n1, char *aiLine, int n2) {
  if (wifiLine && n1 > 0) {
    if (netWifiUp()) snprintf(wifiLine, n1, "%s  %d dBm", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    else snprintf(wifiLine, n1, "%s", wifiReasonText(wifiReason));
  }
  if (aiLine && n2 > 0) {
    lock();
    if (lastError[0]) snprintf(aiLine, n2, "%s", lastError);
    else if (geminiKeyCount() == 0) snprintf(aiLine, n2, "no API key");
    else snprintf(aiLine, n2, "ready");
    unlock();
  }
}

void netLastTexts(char *heard, int n1, char *reply_, int n2) {
  lock();
  if (heard && n1 > 0) snprintf(heard, n1, "%s", lastHeard);
  if (reply_ && n2 > 0) snprintf(reply_, n2, "%s", lastReply);
  unlock();
}

void netSayText(const char *text) {
  Job j = {JOB_SAY, nullptr, 0, 0, ""};
  snprintf(j.text, sizeof(j.text), "%s", text);
  queueJob(j);
}

int voiceCount() { return VOICE_N; }
const char *voiceName(int i) { return VOICES[i < 0 ? 0 : i >= VOICE_N ? VOICE_N - 1 : i]; }
void netSetVoice(int i) { voiceIdx = i < 0 ? 0 : i >= VOICE_N ? VOICE_N - 1 : i; }
int netVoice() { return voiceIdx; }

void netDispatch(bool post, const char *path, NetIo &io, long bodyLen) {
  bool light = !strcmp(path, "/ptt") || !strcmp(path, "/info");      // never wait behind a running upload
  if (!light && !xSemaphoreTake(dispMx, pdMS_TO_TICKS(3000))) {
    if (bodyLen > 0) io.drain((size_t)bodyLen);
    io.reply(503, "text/plain", "busy\n");
    return;
  }
  dispatch(post, path, io, bodyLen);
  if (!light) xSemaphoreGive(dispMx);
}

void netPttSnapshot(uint8_t *listen, uint32_t *seq, uint8_t *deck, uint32_t *dseq) {
  portENTER_CRITICAL(&deckMux);
  *deck = deckId;
  *dseq = deckSeq;
  portEXIT_CRITICAL(&deckMux);
  *listen = pttHeld ? 1 : 0;
  *seq = pttSeq;
}
bool netJobBusy() { return jobBusy; }
