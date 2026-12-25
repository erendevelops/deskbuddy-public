#include "gemini.h"
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "audio.h"
#include "gemtext.h"
#include "secrets.h"
#include "soul.h"
#include "streamdec.h"

#ifndef GEMINI_API_KEY_2
#define GEMINI_API_KEY_2 ""
#endif
#ifndef GEMINI_API_KEY_3
#define GEMINI_API_KEY_3 ""
#endif

namespace {

constexpr int MAX_KEYS = 3;
constexpr int MAX_MODELS = 8;
constexpr int BRAIN_N = sizeof(GEM_BRAIN) / sizeof(GEM_BRAIN[0]);
constexpr int TTS_N = sizeof(GEM_TTS) / sizeof(GEM_TTS[0]);
static_assert(BRAIN_N <= MAX_MODELS && TTS_N <= MAX_MODELS, "raise MAX_MODELS");

constexpr uint32_t MIN_FREE_HEAP = 48000;     // 8-bit heap a TLS session needs (measured peak 48 KB: two 16 KB records + handshake)
constexpr uint32_t MIN_FREE_BLOCK = 20000;    // largest single allocation it needs
constexpr uint32_t CONNECT_TIMEOUT_MS = 10000;
constexpr uint32_t BRAIN_READ_TIMEOUT_MS = 25000;   // default when a model has no ttfb in gemtext.h
constexpr uint32_t TTS_READ_TIMEOUT_MS = 40000;
constexpr int MAX_ATTEMPTS = 6;
constexpr uint32_t STAGE_DEADLINE_MS = 80000;

const char *const KEYS[MAX_KEYS] = {GEMINI_API_KEY, GEMINI_API_KEY_2, GEMINI_API_KEY_3};

char lastErr[48] = "";
char lastModel[40] = "";
uint32_t skipUntil[2][MAX_MODELS][MAX_KEYS];

void memLog(const char *tag) {
  Serial.printf("[MEM] %-14s free8=%u largest=%u minEver=%u\n", tag, (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
}

// scratch (single worker task only)
char tailBuf[200], httpHead[300];
uint8_t ioBuf[1024];
HttpResp http;
JsonStream json;
BodyGen gen;
TtsSink sink;
char hist[2][200];

bool keyOk(int k) { return strlen(KEYS[k]) > 10 && strncmp(KEYS[k], "GEMINI_ANAHTARI", 15) != 0; }

void setErr(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void setErr(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(lastErr, sizeof(lastErr), fmt, ap);
  va_end(ap);
}

// Never let a key reach the log, whatever the server echoes.
void maskKeys(char *s) {
  for (int k = 0; k < MAX_KEYS; k++) {
    if (!keyOk(k)) continue;
    size_t kl = strlen(KEYS[k]);
    for (char *p = s; (p = strstr(p, KEYS[k])) != nullptr;) { memset(p, '*', kl); p += kl; }
  }
}

void logFail(const char *stage, const char *model, int key, int code, const char *body) {
  char b[330];
  snprintf(b, sizeof(b), "%s", body ? body : "");
  maskKeys(b);
  for (char *p = b; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
  Serial.printf("[AI] %s model=%s key#%d http=%d heap=%u/%u body=%.300s\n", stage, model, key + 1, code,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), b);
}

void humanError(int code, const char *msg) {
  switch (code) {
    case 400: setErr("400 bad request"); break;
    case 401: case 403: setErr("%d key rejected", code); break;
    case 404: setErr("404 model missing"); break;
    case 429: setErr("429 rate limit"); break;
    case 500: case 502: case 503: case 504: setErr("%d server busy", code); break;
    case -1: setErr("no WiFi"); break;
    case -2: setErr("heap %uk", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_8BIT) / 1000)); break;
    case -3: setErr("TLS connect failed"); break;
    case -4: setErr("send failed"); break;
    case -5: setErr("no answer (timeout)"); break;
    case -6: setErr("reply cut off"); break;
    case -7: setErr("no speech in reply"); break;
    default: setErr("http %d", code); break;
  }
  (void)msg;
}

// Speech: base64 -> PCM 24 kHz -> 12 kHz IMA ADPCM goes through a small staging chunk into the flash clip store (audio.h). Nothing is
// played before the whole clip is stored, so a slow download can never starve the speaker.
struct SinkCtx {
  bool mimeSet;
  bool opened;         // clip store open
  bool failed;         // no store possible
} sinkCtx;
uint8_t stage[256];
volatile bool abortRead;                      // the clip is full: stop downloading

bool clipFlush(void *, const uint8_t *p, size_t n) {
  if (audioClipWrite(p, n)) return true;
  abortRead = true;
  return false;
}

void ttsData(void *, const uint8_t *p, size_t n) {
  if (!sinkCtx.opened && !sinkCtx.failed) {
    memLog("speech-start");
    if (audioClipBegin(GEM_PLAY_RATE)) {
      sinkCtx.opened = true;
      sink.begin(stage, sizeof(stage), GEM_PLAY_RATE);
      sink.adpcm = true;
      sink.flush = clipFlush;
    } else {
      sinkCtx.failed = true;
    }
    Serial.printf("[MEM] speech clip store %s\n", sinkCtx.opened ? "open" : "FAILED");
  }
  if (!sinkCtx.opened) return;
  if (!sinkCtx.mimeSet) { sink.setMime(json.mime); sinkCtx.mimeSet = true; }
  sink.feed(p, n);
}
void httpBody(void *, const uint8_t *p, size_t n) { json.feed(p, n); }

// One HTTPS POST. gen holds the body. Returns the HTTP status, or a negative code (see humanError).
int doRequest(const char *model, const char *key, uint32_t readTimeout) {
  if (WiFi.status() != WL_CONNECTED) return -1;
  memLog("request");
  uint32_t freeH = heap_caps_get_free_size(MALLOC_CAP_8BIT), blk = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  Serial.printf("[AI] request model=%s heap=%u maxblock=%u body=%u\n", model, (unsigned)freeH, (unsigned)blk, (unsigned)gen.total());
  int result;
  {
    WiFiClientSecure c;
    if (freeH < MIN_FREE_HEAP || blk < MIN_FREE_BLOCK) {
      result = -2;
    } else {
      memLog("pre-connect");
      c.setInsecure();
      c.setTimeout(15000);
      if (!c.connect(GEM_HOST, 443, CONNECT_TIMEOUT_MS)) {
        char e[100] = "";
        c.lastError(e, sizeof(e));
        Serial.printf("[AI] connect failed: %s heap=%u/%u\n", e, (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        result = -3;
      } else {
        memLog("tls-up");
        Serial.printf("[AI] TLS up, stackHWM=%u\n", (unsigned)uxTaskGetStackHighWaterMark(nullptr));
        size_t hl = buildHttpHead(httpHead, sizeof(httpHead), GEM_HOST, model, key, gen.total());
        bool ok = hl != (size_t)-1;
        size_t off = 0;
        while (ok && off < hl) {
          int w = c.write((const uint8_t *)httpHead + off, hl - off);
          if (w <= 0) ok = false; else off += (size_t)w;
        }
        memset(httpHead, 0, sizeof(httpHead));                  // the key lives only on the wire
        size_t k;
        while (ok && (k = gen.next(ioBuf, sizeof(ioBuf))) > 0) {
          size_t o = 0;
          while (o < k) {
            int w = c.write(ioBuf + o, k - o);
            if (w <= 0) { ok = false; break; }
            o += (size_t)w;
          }
        }
        if (!ok) {
          result = -4;
        } else {
          uint32_t last = millis();
          result = 0;
          for (;;) {
            int a = c.available();
            if (a > 0) {
              int r = c.read(ioBuf, a > (int)sizeof(ioBuf) ? sizeof(ioBuf) : a);
              if (r > 0) { http.feed(ioBuf, (size_t)r, httpBody, nullptr); last = millis(); }
            } else {
              if (!c.connected()) break;
              if (millis() - last > readTimeout) { result = -5; break; }
              delay(2);
            }
            if (http.bodyComplete || (http.status == 200 && json.complete) || abortRead) break;
          }
          if (result == 0) result = http.status > 0 ? http.status : -5;
          if (result == 200 && !json.complete) result = -6;
        }
        c.stop();
      }
    }
  }
  return result;
}

bool usable(uint32_t until) { return until == 0 || (int32_t)(millis() - until) >= 0; }

void markFailed(uint32_t *until, int code) {
  uint32_t ms = code == 429 ? 600000UL :   // 429: quota spent -> rest this model+key 10 min (retrying it only burns calls)
                                      (code >= 500 || code == -5) ? 45000UL : (code == -1 || code == -2 || code == -3 || code == -4) ? 0 : 600000UL;
  if (ms == 0) { *until = 0; return; }
  *until = millis() + ms;
  if (*until == 0) *until = 1;
}

void resetParsers() {
  http = HttpResp();
  json = JsonStream();
}

void rememberTurn(const GemBrainResult &r) {
  memcpy(hist[0], hist[1], sizeof(hist[0]));
  snprintf(hist[1], sizeof(hist[1]), "Kullanici: %.70s\nEjderha: %.100s", r.heard, r.reply);
}

}  // namespace

const char *geminiLastError() { return lastErr; }
const char *geminiLastModel() { return lastModel; }
int geminiKeyCount() { int n = 0; for (int k = 0; k < MAX_KEYS; k++) if (keyOk(k)) n++; return n; }

static bool brainLoop(const char *headBuf, size_t hl, const uint8_t *rec, size_t samples, uint32_t rate, GemBrainResult &out) {
  uint32_t t0 = millis();
  int attempts = 0;
  for (int pass = 0; pass < 2; pass++) {
    for (int m = 0; m < BRAIN_N; m++) {
      for (int k = 0; k < MAX_KEYS; k++) {
        if (!keyOk(k)) continue;
        bool u = usable(skipUntil[0][m][k]);
        if ((pass == 0) != u) continue;                      // pass 0: usable ones, pass 1: the ones in cool-down
        if (attempts >= MAX_ATTEMPTS || millis() - t0 > STAGE_DEADLINE_MS) return false;
        attempts++;
        size_t tl = buildBrainTail(tailBuf, sizeof(tailBuf), GEM_BRAIN[m].think, GEM_MAX_OUT_TOKENS);
        gen = BodyGen();
        gen.head = headBuf; gen.headLen = hl; gen.tail = tailBuf; gen.tailLen = tl;
        gen.mulaw = rec; gen.adpcm = true; gen.samples = samples; gen.rate = rate;
        resetParsers();
        uint32_t ts = millis();
        int code = doRequest(GEM_BRAIN[m].name, KEYS[k], GEM_BRAIN[m].ttfb ? (uint32_t)GEM_BRAIN[m].ttfb : BRAIN_READ_TIMEOUT_MS);
        if (code == 200 && json.textLen > 0 && parseBrainReply(json.text, out.heard, sizeof(out.heard), out.reply, sizeof(out.reply), GEM_REPLY_MAX, GEM_NOT_HEARD)) {
          snprintf(lastModel, sizeof(lastModel), "%s", GEM_BRAIN[m].name);
          skipUntil[0][m][k] = 0;
          lastErr[0] = 0;
          Serial.printf("[AI] brain ok model=%s key#%d %u ms heard=\"%s\" reply=\"%s\"\n", GEM_BRAIN[m].name, k + 1, (unsigned)(millis() - ts), out.heard, out.reply);
          rememberTurn(out);
          return true;
        }
        if (code == 200) code = -7;
        logFail("brain", GEM_BRAIN[m].name, k, code, code > 0 ? http.bodyHead : "");
        humanError(code, json.errMsg);
        if (code == -1) return false;                        // no WiFi: other models will not help
        markFailed(&skipUntil[0][m][k], code);
      }
    }
  }
  return false;
}

bool geminiBrain(const uint8_t *rec, size_t samples, uint32_t rate, GemBrainResult &out) {
  if (!geminiKeyCount()) { setErr("no API key"); return false; }
  // The system instruction = soul + answer rules + the last two turns (a few KB): built in exactly sized heap blocks that live only for this call.
  char histAll[420];
  snprintf(histAll, sizeof(histAll), "%s%s%s", hist[0], hist[0][0] && hist[1][0] ? "\n" : "", hist[1]);
  char *soulCopy = nullptr;
  const char *soul = soulLoad(&soulCopy);
  if (!soul[0]) soul = GEM_PERSONA;
  size_t sysCap = strlen(soul) + strlen(GEM_RULES) + strlen(GEM_HIST_PRE) + strlen(histAll) + 16;
  char *sys = (char *)malloc(sysCap);
  size_t sl = sys ? composeSystemText(sys, sysCap, soul, GEM_RULES, GEM_HIST_PRE, histAll) : (size_t)-1;
  free(soulCopy);
  char *headBuf = nullptr;
  size_t hl = (size_t)-1;
  if (sl != (size_t)-1) {
    size_t headCap = jsonEscapedLen(sys) + jsonEscapedLen(GEM_USER_LINE) + 160;
    headBuf = (char *)malloc(headCap);
    if (headBuf) hl = buildBrainHead(headBuf, headCap, sys, GEM_USER_LINE);
  }
  free(sys);
  if (hl == (size_t)-1) { setErr(headBuf ? "prompt too long" : "no memory"); free(headBuf); return false; }
  bool res = brainLoop(headBuf, hl, rec, samples, rate, out);
  free(headBuf);
  return res;
}

size_t geminiSpeak(const char *text, const char *voice) {
  if (!geminiKeyCount()) { setErr("no API key"); return 0; }
  uint32_t t0 = millis();
  int attempts = 0;
  static char plain[280], withPrefix[1], body[800];
  snprintf(plain, sizeof(plain), "%s", text);
  withPrefix[0] = 0;
  for (int pass = 0; pass < 2; pass++) {
    for (int m = 0; m < TTS_N; m++) {
      for (int k = 0; k < MAX_KEYS; k++) {
        if (!keyOk(k)) continue;
        bool u = usable(skipUntil[1][m][k]);
        if ((pass == 0) != u) continue;
        if (attempts >= MAX_ATTEMPTS || millis() - t0 > STAGE_DEADLINE_MS) return 0;
        attempts++;
        size_t bl = buildTtsBody(body, sizeof(body), GEM_TTS[m].think ? withPrefix : plain, voice);
        if (bl == (size_t)-1) { setErr("text too long"); return 0; }
        gen = BodyGen();
        gen.head = body; gen.headLen = bl;
        resetParsers();
        sinkCtx = SinkCtx();
        abortRead = false;
        json.dataSink = ttsData;
        uint32_t ts = millis();
        {                                                       // never spend an API call when the speech store is busy
          uint32_t w0 = millis();
          while (!audioClipReady() && millis() - w0 < 4000) vTaskDelay(pdMS_TO_TICKS(50));
          if (!audioClipReady()) { setErr("speaker busy"); Serial.println("[AI] tts skipped: speech store busy"); return 0; }
        }
        int code = doRequest(GEM_TTS[m].name, KEYS[k], TTS_READ_TIMEOUT_MS);
        size_t total = 0;
        if (sinkCtx.opened) {                                   // flush the staged rest into the clip store
          sink.finish();
          if (sink.n && !audioClipWrite(stage, sink.n)) sink.truncated = true;
          total = sink.total + sink.n;
        }
        // enough audio arrived (a late failure after that, e.g. cut off, is not retried: the clip is played as it is)
        if (total > GEM_PLAY_RATE / 4 && (code == 200 || code == -5 || code == -6 || abortRead)) {
          if (!audioClipPlay()) { setErr("clip play failed"); return 0; }
          snprintf(lastModel, sizeof(lastModel), "%s", GEM_TTS[m].name);
          skipUntil[1][m][k] = 0;
          Serial.printf("[AI] tts ok model=%s key#%d %u ms %u bytes ADPCM @%u Hz in=%u Hz%s\n", GEM_TTS[m].name, k + 1, (unsigned)(millis() - ts),
                        (unsigned)total, (unsigned)GEM_PLAY_RATE, (unsigned)sink.inRate, sink.truncated ? " (cut, fade-out)" : "");
          return total;
        }
        audioClipAbort();
        if (sinkCtx.failed) { setErr("speech store failed"); logFail("tts", GEM_TTS[m].name, k, -2, ""); return 0; }   // local problem: retrying other models only burns quota
        if (code == 200) code = -7;
        if (abortRead) code = -7;
        logFail("tts", GEM_TTS[m].name, k, code, code > 0 ? http.bodyHead : "");
        humanError(code, json.errMsg);
        if (code == -1) return 0;
        markFailed(&skipUntil[1][m][k], code);
      }
    }
  }
  return 0;
}
