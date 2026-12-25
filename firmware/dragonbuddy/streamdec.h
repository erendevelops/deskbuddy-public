// Pure C++ (no Arduino): streaming helpers for the Gemini calls. Host-tested.
//   * base64 encoder/decoder that work on arbitrary chunks
//   * G.711 mu-law
//   * HTTP response parser (status, headers, chunked / content-length / until-close body)
//   * JSON stream scanner (picks "text", "mimeType", "message" and base64-decodes "data" on the fly)
//   * TTS sink: audio/wav or raw s16le (any rate) -> resampled mu-law
//   * request body generator: head + base64(WAV header + mu-law->s16 payload) + tail
#pragma once
#include <stddef.h>
#include <stdint.h>

// ---------------------------------------------------------------- base64
inline size_t b64Len(size_t n) { return ((n + 2) / 3) * 4; }

struct B64Enc {
  uint8_t carry[3];
  uint8_t nc;
  B64Enc() : nc(0) {}
  // out must hold b64Len-ish ((nc + n) / 3 * 4) chars. Returns chars written.
  size_t feed(const uint8_t *in, size_t n, char *out);
  size_t finish(char *out);  // 0 or 4 chars (with '=' padding)
};

struct B64Dec {
  uint32_t acc;
  int bits;
  bool done;
  B64Dec() : acc(0), bits(0), done(false) {}
  // out must hold n * 3 / 4 + 3 bytes. Skips whitespace, stops at '='. Accepts url-safe alphabet.
  size_t feed(const char *in, size_t n, uint8_t *out);
};

// ---------------------------------------------------------------- mu-law (G.711)
uint8_t mulawEnc(int16_t pcm);
int16_t mulawDec(uint8_t u);

// ---------------------------------------------------------------- IMA ADPCM (4 bit, 2 samples per byte, low nibble first)
// The recording is kept in RAM in this form (half the size of mu-law) and expanded to 16 bit while it is sent.
struct ImaState {
  int pred;
  int idx;
  ImaState() : pred(0), idx(0) {}
};
uint8_t imaEncode(ImaState &st, int16_t sample);       // 4 bit code
int16_t imaDecode(ImaState &st, uint8_t code);

// ---------------------------------------------------------------- HTTP response
typedef void (*ByteSink)(void *ctx, const uint8_t *p, size_t n);

struct HttpResp {
  enum Phase : uint8_t { P_HDR, P_PLAIN, P_CSIZE, P_CDATA, P_CCRLF, P_TRAILER, P_DONE };
  int status;
  bool chunked;
  long contentLen;       // -1 = unknown (body runs until the connection closes)
  bool headersDone;
  bool bodyComplete;     // chunked: last chunk seen; content-length: all bytes seen
  long bodyTotal;        // body bytes delivered
  char bodyHead[320];    // first body bytes, for error logging (0 terminated)
  int bodyHeadLen;
  Phase phase;
  long left;
  char line[160];
  int ll;
  HttpResp();
  void feed(const uint8_t *p, size_t n, ByteSink sink, void *ctx);
};

// ---------------------------------------------------------------- JSON scanner
struct JsonStream {
  static const int TEXT_MAX = 700;
  char text[TEXT_MAX];   // last "text" string value (UTF-8)
  int textLen;
  char mime[80];         // last "mimeType" string value
  int mimeLen;
  char errMsg[200];      // first "message" string value
  int errLen;
  int depth;
  bool started;
  bool complete;         // the top level object/array was closed
  uint32_t dataChars;    // base64 chars seen in "data"
  ByteSink dataSink;     // called with decoded bytes of "data" strings (may be null)
  void *dataCtx;
  JsonStream();
  void feed(const uint8_t *p, size_t n);

 private:
  enum St : uint8_t { OUT, KEYSTR, AFTER_KEY, VALSTR };
  St st;
  bool esc;
  int uniLeft;
  uint32_t uni;
  uint32_t hiSur;
  bool afterColon;
  bool errTaken;
  bool msgDone() const { return errTaken; }
  bool overflow;
  char tok[32];
  int tl;
  char key[32];
  int keyId;             // 0 none, 1 text, 2 mimeType, 3 data, 4 message
  B64Dec dec;
  char dbuf[128];
  int dn;
  void valueChar(uint8_t c);
  void valueCode(uint32_t cp);
  void valueEnd();
  void flushData();
  void step(uint8_t c);
};

// ---------------------------------------------------------------- TTS audio -> mu-law at outRate
struct TtsSink {
  uint8_t *out;
  size_t cap, n;
  uint32_t outRate, inRate;
  bool truncated;
  uint32_t inSamples;
  int peak;
  // Streaming mode: `out` is only a small staging chunk; when it is full it is handed to flush() (which may block).
  // flush returns false when the consumer is gone: the remaining audio is dropped (truncated).
  bool (*flush)(void *ctx, const uint8_t *p, size_t len);
  void *flushCtx;
  size_t total;            // bytes already handed to flush() (n counts only what is staged now)
  // adpcm = true: the output is IMA ADPCM (4 bit, 2 samples per byte, low nibble first) instead of mu-law.
  // Call finish() after the last feed(): it completes an odd trailing nibble (duplicates the last sample).
  bool adpcm;
  TtsSink();
  void finish();
  void begin(uint8_t *buf, size_t capacity, uint32_t outputRate);
  void setMime(const char *m);          // "audio/wav", "audio/L16;codec=pcm;rate=24000", ...
  void feed(const uint8_t *p, size_t len);
  static void sinkCb(void *ctx, const uint8_t *p, size_t len);

 private:
  enum Mode : uint8_t { M_UNKNOWN, M_WAV_HDR, M_WAV_CHK, M_WAV_FMT, M_WAV_SKIP, M_PCM };
  Mode mode;
  uint8_t hb[16];
  int hn;
  uint32_t chunkLeft;
  uint8_t fmt[16];
  int fmtN;
  uint32_t phase, accN;
  int32_t acc;
  int lo;                 // pending low byte of a 16 bit sample, -1 none
  int channels;
  int chCount;
  bool bad;
  uint32_t padSkip;
  uint32_t pcmLeft;
  void startPcm();
  void pcmByte(uint8_t b);
  void sample(int s);
  void emit(int s);
  ImaState ima;
  int nib;                // pending low nibble (adpcm), -1 none
};

// ---------------------------------------------------------------- request bodies
// JSON string escaping identical to Python json.dumps(ensure_ascii=False) (UTF-8 passes through).
// Returns bytes written (without terminator), or (size_t)-1 if out is too small.
size_t jsonEscape(const char *in, char *out, size_t cap);
// Exact number of bytes jsonEscape() produces for `in` (without terminator).
size_t jsonEscapedLen(const char *in);
// System instruction text = soul + rules (+ the recent conversation, for information only). hist may be empty or null.
size_t composeSystemText(char *out, size_t cap, const char *soul, const char *rules, const char *histPre, const char *hist);
// Parses the brain's answer (DUYDUM: and CEVAP: lines). Uses the LAST DUYDUM:/CEVAP: lines (a model may echo the instructions
// first). Returns false when nothing usable was said (no CEVAP text). `heard` is "-" and `reply` is notHeardReply when the model
// reported no speech or answered with a "<placeholder>". replyLimit = max reply bytes, cut at a sentence end / word boundary.
bool parseBrainReply(const char *txt, char *heard, size_t heardCap, char *reply, size_t replyCap, size_t replyLimit, const char *notHeardReply);
size_t buildBrainHead(char *out, size_t cap, const char *persona, const char *prompt);
// thinkStyle: 0 = nothing, 1 = thinkingLevel "minimal" (3.5), 2 = thinkingBudget 0 (2.5), 3 = thinkingLevel "low" (3.7/3.8)
size_t buildBrainTail(char *out, size_t cap, int thinkStyle, int maxTokens);
size_t buildTtsBody(char *out, size_t cap, const char *text, const char *voice);
// HTTP request head (no body): POST /v1beta/models/<model>:generateContent HTTP/1.0 ...
// The key is passed in; callers must never log the returned text.
size_t buildHttpHead(char *out, size_t cap, const char *host, const char *model, const char *key, size_t contentLength);

void wavHeader(uint8_t *h44, uint32_t samples, uint32_t rate);  // 16 bit mono PCM

// Generates the whole request body in pieces without holding it in RAM.
struct BodyGen {
  const char *head;
  size_t headLen;
  const char *tail;
  size_t tailLen;
  const uint8_t *mulaw;   // payload recording (mu-law, or IMA ADPCM when adpcm is set); null = no payload (head is the whole body)
  bool adpcm;
  size_t samples;
  uint32_t rate;
  BodyGen();
  size_t total() const;   // Content-Length
  // Copies up to cap bytes of the body into out; returns 0 when finished.
  size_t next(uint8_t *out, size_t cap);

 private:
  enum Stage : uint8_t { S_HEAD, S_PAYLOAD, S_FINISH, S_TAIL, S_END };
  Stage stage;
  size_t pos;               // within head / tail
  size_t rawPos;            // payload bytes produced so far (header + pcm)
  B64Enc enc;
  char pend[1100];
  size_t pendLen, pendPos;
  uint8_t hdr[44];
  bool init;
  ImaState ima;             // ADPCM decoder state (samples are decoded strictly in order)
  size_t imaNext;
  int16_t imaLast;
  size_t rawTotal() const { return 44 + 2 * samples; }
  void rawBytes(uint8_t *dst, size_t from, size_t cnt);
};
