#include "serial_link.h"
#include <Arduino.h>
#include <WiFi.h>
#include "net.h"
#include "serial_proto.h"

namespace {

constexpr uint32_t PC_ALIVE_MS = 3000;       // PC frames seen within this: the link counts as up (PC sends T_PC_HELLO every 1 s)
constexpr uint32_t HELLO_MS = 1000;

sp::Parser parser;
volatile uint32_t lastPcMs = 0;              // millis()|1 of the last valid PC frame
uint32_t lastHelloMs = 0;
uint8_t txBuf[sp::MAX_FRAME];                // only the link task builds frames, so one static buffer is enough
uint8_t sentListen = 0;
uint32_t sentSeq = 0, sentDseq = 0;
bool evInit = false;

// One Serial.write per frame: HardwareSerial::write(buf, n) holds the UART lock for the whole call, so a log line from another
// task (a single write per printf) can land before or after a frame, never inside it.
void sendFrame(uint8_t type, const uint8_t *payload, size_t len) {
  size_t n = sp::encode(type, payload, len, txBuf);
  if (n) Serial.write(txBuf, n);
}

void le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

void sendHello() {
  uint8_t li, di;
  uint32_t sq, dq;
  netPttSnapshot(&li, &sq, &di, &dq);
  uint8_t b[22];
  b[0] = sp::PROTO;
  b[1] = (uint8_t)netState();
  b[2] = li;
  le32(b + 3, sq);
  b[7] = di;
  le32(b + 8, dq);
  le32(b + 12, millis() / 1000);
  IPAddress ip = WiFi.status() == WL_CONNECTED ? WiFi.localIP() : IPAddress(0, 0, 0, 0);
  b[16] = ip[0]; b[17] = ip[1]; b[18] = ip[2]; b[19] = ip[3];
  b[20] = (uint8_t)(int8_t)netRssi();
  b[21] = (netJobBusy() ? sp::HFLAG_JOB_BUSY : 0) | (netWifiUp() ? sp::HFLAG_WIFI_UP : 0);
  sendFrame(sp::T_HELLO, b, sizeof(b));
  lastHelloMs = millis();
}

// Pushed events: sent the moment the UI changes the state (the task polls the flags every ~2 ms).
void pumpEvents() {
  if (!lastPcMs || millis() - lastPcMs > PC_ALIVE_MS) { evInit = false; return; }
  uint8_t li, di;
  uint32_t sq, dq;
  netPttSnapshot(&li, &sq, &di, &dq);
  if (!evInit) { sentListen = li; sentSeq = sq; sentDseq = dq; evInit = true; return; }   // the hello carries the current values
  if (li != sentListen || sq != sentSeq) {
    uint8_t b[5] = {li};
    le32(b + 1, sq);
    sendFrame(sp::T_EVT_PTT, b, sizeof(b));
    sentListen = li;
    sentSeq = sq;
  }
  if (dq != sentDseq) {
    uint8_t b[5] = {di};
    le32(b + 1, dq);
    sendFrame(sp::T_EVT_DECK, b, sizeof(b));
    sentDseq = dq;
  }
  if (millis() - lastHelloMs >= HELLO_MS) sendHello();
}

// Reads from the UART into the parser until a frame is complete or timeoutMs passes. The payload pointer is valid until the next call.
bool readFrame(uint8_t &type, const uint8_t *&pl, size_t &len, uint32_t timeoutMs) {
  uint32_t t0 = millis();
  for (;;) {
    if (parser.next(type, pl, len)) {
      lastPcMs = millis() | 1;
      return true;
    }
    size_t sp_ = parser.space();
    int a = Serial.available();
    if (a > 0 && sp_) {
      int r = Serial.readBytes(parser.writePtr(), (size_t)a < sp_ ? (size_t)a : sp_);
      if (r > 0) { parser.commit((size_t)r); continue; }
    }
    if (millis() - t0 >= timeoutMs) return false;
    pumpEvents();
    vTaskDelay(1);
  }
}

// One request: body arrives in T_DATA frames (stop-and-wait: ACKed after the handler has consumed them), the reply goes back as T_RESP.
class SerIo : public NetIo {
 public:
  SerIo(uint8_t id, uint32_t total) : id_(id), total_(total) {}
  bool readExact(uint8_t *p, size_t n, uint32_t timeoutMs) override {
    while (n) {
      if (!curLeft_ && !fill(timeoutMs)) return false;
      size_t k = n < curLeft_ ? n : curLeft_;
      memcpy(p, cur_, k);
      p += k; cur_ += k; curLeft_ -= k; n -= k;
    }
    return true;
  }
  void drain(size_t) override { /* the PC stops sending once it sees our reply; stray T_DATA frames are ignored by the main loop */ }
  void reply(int code, const char *, const char *body) override {
    if (replied_) return;
    replied_ = true;
    size_t n = strlen(body), off = 0;
    uint8_t b[4 + sp::DATA_CHUNK];
    do {
      size_t k = n - off > sp::DATA_CHUNK ? sp::DATA_CHUNK : n - off;
      b[0] = id_;
      b[1] = (uint8_t)code;
      b[2] = (uint8_t)(code >> 8);
      b[3] = (off + k >= n) ? 1 : 0;
      memcpy(b + 4, body + off, k);
      sendFrame(sp::T_RESP, b, 4 + k);
      off += k;
    } while (off < n);
  }
  bool replied() const { return replied_; }

 private:
  bool fill(uint32_t timeoutMs) {
    if (pendingAck_) {                                          // the previous chunk is fully consumed: let the PC send one more
      uint8_t b[5] = {id_};
      le32(b + 1, got_);
      sendFrame(sp::T_ACK, b, sizeof(b));
      pendingAck_ = false;
    }
    if (got_ >= total_) return false;
    uint32_t t0 = millis();
    for (;;) {
      uint32_t left = timeoutMs > millis() - t0 ? timeoutMs - (millis() - t0) : 0;
      uint8_t type;
      const uint8_t *pl;
      size_t len;
      if (!readFrame(type, pl, len, left)) return false;
      if (type == sp::T_PC_HELLO) { sendHello(); continue; }
      if (type == sp::T_DATA && len > 5 && pl[0] == id_) {
        uint32_t off = rd32(pl + 1);
        if (off != got_) continue;                               // a resent copy of a chunk we already consumed: ignore (its ACK is on the way)
        cur_ = pl + 5;
        curLeft_ = len - 5;
        got_ += (uint32_t)curLeft_;
        pendingAck_ = true;
        return true;
      }
    }
  }
  uint8_t id_;
  uint32_t total_, got_ = 0;
  const uint8_t *cur_ = nullptr;
  size_t curLeft_ = 0;
  bool pendingAck_ = false, replied_ = false;
};

void handleReq(const uint8_t *pl, size_t len) {
  if (len < 7) return;
  uint8_t id = pl[0];
  static uint8_t lastId = 0;
  static uint32_t lastEndMs = 0;
  if (id == lastId && lastEndMs && millis() - lastEndMs < 3000) return;   // the PC repeats a REQ whose first copy we never saw or never answered: ids cycle 1..255, so a repeat within seconds is a copy
  bool post = pl[1] == 'P';
  uint32_t total = rd32(pl + 2);
  char path[64];
  size_t pn = len - 6 < sizeof(path) - 1 ? len - 6 : sizeof(path) - 1;
  memcpy(path, pl + 6, pn);
  path[pn] = 0;
  SerIo io(id, total);                                          // the payload pointer dies with the next readFrame; path and fields are copied above
  netDispatch(post, path, io, (long)total);
  if (!io.replied()) io.reply(500, "text/plain", "no reply\n");
  lastId = id;
  lastEndMs = millis() | 1;
}

void linkMain(void *) {
  for (;;) {
    uint8_t type;
    const uint8_t *pl;
    size_t len;
    while (readFrame(type, pl, len, 0)) {
      if (type == sp::T_PC_HELLO) sendHello();
      else if (type == sp::T_REQ) handleReq(pl, len);
      // T_DATA / T_ACK for a request that is already finished: dropped
    }
    pumpEvents();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

}  // namespace

bool serialLinkUp() {
  uint32_t t = lastPcMs;
  return t && (millis() - t) < PC_ALIVE_MS;
}

void serialLinkBegin() {
  xTaskCreatePinnedToCore(linkMain, "usblink", 6144, nullptr, 2, nullptr, 0);
}
