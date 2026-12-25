#include "streamdec.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- base64
static const char B64T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t B64Enc::feed(const uint8_t *in, size_t n, char *out) {
  size_t o = 0;
  for (size_t i = 0; i < n; i++) {
    carry[nc++] = in[i];
    if (nc == 3) {
      uint32_t v = ((uint32_t)carry[0] << 16) | ((uint32_t)carry[1] << 8) | carry[2];
      out[o++] = B64T[(v >> 18) & 63];
      out[o++] = B64T[(v >> 12) & 63];
      out[o++] = B64T[(v >> 6) & 63];
      out[o++] = B64T[v & 63];
      nc = 0;
    }
  }
  return o;
}

size_t B64Enc::finish(char *out) {
  if (nc == 0) return 0;
  uint32_t v = (uint32_t)carry[0] << 16;
  if (nc == 2) v |= (uint32_t)carry[1] << 8;
  out[0] = B64T[(v >> 18) & 63];
  out[1] = B64T[(v >> 12) & 63];
  out[2] = (nc == 2) ? B64T[(v >> 6) & 63] : '=';
  out[3] = '=';
  nc = 0;
  return 4;
}

size_t B64Dec::feed(const char *in, size_t n, uint8_t *out) {
  size_t o = 0;
  for (size_t i = 0; i < n && !done; i++) {
    char c = in[i];
    int v;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
    else if (c >= '0' && c <= '9') v = c - '0' + 52;
    else if (c == '+' || c == '-') v = 62;
    else if (c == '/' || c == '_') v = 63;
    else if (c == '=') { done = true; break; }
    else continue;
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out[o++] = (uint8_t)((acc >> bits) & 0xFF);
    }
  }
  return o;
}

// ---------------------------------------------------------------- mu-law
uint8_t mulawEnc(int16_t pcm) {
  // Same algorithm as CPython's audioop.lin2ulaw (14 bit, bias 33), so the host test can compare byte for byte.
  static const int segEnd[8] = {0x3F, 0x7F, 0xFF, 0x1FF, 0x3FF, 0x7FF, 0xFFF, 0x1FFF};
  int v = pcm >> 2;
  int mask;
  if (v < 0) { v = -v; mask = 0x7F; } else mask = 0xFF;
  if (v > 8159) v = 8159;
  v += 0x84 >> 2;
  int seg = 0;
  while (seg < 8 && v > segEnd[seg]) seg++;
  if (seg >= 8) return (uint8_t)(0x7F ^ mask);
  return (uint8_t)(((seg << 4) | ((v >> (seg + 1)) & 0xF)) ^ mask);
}

int16_t mulawDec(uint8_t u) {
  u = (uint8_t)~u;
  int t = ((u & 0x0F) << 3) + 0x84;
  t <<= (u & 0x70) >> 4;
  return (int16_t)((u & 0x80) ? (0x84 - t) : (t - 0x84));
}

// ---------------------------------------------------------------- IMA ADPCM
static const int16_t IMA_STEP[89] = {
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130,
  143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282,
  1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630,
  9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int8_t IMA_IDX[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

static void imaApply(ImaState &st, uint8_t code, int vpdiff) {
  st.pred += (code & 8) ? -vpdiff : vpdiff;
  if (st.pred > 32767) st.pred = 32767;
  if (st.pred < -32768) st.pred = -32768;
  st.idx += IMA_IDX[code];
  if (st.idx < 0) st.idx = 0;
  if (st.idx > 88) st.idx = 88;
}

uint8_t imaEncode(ImaState &st, int16_t sample) {
  int diff = (int)sample - st.pred;
  uint8_t code = 0;
  if (diff < 0) { code = 8; diff = -diff; }
  int step = IMA_STEP[st.idx], vp = step >> 3;
  if (diff >= step) { code |= 4; diff -= step; vp += step; }
  step >>= 1;
  if (diff >= step) { code |= 2; diff -= step; vp += step; }
  step >>= 1;
  if (diff >= step) { code |= 1; vp += step; }
  imaApply(st, code, vp);
  return code;
}

int16_t imaDecode(ImaState &st, uint8_t code) {
  int step = IMA_STEP[st.idx], vp = step >> 3;
  if (code & 4) vp += step;
  if (code & 2) vp += step >> 1;
  if (code & 1) vp += step >> 2;
  imaApply(st, code, vp);
  return (int16_t)st.pred;
}

// ---------------------------------------------------------------- HTTP response
HttpResp::HttpResp()
    : status(0), chunked(false), contentLen(-1), headersDone(false), bodyComplete(false), bodyTotal(0),
      bodyHeadLen(0), phase(P_HDR), left(0), ll(0) {
  bodyHead[0] = 0;
  line[0] = 0;
}

static bool startsWithNoCase(const char *s, const char *prefix) {
  for (; *prefix; s++, prefix++) {
    char a = *s, b = *prefix;
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (a != b) return false;
  }
  return true;
}

static bool containsNoCase(const char *s, const char *needle) {
  size_t nl = strlen(needle);
  for (; *s; s++)
    if (startsWithNoCase(s, needle)) return true;
  (void)nl;
  return false;
}

void HttpResp::feed(const uint8_t *p, size_t n, ByteSink sink, void *ctx) {
  size_t i = 0;
  while (i < n) {
    switch (phase) {
      case P_HDR: {
        uint8_t c = p[i++];
        if (c == '\n') {
          line[ll] = 0;
          if (ll > 0 && line[ll - 1] == '\r') line[--ll] = 0;
          if (status == 0) {
            // "HTTP/1.1 200 OK"
            const char *sp = strchr(line, ' ');
            status = sp ? (int)strtol(sp + 1, nullptr, 10) : -1;
            if (status == 0) status = -1;
          } else if (ll == 0) {
            if (status >= 100 && status < 200) {   // 1xx: wait for the real response
              status = 0;
            } else {
              headersDone = true;
              if (chunked) phase = P_CSIZE;
              else if (contentLen == 0) { phase = P_DONE; bodyComplete = true; }
              else { phase = P_PLAIN; left = contentLen; }
            }
          } else if (startsWithNoCase(line, "transfer-encoding:")) {
            if (containsNoCase(line, "chunked")) chunked = true;
          } else if (startsWithNoCase(line, "content-length:")) {
            contentLen = strtol(line + 15, nullptr, 10);
          }
          ll = 0;
        } else if (ll < (int)sizeof(line) - 1) {
          line[ll++] = (char)c;
        }
        break;
      }
      case P_PLAIN: case P_CDATA: {
        size_t take = n - i;
        if (left >= 0 && (long)take > left && (phase == P_CDATA || contentLen >= 0)) take = (size_t)left;
        if (take) {
          for (size_t k = 0; k < take && bodyHeadLen < (int)sizeof(bodyHead) - 1; k++) bodyHead[bodyHeadLen++] = (char)p[i + k];
          bodyHead[bodyHeadLen] = 0;
          if (sink) sink(ctx, p + i, take);
          bodyTotal += (long)take;
          i += take;
          if (phase == P_CDATA || contentLen >= 0) left -= (long)take;
        }
        if ((phase == P_CDATA || contentLen >= 0) && left == 0) {
          if (phase == P_CDATA) { phase = P_CCRLF; }
          else { phase = P_DONE; bodyComplete = true; }
        }
        break;
      }
      case P_CSIZE: {
        uint8_t c = p[i++];
        if (c == '\n') {
          line[ll] = 0;
          long sz = strtol(line, nullptr, 16);   // stops at ';' or '\r'
          ll = 0;
          if (sz <= 0) phase = P_TRAILER;
          else { left = sz; phase = P_CDATA; }
        } else if (ll < (int)sizeof(line) - 1) {
          line[ll++] = (char)c;
        }
        break;
      }
      case P_CCRLF: {
        uint8_t c = p[i++];
        if (c == '\n') phase = P_CSIZE;
        break;
      }
      case P_TRAILER: {
        uint8_t c = p[i++];
        if (c == '\n') {
          if (ll == 0 || (ll == 1 && line[0] == '\r')) { phase = P_DONE; bodyComplete = true; }
          ll = 0;
        } else if (ll < (int)sizeof(line) - 1) {
          line[ll++] = (char)c;
        }
        break;
      }
      case P_DONE:
        return;
    }
  }
}

// ---------------------------------------------------------------- JSON scanner
JsonStream::JsonStream()
    : textLen(0), mimeLen(0), errLen(0), depth(0), started(false), complete(false), dataChars(0), dataSink(nullptr),
      dataCtx(nullptr), st(OUT), esc(false), uniLeft(0), uni(0), hiSur(0), afterColon(false), errTaken(false), overflow(false), tl(0),
      keyId(0), dn(0) {
  text[0] = 0; mime[0] = 0; errMsg[0] = 0; tok[0] = 0; key[0] = 0;
}

void JsonStream::flushData() {
  if (!dn) return;
  uint8_t out[128 * 3 / 4 + 4];
  size_t o = dec.feed(dbuf, (size_t)dn, out);
  dataChars += (uint32_t)dn;
  dn = 0;
  if (o && dataSink) dataSink(dataCtx, out, o);
}

void JsonStream::valueChar(uint8_t c) {
  switch (keyId) {
    case 1: if (textLen < TEXT_MAX - 1) { text[textLen++] = (char)c; text[textLen] = 0; } break;
    case 2: if (mimeLen < (int)sizeof(mime) - 1) { mime[mimeLen++] = (char)c; mime[mimeLen] = 0; } break;
    case 3: dbuf[dn++] = (char)c; if (dn == (int)sizeof(dbuf)) flushData(); break;
    case 4: if (errLen < (int)sizeof(errMsg) - 1 && !msgDone()) { errMsg[errLen++] = (char)c; errMsg[errLen] = 0; } break;
    default: break;
  }
}

void JsonStream::valueCode(uint32_t cp) {
  if (cp < 0x80) valueChar((uint8_t)cp);
  else if (cp < 0x800) { valueChar((uint8_t)(0xC0 | (cp >> 6))); valueChar((uint8_t)(0x80 | (cp & 0x3F))); }
  else if (cp < 0x10000) {
    valueChar((uint8_t)(0xE0 | (cp >> 12))); valueChar((uint8_t)(0x80 | ((cp >> 6) & 0x3F))); valueChar((uint8_t)(0x80 | (cp & 0x3F)));
  } else {
    valueChar((uint8_t)(0xF0 | (cp >> 18))); valueChar((uint8_t)(0x80 | ((cp >> 12) & 0x3F)));
    valueChar((uint8_t)(0x80 | ((cp >> 6) & 0x3F))); valueChar((uint8_t)(0x80 | (cp & 0x3F)));
  }
}

void JsonStream::valueEnd() {
  if (keyId == 3) flushData();
  if (keyId == 4 && errLen > 0) errTaken = true;
}

void JsonStream::step(uint8_t c) {
  switch (st) {
    case OUT:
      if (c == '"') {
        if (afterColon) {
          afterColon = false;
          st = VALSTR; esc = false; uniLeft = 0; hiSur = 0;
          if (keyId == 1) { textLen = 0; text[0] = 0; }
          else if (keyId == 2) { mimeLen = 0; mime[0] = 0; }
          else if (keyId == 3) { dec = B64Dec(); dn = 0; }
        } else {
          st = KEYSTR; tl = 0; overflow = false; esc = false;
        }
      } else if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
        // keep afterColon
      } else if (c == '{' || c == '[') {
        depth++; started = true; afterColon = false;
      } else if (c == '}' || c == ']') {
        depth--; afterColon = false;
        if (started && depth <= 0) complete = true;
      } else {
        afterColon = false;       // ',', numbers, true/false/null
        if (c == ':') afterColon = true;
      }
      break;
    case KEYSTR:
      if (esc) { esc = false; if (tl < (int)sizeof(tok) - 1) tok[tl++] = (char)c; else overflow = true; }
      else if (c == '\\') esc = true;
      else if (c == '"') { tok[tl] = 0; st = AFTER_KEY; }
      else if (tl < (int)sizeof(tok) - 1) tok[tl++] = (char)c;
      else overflow = true;
      break;
    case AFTER_KEY:
      if (c == ' ' || c == '\n' || c == '\r' || c == '\t') break;
      st = OUT;
      if (c == ':' && !overflow) {
        keyId = strcmp(tok, "text") == 0 ? 1 : strcmp(tok, "mimeType") == 0 ? 2 : strcmp(tok, "data") == 0 ? 3 : strcmp(tok, "message") == 0 ? 4 : 0;
        afterColon = true;
      } else if (c == ':') {
        keyId = 0; afterColon = true;
      } else {
        afterColon = false;
        step(c);
      }
      break;
    case VALSTR:
      if (uniLeft > 0) {
        int h = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : 0;
        uni = (uni << 4) | (uint32_t)h;
        if (--uniLeft == 0) {
          if (uni >= 0xD800 && uni <= 0xDBFF) hiSur = uni;
          else if (uni >= 0xDC00 && uni <= 0xDFFF && hiSur) { valueCode(0x10000 + ((hiSur - 0xD800) << 10) + (uni - 0xDC00)); hiSur = 0; }
          else { hiSur = 0; valueCode(uni); }
        }
      } else if (esc) {
        esc = false;
        if (c == 'n') valueChar('\n');
        else if (c == 't') valueChar('\t');
        else if (c == 'r') valueChar('\r');
        else if (c == 'b') valueChar('\b');
        else if (c == 'f') valueChar('\f');
        else if (c == 'u') { uniLeft = 4; uni = 0; }
        else valueChar(c);
      } else if (c == '\\') esc = true;
      else if (c == '"') { valueEnd(); st = OUT; keyId = 0; }
      else valueChar(c);
      break;
  }
}

void JsonStream::feed(const uint8_t *p, size_t n) {
  for (size_t i = 0; i < n; i++) step(p[i]);
}

// ---------------------------------------------------------------- TTS sink
TtsSink::TtsSink()
    : out(nullptr), cap(0), n(0), outRate(12000), inRate(24000), truncated(false), inSamples(0), peak(0), flush(nullptr), flushCtx(nullptr), total(0), adpcm(false), mode(M_UNKNOWN),
      hn(0), chunkLeft(0), fmtN(0), phase(0), accN(0), acc(0), lo(-1), channels(1), chCount(0), bad(false), padSkip(0), pcmLeft(0xFFFFFFFFu), nib(-1) {}

void TtsSink::begin(uint8_t *buf, size_t capacity, uint32_t outputRate) {
  *this = TtsSink();
  out = buf; cap = capacity; outRate = outputRate;
}

void TtsSink::setMime(const char *m) {
  const char *r = strstr(m, "rate=");
  if (r) {
    long v = strtol(r + 5, nullptr, 10);
    if (v >= 4000 && v <= 96000) inRate = (uint32_t)v;
  }
}

void TtsSink::startPcm() {
  mode = M_PCM;
  pcmLeft = 0xFFFFFFFFu;
  phase = 0; accN = 0; acc = 0; lo = -1; chCount = 0;
}

void TtsSink::emit(int s) {
  if (n >= cap) {
    if (!flush || truncated || !flush(flushCtx, out, n)) { truncated = true; return; }
    total += n;
    n = 0;
  }
  if (!adpcm) { out[n++] = mulawEnc((int16_t)s); return; }
  uint8_t code = imaEncode(ima, (int16_t)s);
  if (nib < 0) { nib = code; return; }
  out[n++] = (uint8_t)(nib | (code << 4));
  nib = -1;
}

void TtsSink::finish() {
  if (adpcm && nib >= 0) {
    int s = ima.pred;                    // the decoder would be at ima.pred: repeat it
    emit(s);                             // completes the byte (or the sink is truncated and the rest is dropped anyway)
  }
}

void TtsSink::sample(int s) {
  int a = s < 0 ? -s : s;
  if (a > peak) peak = a;
  inSamples++;
  acc += s; accN++;
  phase += outRate;
  if (phase >= inRate) {
    phase -= inRate;
    emit((int)(acc / (int32_t)accN));
    acc = 0; accN = 0;
  }
}

void TtsSink::pcmByte(uint8_t b) {
  if (lo < 0) { lo = b; return; }
  int s = (int16_t)(uint16_t)(lo | (b << 8));
  lo = -1;
  if (channels > 1) {
    if ((chCount++ % channels) != 0) return;
  }
  sample(s);
}

void TtsSink::feed(const uint8_t *p, size_t len) {
  for (size_t i = 0; i < len; i++) {
    uint8_t b = p[i];
    switch (mode) {
      case M_UNKNOWN:
        hb[hn++] = b;
        if (hn == 4) {
          if (memcmp(hb, "RIFF", 4) == 0) mode = M_WAV_HDR;
          else {
            startPcm();
            for (int k = 0; k < 4; k++) pcmByte(hb[k]);
          }
        }
        break;
      case M_WAV_HDR:                   // "RIFF" size "WAVE" = 12 bytes
        hb[hn++] = b;
        if (hn == 12) { hn = 0; mode = M_WAV_CHK; fmtN = 0; }
        break;
      case M_WAV_CHK:                   // chunk id + size
        hb[hn++] = b;
        if (hn == 8) {
          hn = 0;
          chunkLeft = (uint32_t)hb[4] | ((uint32_t)hb[5] << 8) | ((uint32_t)hb[6] << 16) | ((uint32_t)hb[7] << 24);
          if (memcmp(hb, "fmt ", 4) == 0) { mode = chunkLeft ? M_WAV_FMT : M_WAV_CHK; fmtN = 0; padSkip = chunkLeft & 1; }
          else if (memcmp(hb, "data", 4) == 0) {
            if (bad) { mode = M_WAV_SKIP; chunkLeft = 0xFFFFFFFFu; }
            else {
              startPcm();
              pcmLeft = (chunkLeft == 0 || chunkLeft == 0xFFFFFFFFu) ? 0xFFFFFFFFu : chunkLeft;   // streamed WAVs may say 0
            }
          } else {
            padSkip = chunkLeft & 1;
            if (chunkLeft + padSkip) { mode = M_WAV_SKIP; chunkLeft += padSkip; }
          }
        }
        break;
      case M_WAV_FMT:
        if (fmtN < 16) fmt[fmtN++] = b;
        if (--chunkLeft == 0) {
          if (fmtN >= 16) {
            int af = fmt[0] | (fmt[1] << 8);
            channels = fmt[2] | (fmt[3] << 8);
            uint32_t r = (uint32_t)fmt[4] | ((uint32_t)fmt[5] << 8) | ((uint32_t)fmt[6] << 16) | ((uint32_t)fmt[7] << 24);
            int bits = fmt[14] | (fmt[15] << 8);
            if (r >= 4000 && r <= 96000) inRate = r;
            if (channels < 1) channels = 1;
            bad = !(af == 1 || af == 0xFFFE) || bits != 16;
          }
          if (padSkip) { mode = M_WAV_SKIP; chunkLeft = padSkip; }
          else mode = M_WAV_CHK;
          hn = 0;
        }
        break;
      case M_WAV_SKIP:
        if (--chunkLeft == 0) { mode = M_WAV_CHK; hn = 0; }
        break;
      case M_PCM:
        if (pcmLeft > 0) { pcmLeft--; pcmByte(b); }       // data chunk size is honoured: a "C2PA" chunk follows the audio
        break;
    }
  }
}

void TtsSink::sinkCb(void *ctx, const uint8_t *p, size_t len) { ((TtsSink *)ctx)->feed(p, len); }

// ---------------------------------------------------------------- request bodies
size_t jsonEscape(const char *in, char *out, size_t cap) {
  size_t o = 0;
  for (const unsigned char *s = (const unsigned char *)in; *s; s++) {
    char tmp[8];
    size_t l;
    switch (*s) {
      case '"': tmp[0] = '\\'; tmp[1] = '"'; l = 2; break;
      case '\\': tmp[0] = '\\'; tmp[1] = '\\'; l = 2; break;
      case '\n': tmp[0] = '\\'; tmp[1] = 'n'; l = 2; break;
      case '\r': tmp[0] = '\\'; tmp[1] = 'r'; l = 2; break;
      case '\t': tmp[0] = '\\'; tmp[1] = 't'; l = 2; break;
      case '\b': tmp[0] = '\\'; tmp[1] = 'b'; l = 2; break;
      case '\f': tmp[0] = '\\'; tmp[1] = 'f'; l = 2; break;
      default:
        if (*s < 0x20) { snprintf(tmp, sizeof(tmp), "\\u%04x", *s); l = 6; }
        else { tmp[0] = (char)*s; l = 1; }
    }
    if (o + l + 1 > cap) return (size_t)-1;
    memcpy(out + o, tmp, l);
    o += l;
  }
  if (o + 1 > cap) return (size_t)-1;
  out[o] = 0;
  return o;
}

size_t jsonEscapedLen(const char *in) {
  size_t n = 0;
  for (const unsigned char *s = (const unsigned char *)in; *s; s++) {
    switch (*s) {
      case '"': case '\\': case '\n': case '\r': case '\t': case '\b': case '\f': n += 2; break;
      default: n += *s < 0x20 ? 6 : 1;
    }
  }
  return n;
}

// Appends src to out[*o]; returns false when out is full.
static bool put(char *out, size_t cap, size_t *o, const char *src) {
  size_t l = strlen(src);
  if (*o + l + 1 > cap) return false;
  memcpy(out + *o, src, l);
  *o += l;
  out[*o] = 0;
  return true;
}

static bool putEsc(char *out, size_t cap, size_t *o, const char *src) {
  size_t l = jsonEscape(src, out + *o, cap - *o);
  if (l == (size_t)-1) return false;
  *o += l;
  return true;
}

size_t composeSystemText(char *out, size_t cap, const char *soul, const char *rules, const char *histPre, const char *hist) {
  size_t o = 0;
  out[0] = 0;
  if (!put(out, cap, &o, soul)) return (size_t)-1;
  if (!put(out, cap, &o, "\n\n")) return (size_t)-1;
  if (!put(out, cap, &o, rules)) return (size_t)-1;
  if (hist && hist[0]) {
    if (!put(out, cap, &o, "\n\n") || !put(out, cap, &o, histPre) || !put(out, cap, &o, hist)) return (size_t)-1;
  }
  return o;
}

static const char *lastStr(const char *h, const char *needle) {
  const char *res = nullptr;
  for (const char *p = h; (p = strstr(p, needle)) != nullptr; p++) res = p;
  return res;
}

static void trimInPlace(char *s) {
  char *b = s;
  while (*b == ' ' || *b == '\n' || *b == '\r' || *b == '\t') b++;
  memmove(s, b, strlen(b) + 1);
  size_t l = strlen(s);
  while (l && (s[l - 1] == ' ' || s[l - 1] == '\n' || s[l - 1] == '\r' || s[l - 1] == '\t')) s[--l] = 0;
}

bool parseBrainReply(const char *txt, char *heard, size_t heardCap, char *reply, size_t replyCap, size_t replyLimit, const char *notHeardReply) {
  heard[0] = 0;
  reply[0] = 0;
  size_t tl = strlen(txt);
  char *tmp = (char *)malloc(tl + 1);
  if (!tmp) return false;
  for (size_t i = 0; i <= tl; i++) tmp[i] = txt[i] == '*' ? ' ' : txt[i];      // markdown stars are never wanted
  const char *a = lastStr(tmp, "CEVAP:");
  const char *h = lastStr(tmp, "DUYDUM:");
  if (h && a && h > a) h = nullptr;                    // a DUYDUM after the last CEVAP belongs to nothing: ignore
  bool ok = true;
  if (h) {
    h += 7;
    const char *e = h;
    while (*e && *e != '\n' && (!a || e < a)) e++;      // the heard text is one line
    size_t l = (size_t)(e - h);
    if (l >= heardCap) l = heardCap - 1;
    memcpy(heard, h, l);
    heard[l] = 0;
    trimInPlace(heard);
  }
  if (a) {
    a += 6;
    size_t l = strlen(a);
    if (l >= replyCap) l = replyCap - 1;
    memcpy(reply, a, l);
    reply[l] = 0;
  } else if (!h && !strchr(tmp, '<')) {
    size_t l = tl < replyCap - 1 ? tl : replyCap - 1;  // the model ignored the format: take the plain text
    memcpy(reply, tmp, l);
    reply[l] = 0;
  }
  trimInPlace(reply);
  bool placeholder = strchr(reply, '<') != nullptr || strchr(heard, '<') != nullptr || strstr(reply, "DUYDUM") != nullptr;
  bool noSpeech = (heard[0] == '-' && heard[1] == 0) || (heard[0] == 0 && h != nullptr);
  if (!reply[0] && !placeholder && !noSpeech) ok = false;      // nothing at all
  if (ok && (placeholder || noSpeech)) {
    snprintf(heard, heardCap, "-");
    snprintf(reply, replyCap, "%s", notHeardReply);
    free(tmp);
    return ok;
  }
  size_t l = strlen(reply);
  if (l > replyLimit) {
    size_t cut = 0;
    for (size_t i = 0; i < replyLimit; i++) if (reply[i] == '.' || reply[i] == '!' || reply[i] == '?') cut = i + 1;
    if (cut < 40) {                                    // no sentence end worth keeping: cut at a word boundary
      cut = 0;
      for (size_t i = replyLimit; i > 20; i--) if (reply[i] == ' ') { cut = i; break; }
      if (!cut) cut = replyLimit;
    }
    while (cut > 0 && ((uint8_t)reply[cut] & 0xC0) == 0x80) cut--;     // do not split a UTF-8 character
    reply[cut] = 0;
    trimInPlace(reply);
  }
  free(tmp);
  return reply[0] != 0;
}

size_t buildBrainHead(char *out, size_t cap, const char *persona, const char *prompt) {
  size_t o = 0;
  out[0] = 0;
  if (!put(out, cap, &o, "{\"systemInstruction\":{\"parts\":[{\"text\":\"")) return (size_t)-1;
  if (!putEsc(out, cap, &o, persona)) return (size_t)-1;
  if (!put(out, cap, &o, "\"}]},\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\"")) return (size_t)-1;
  if (!putEsc(out, cap, &o, prompt)) return (size_t)-1;
  if (!put(out, cap, &o, "\"},{\"inlineData\":{\"mimeType\":\"audio/wav\",\"data\":\"")) return (size_t)-1;
  return o;
}

size_t buildBrainTail(char *out, size_t cap, int thinkStyle, int maxTokens) {
  size_t o = 0;
  char tmp[48];
  out[0] = 0;
  if (!put(out, cap, &o, "\"}}]}],\"generationConfig\":{\"maxOutputTokens\":")) return (size_t)-1;
  snprintf(tmp, sizeof(tmp), "%d", maxTokens);
  if (!put(out, cap, &o, tmp)) return (size_t)-1;
  const char *t = "";
  if (thinkStyle == 1) t = ",\"thinkingConfig\":{\"thinkingLevel\":\"minimal\"}";
  else if (thinkStyle == 2) t = ",\"thinkingConfig\":{\"thinkingBudget\":0}";
  else if (thinkStyle == 3) t = ",\"thinkingConfig\":{\"thinkingLevel\":\"low\"}";
  if (!put(out, cap, &o, t)) return (size_t)-1;
  if (!put(out, cap, &o, "}}")) return (size_t)-1;
  return o;
}

size_t buildTtsBody(char *out, size_t cap, const char *text, const char *voice) {
  size_t o = 0;
  out[0] = 0;
  if (!put(out, cap, &o, "{\"contents\":[{\"parts\":[{\"text\":\"")) return (size_t)-1;
  if (!putEsc(out, cap, &o, text)) return (size_t)-1;
  if (!put(out, cap, &o, "\"}]}],\"generationConfig\":{\"responseModalities\":[\"AUDIO\"],\"speechConfig\":{\"voiceConfig\":{\"prebuiltVoiceConfig\":{\"voiceName\":\"")) return (size_t)-1;
  if (!putEsc(out, cap, &o, voice)) return (size_t)-1;
  if (!put(out, cap, &o, "\"}}}}}")) return (size_t)-1;
  return o;
}

size_t buildHttpHead(char *out, size_t cap, const char *host, const char *model, const char *key, size_t contentLength) {
  int l = snprintf(out, cap,
                   "POST /v1beta/models/%s:generateContent HTTP/1.0\r\nHost: %s\r\nx-goog-api-key: %s\r\n"
                   "Content-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                   model, host, key, (unsigned)contentLength);
  if (l < 0 || (size_t)l >= cap) return (size_t)-1;
  return (size_t)l;
}

static void le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

void wavHeader(uint8_t *h, uint32_t samples, uint32_t rate) {
  memcpy(h, "RIFF", 4); le32(h + 4, 36 + samples * 2); memcpy(h + 8, "WAVEfmt ", 8);
  le32(h + 16, 16); h[20] = 1; h[21] = 0; h[22] = 1; h[23] = 0;
  le32(h + 24, rate); le32(h + 28, rate * 2); h[32] = 2; h[33] = 0; h[34] = 16; h[35] = 0;
  memcpy(h + 36, "data", 4); le32(h + 40, samples * 2);
}

// ---------------------------------------------------------------- BodyGen
BodyGen::BodyGen()
    : head(nullptr), headLen(0), tail(nullptr), tailLen(0), mulaw(nullptr), adpcm(false), samples(0), rate(8000), stage(S_HEAD), pos(0),
      rawPos(0), pendLen(0), pendPos(0), init(false), imaNext(0), imaLast(0) {}

size_t BodyGen::total() const {
  if (!mulaw) return headLen + tailLen;
  return headLen + b64Len(rawTotal()) + tailLen;
}

void BodyGen::rawBytes(uint8_t *dst, size_t from, size_t cnt) {
  for (size_t k = 0; k < cnt; k++) {
    size_t p = from + k;
    if (p < 44) { dst[k] = hdr[p]; continue; }
    size_t q = p - 44;
    int16_t s;
    if (adpcm) {
      size_t si = q >> 1;
      while (imaNext <= si) {
        uint8_t b = mulaw[imaNext >> 1];
        imaLast = imaDecode(ima, (imaNext & 1) ? (uint8_t)(b >> 4) : (uint8_t)(b & 0x0F));
        imaNext++;
      }
      s = imaLast;
    } else {
      s = mulawDec(mulaw[q >> 1]);
    }
    dst[k] = (q & 1) ? (uint8_t)((uint16_t)s >> 8) : (uint8_t)((uint16_t)s & 0xFF);
  }
}

size_t BodyGen::next(uint8_t *out, size_t cap) {
  if (!init) { init = true; wavHeader(hdr, (uint32_t)samples, rate); }
  size_t w = 0;
  while (w < cap) {
    if (pendPos < pendLen) {
      size_t c = pendLen - pendPos;
      if (c > cap - w) c = cap - w;
      memcpy(out + w, pend + pendPos, c);
      pendPos += c; w += c;
      continue;
    }
    switch (stage) {
      case S_HEAD:
        if (pos < headLen) {
          size_t c = headLen - pos;
          if (c > cap - w) c = cap - w;
          memcpy(out + w, head + pos, c);
          pos += c; w += c;
        } else { stage = mulaw ? S_PAYLOAD : S_TAIL; pos = 0; }
        break;
      case S_PAYLOAD:
        if (rawPos < rawTotal()) {
          uint8_t tmp[768];
          size_t c = rawTotal() - rawPos;
          if (c > sizeof(tmp)) c = sizeof(tmp);
          rawBytes(tmp, rawPos, c);
          pendLen = enc.feed(tmp, c, pend);
          pendPos = 0;
          rawPos += c;
        } else stage = S_FINISH;
        break;
      case S_FINISH:
        pendLen = enc.finish(pend);
        pendPos = 0;
        stage = S_TAIL; pos = 0;
        break;
      case S_TAIL:
        if (pos < tailLen) {
          size_t c = tailLen - pos;
          if (c > cap - w) c = cap - w;
          memcpy(out + w, tail + pos, c);
          pos += c; w += c;
        } else stage = S_END;
        break;
      case S_END:
        return w;
    }
  }
  return w;
}
