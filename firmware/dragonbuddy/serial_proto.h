// USB serial link wire format (no Arduino dependencies: also compiled by the host tests, firmware/hosttest/serial_tests.cpp).
//
//   frame = 0x00 0xA5 | type u8 | len u16 LE (<= SP_MAX_PAYLOAD) | payload | crc16 u16 LE
//   crc16 = CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over type, len and payload.
// Bytes outside frames are the firmware's normal human-readable log text. The parser hands them to a callback and resyncs
// after any damage by scanning for the next 0x00 0xA5 that starts a frame with a valid CRC (starting one byte after the old 0x00).
// pc/serial_link.py implements the same format (shared test vectors in both test files).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace sp {

constexpr size_t MAX_PAYLOAD = 2048;
constexpr size_t OVERHEAD = 7;                       // magic 2 + type 1 + len 2 + crc 2
constexpr size_t MAX_FRAME = MAX_PAYLOAD + OVERHEAD;

enum : uint8_t {
  T_HELLO = 0x01,      // dev -> PC, every 1 s (and at once after a PC_HELLO): u8 proto, u8 state, u8 listen, u32 seq, u8 deck, u32 dseq, u32 uptime_s, u8[4] ip, i8 rssi, u8 flags
  T_EVT_PTT = 0x02,    // dev -> PC: u8 listen, u32 seq                (pushed when the listening toggle changes)
  T_EVT_DECK = 0x03,   // dev -> PC: u8 id, u32 dseq                   (pushed per deck tap)
  T_PC_HELLO = 0x04,   // PC -> dev, every 1 s while the PC uses the link: u8 proto
  T_REQ = 0x10,        // PC -> dev: u8 id, u8 method ('G'|'P'), u32 bodyLen, path (ASCII, no NUL)   == the HTTP request line + Content-Length
  T_DATA = 0x11,       // PC -> dev: u8 id, u32 offset, bytes (<= DATA_CHUNK)                         == the HTTP body, in order
  T_ACK = 0x12,        // dev -> PC: u8 id, u32 next offset: everything before it is consumed, the PC may send the next chunk
  T_RESP = 0x13        // dev -> PC: u8 id, u16 code, u8 last, bytes  (body may span several RESP frames)
};
constexpr uint8_t PROTO = 1;
constexpr size_t DATA_CHUNK = 1024;                  // payload bytes per T_DATA / T_RESP frame (a T_DATA may carry up to MAX_PAYLOAD - 5)
// Upload flow control: the PC sends chunk n+W only after the ACK of chunk n (ACK = the handler consumed it). W = 1 (stop-and-wait) while
// the handler erases flash (~45 ms per sector, the UART RX interrupt is not IRAM-safe: bytes arriving then overflow the 128 B FIFO),
// W = 4 for POST /play, whose flash region was pre-erased in the background (POST /state thinking) so only ~1 ms page programs remain.
// A chunk or ACK lost = the PC goes back to the last ACKed offset; the dragon drops chunks that are not exactly the next offset.
constexpr uint8_t HFLAG_JOB_BUSY = 1, HFLAG_WIFI_UP = 2;

inline uint16_t crc16(const uint8_t *p, size_t n, uint16_t crc = 0xFFFF) {
  while (n--) {
    crc ^= (uint16_t)(*p++) << 8;
    for (int i = 0; i < 8; i++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
  }
  return crc;
}

// Writes one frame into out (needs len + OVERHEAD bytes); returns its size, 0 when the payload is too big.
inline size_t encode(uint8_t type, const uint8_t *payload, size_t len, uint8_t *out) {
  if (len > MAX_PAYLOAD) return 0;
  out[0] = 0x00;
  out[1] = 0xA5;
  out[2] = type;
  out[3] = (uint8_t)(len & 0xFF);
  out[4] = (uint8_t)(len >> 8);
  if (len) memcpy(out + 5, payload, len);
  uint16_t c = crc16(out + 2, 3 + len);
  out[5 + len] = (uint8_t)(c & 0xFF);
  out[6 + len] = (uint8_t)(c >> 8);
  return len + OVERHEAD;
}

typedef void (*TextFn)(void *ctx, const uint8_t *p, size_t n);

// Feed it bytes (write into space()/commit(), or push()); call next() until it returns false.
class Parser {
 public:
  Parser(TextFn text = nullptr, void *ctx = nullptr) : text_(text), ctx_(ctx) {}

  uint8_t *writePtr() { return buf_ + n_; }
  size_t space() const { return sizeof(buf_) - n_; }
  void commit(size_t k) { n_ += k; }
  size_t push(const uint8_t *p, size_t k) {
    if (k > space()) k = space();
    memcpy(buf_ + n_, p, k);
    n_ += k;
    return k;
  }

  // The payload pointer stays valid until the next call of next() / push() / commit().
  bool next(uint8_t &type, const uint8_t *&payload, size_t &len) {
    if (consume_) { drop(consume_); consume_ = 0; }
    for (;;) {
      size_t i = 0;
      while (i < n_ && buf_[i] != 0x00) i++;
      if (i) { emitText(buf_, i); drop(i); }
      if (n_ < 2) return false;
      if (buf_[1] != 0xA5) { emitText(buf_, 1); drop(1); continue; }     // a lone 0x00 in the log text
      if (n_ < 5) return false;
      size_t l = (size_t)buf_[3] | ((size_t)buf_[4] << 8);
      if (l > MAX_PAYLOAD) { bad_++; drop(1); continue; }
      if (n_ < l + OVERHEAD) return false;
      uint16_t c = crc16(buf_ + 2, 3 + l);
      if (c != (uint16_t)(buf_[5 + l] | (buf_[6 + l] << 8))) { bad_++; drop(1); continue; }   // resync one byte after the 0x00
      type = buf_[2];
      payload = buf_ + 5;
      len = l;
      consume_ = l + OVERHEAD;
      return true;
    }
  }
  uint32_t badFrames() const { return bad_; }

 private:
  void emitText(const uint8_t *p, size_t k) { if (text_ && k) text_(ctx_, p, k); }
  void drop(size_t k) {
    if (k > n_) k = n_;
    memmove(buf_, buf_ + k, n_ - k);
    n_ -= k;
  }
  uint8_t buf_[MAX_FRAME + 128];
  size_t n_ = 0, consume_ = 0;
  uint32_t bad_ = 0;
  TextFn text_;
  void *ctx_;
};

}  // namespace sp
