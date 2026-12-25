"""Deskbuddy - the dragon's AI (brain + speech) running on the PC.

Same requests as firmware/dragonbuddy/gemini.cpp (prompt texts, model lists, think styles are parsed from gemtext.h), but
sent from here: no 8 kHz squeeze, no TLS on the ESP32. The result is a 12 kHz IMA ADPCM clip the dragon only plays (POST /play).

    ai = PcAi()
    res = ai.run(wav16k_bytes, soul_text, "Puck")      # -> AiResult (heard, reply, adpcm, timings)
    body = play_body(res.heard, res.reply, res.adpcm)  # POST this to http://deskbuddy.local/play

API keys come from secrets.h (never printed). The API base URL can be overridden (tests): DESKBUDDY_API_BASE or API_BASE.
"""
import base64
import http.client
import json
import os
import re
import struct
import threading
import time
import urllib.parse

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.join(HERE, "..", "firmware", "dragonbuddy")
API_BASE = os.environ.get("DESKBUDDY_API_BASE", "https://generativelanguage.googleapis.com")
QUOTA_FILE = os.path.join(HERE, ".quota_state.json")
PLAY_RATE = 12000
CLIP_MAX_BYTES = 60000               # AUDIO_CLIP_MAX in audio.h (10 s at 12 kHz)
HEARD_MAX, REPLY_MAX_BYTES = 159, 259    # sizes of lastHeard / lastReply on the dragon
REST_429_S = 600.0                   # a model+key that answered 429 rests this long (like the firmware)
REST_SOFT_S = 45.0                   # 5xx / timeout
MAX_ATTEMPTS = 6
BRAIN_TIMEOUT_S, TTS_TIMEOUT_S = 8.0, 40.0        # defaults; a model's own ttfb in gemtext.h wins
STAGE_DEADLINE_S = 45.0
NOT_HEARD_FALLBACK = "Seni duyamadım dostum, tekrar söyler misin?"
HIST_KEEP = 3


class PcAiError(Exception):
    """The PC could not do the AI part (message = short reason, never contains a key)."""


# ------------------------------------------------------------ constants shared with the firmware
def _read(path):
    with open(os.path.join(FW, path), encoding="utf-8") as f:
        return f.read()


def _c_unescape(s):
    return re.sub(r'\\(["\\n])', lambda m: {"n": "\n", '"': '"', "\\": "\\"}[m.group(1)], s)


_GT = _read("gemtext.h")


def _gdef(name):
    return _c_unescape(re.search(r"#define\s+" + name + r'\s+"((?:[^"\\]|\\.)*)"', _GT).group(1))


PERSONA = _gdef("GEM_PERSONA")
RULES, HIST_PRE, USER_LINE = _gdef("GEM_RULES"), _gdef("GEM_HIST_PRE"), _gdef("GEM_USER_LINE")
NOT_HEARD = _gdef("GEM_NOT_HEARD")
TTS_PREFIX = _gdef("GEM_TTS_PREFIX")
MAX_TOKENS = int(re.search(r"#define\s+GEM_MAX_OUT_TOKENS\s+(\d+)", _GT).group(1))
REPLY_LIMIT = int(re.search(r"#define\s+GEM_REPLY_MAX\s+(\d+)", _GT).group(1))
HOST = re.search(r'#define\s+GEM_HOST\s+"([^"]+)"', _GT).group(1)
VOICES = re.findall(r'"([^"]+)"', re.search(r"#define\s+GEM_VOICE_LIST\s+(.*)", _GT).group(1))


def _model_table(name):
    blk = _GT[_GT.index(name + "[]"):]
    blk = blk[:blk.index("};")]
    return [(m.group(1), int(m.group(2)), int(m.group(3) or 0) / 1000.0)
            for m in re.finditer(r'\{"([^"]+)",\s*(\d+)(?:,\s*(\d+))?\}', blk)]      # (name, think style, ttfb seconds or 0)


BRAIN_MODELS, TTS_MODELS = _model_table("GEM_BRAIN"), _model_table("GEM_TTS")
THINK = {0: "", 1: ',"thinkingConfig":{"thinkingLevel":"minimal"}', 2: ',"thinkingConfig":{"thinkingBudget":0}',
         3: ',"thinkingConfig":{"thinkingLevel":"low"}'}


def load_keys():
    """GEMINI_API_KEY, _2, _3 from secrets.h (same validity rule as the firmware). Never print them."""
    try:
        sec = _read("secrets.h")
    except OSError:
        return []
    keys = []
    for n in ("GEMINI_API_KEY", "GEMINI_API_KEY_2", "GEMINI_API_KEY_3"):
        m = re.search(r'#define\s+' + n + r'\s+"([^"]*)"', sec)
        keys.append(m.group(1) if m and len(m.group(1)) > 10 and not m.group(1).startswith("GEMINI_ANAHTARI") else "")
    return keys                      # index = key slot (empty = not set)


# ------------------------------------------------------------ request bodies (same layout as streamdec.cpp)
def esc(s):
    return json.dumps(s, ensure_ascii=False)[1:-1]


def format_history(turns):
    """turns: [(heard, reply), ...] oldest first. Same line format as the firmware's rememberTurn()."""
    return "\n".join("Kullanici: %s\nEjderha: %s" % (h[:70], r[:100]) for h, r in turns)


def system_text(soul, history=""):
    soul = soul if soul else PERSONA
    s = soul + "\n\n" + RULES
    if history:
        s += "\n\n" + HIST_PRE + history
    return s


def brain_head(soul, history=""):
    return ('{"systemInstruction":{"parts":[{"text":"' + esc(system_text(soul, history)) + '"}]},"contents":[{"role":"user","parts":[{"text":"'
            + esc(USER_LINE) + '"},{"inlineData":{"mimeType":"audio/wav","data":"')


def brain_tail(style, max_tokens=MAX_TOKENS):
    return '"}}]}],"generationConfig":{"maxOutputTokens":%d%s}}' % (max_tokens, THINK[style])


def brain_body(wav, style, soul, history=""):
    return (brain_head(soul, history) + base64.b64encode(wav).decode() + brain_tail(style)).encode("utf-8")


def tts_body(text, voice):
    return ('{"contents":[{"parts":[{"text":"' + esc(text) + '"}]}],"generationConfig":{"responseModalities":["AUDIO"],'
            '"speechConfig":{"voiceConfig":{"prebuiltVoiceConfig":{"voiceName":"' + esc(voice) + '"}}}}}').encode("utf-8")


# ------------------------------------------------------------ brain reply parsing (port of parseBrainReply)
def _trim(b):
    return b.strip(b" \n\r\t")


def parse_brain_reply(txt, reply_limit=REPLY_LIMIT, not_heard=NOT_HEARD, heard_cap=160, reply_cap=260):
    """txt: str. Returns (heard, reply) strings, or None when nothing usable. Mirrors streamdec.cpp byte for byte."""
    tmp = txt.encode("utf-8").replace(b"*", b" ")
    tl = len(tmp)
    a = tmp.rfind(b"CEVAP:")
    h = tmp.rfind(b"DUYDUM:")
    a = None if a < 0 else a
    h = None if h < 0 else h
    if h is not None and a is not None and h > a:
        h = None
    heard = b""
    reply = b""
    if h is not None:
        s = h + 7
        e = s
        while e < tl and tmp[e:e + 1] != b"\n" and (a is None or e < a):
            e += 1
        heard = _trim(tmp[s:min(e, s + heard_cap - 1)])
    if a is not None:
        reply = tmp[a + 6:a + 6 + reply_cap - 1]
    elif h is None and b"<" not in tmp:
        reply = tmp[:reply_cap - 1]
    reply = _trim(reply)
    placeholder = b"<" in reply or b"<" in heard or b"DUYDUM" in reply
    no_speech = heard == b"-" or (heard == b"" and h is not None)
    if not reply and not placeholder and not no_speech:
        return None
    if placeholder or no_speech:
        return "-", not_heard
    if len(reply) > reply_limit:
        cut = 0
        for i in range(reply_limit):
            if reply[i:i + 1] in (b".", b"!", b"?"):
                cut = i + 1
        if cut < 40:
            cut = 0
            for i in range(reply_limit, 20, -1):
                if reply[i:i + 1] == b" ":
                    cut = i
                    break
            if not cut:
                cut = reply_limit
        while cut > 0 and cut < len(reply) and (reply[cut] & 0xC0) == 0x80:
            cut -= 1
        reply = _trim(reply[:cut])
    if not reply:
        return None
    return heard.decode("utf-8", "replace"), reply.decode("utf-8", "replace")


# ------------------------------------------------------------ audio: TTS response -> 12 kHz IMA ADPCM
def decode_tts_audio(raw, mime):
    """raw: decoded 'data' bytes of the TTS reply (WAV with any extra chunks, or raw s16le with rate= in the mime).
    Returns (int16 mono samples, rate). Header / trailing chunks (C2PA) are dropped like the firmware's TtsSink does."""
    rate, ch = 24000, 1
    m = re.search(r"rate=(\d+)", mime or "")
    if m and 4000 <= int(m.group(1)) <= 96000:
        rate = int(m.group(1))
    pcm = raw
    if raw[:4] == b"RIFF" and raw[8:12] == b"WAVE":
        pos, pcm = 12, b""
        while pos + 8 <= len(raw):
            cid, sz = raw[pos:pos + 4], struct.unpack_from("<I", raw, pos + 4)[0]
            body = pos + 8
            if cid == b"fmt " and sz >= 16:
                ch, rate = struct.unpack_from("<H", raw, body + 2)[0], struct.unpack_from("<I", raw, body + 4)[0]
            elif cid == b"data":
                pcm = raw[body:body + sz] if sz < len(raw) - body else raw[body:]
                break
            pos = body + sz + (sz & 1)
        if not pcm:
            raise PcAiError("TTS wav without audio")
    a = np.frombuffer(pcm[: len(pcm) // 2 * 2], dtype="<i2").astype(np.int32)
    if ch > 1:
        a = a[::ch]
    return a, rate


def resample_box(a, in_rate, out_rate=PLAY_RATE):
    """The firmware's resampler (TtsSink::sample): box average per output sample, truncating division. Returns int16."""
    if in_rate == 2 * out_rate:
        n = len(a) // 2
        s = a[: n * 2].reshape(-1, 2).sum(axis=1)
        return np.trunc(s / 2).astype(np.int16)
    out, phase, acc, cnt = [], 0, 0, 0
    for v in a.tolist():
        acc += v
        cnt += 1
        phase += out_rate
        if phase >= in_rate:
            phase -= in_rate
            out.append(int(acc / cnt))
            acc, cnt = 0, 0
    return np.array(out, dtype=np.int16)


_STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130,
         143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282,
         1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630,
         9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767]
_IDX = [-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8]


def ima_encode(samples):
    """IMA ADPCM exactly like streamdec.cpp: state pred=0 idx=0, 2 samples per byte, LOW nibble first. An odd last sample is
    completed with a repeat of the decoder's prediction (TtsSink::finish)."""
    pred, idx = 0, 0
    step_t, idx_t = _STEP, _IDX
    out = bytearray()
    codes = []
    sl = samples.tolist() if hasattr(samples, "tolist") else list(samples)
    n = len(sl)
    for k in range(n + (n & 1)):
        s = sl[k] if k < n else pred
        diff = s - pred
        code = 0
        if diff < 0:
            code = 8
            diff = -diff
        step = step_t[idx]
        vp = step >> 3
        if diff >= step:
            code |= 4
            diff -= step
            vp += step
        step >>= 1
        if diff >= step:
            code |= 2
            diff -= step
            vp += step
        step >>= 1
        if diff >= step:
            code |= 1
            vp += step
        pred += -vp if code & 8 else vp
        pred = 32767 if pred > 32767 else -32768 if pred < -32768 else pred
        idx += idx_t[code]
        idx = 0 if idx < 0 else 88 if idx > 88 else idx
        codes.append(code)
    out = bytearray((codes[i] | (codes[i + 1] << 4)) for i in range(0, len(codes), 2))
    return bytes(out)


def ima_decode(data, nsamples=None):
    """Reference decoder (same as imaDecode in the firmware). Returns int16 numpy array."""
    pred, idx = 0, 0
    out = []
    n = len(data) * 2 if nsamples is None else nsamples
    for i in range(n):
        code = (data[i >> 1] >> 4) if i & 1 else (data[i >> 1] & 15)
        step = _STEP[idx]
        vp = step >> 3
        if code & 4:
            vp += step
        if code & 2:
            vp += step >> 1
        if code & 1:
            vp += step >> 2
        pred += -vp if code & 8 else vp
        pred = max(-32768, min(32767, pred))
        idx = max(0, min(88, idx + _IDX[code]))
        out.append(pred)
    return np.array(out, dtype=np.int16)


def play_body(heard, reply, adpcm, rate=PLAY_RATE):
    """POST /play body: u32 rate, u16 heardLen, u16 replyLen (little endian), heard UTF-8, reply UTF-8, ADPCM bytes."""
    def cut(s, n):
        b = s.encode("utf-8")[:n]
        return b.decode("utf-8", "ignore").encode("utf-8")
    h, r = cut(heard, HEARD_MAX), cut(reply, REPLY_MAX_BYTES)
    return struct.pack("<IHH", rate, len(h), len(r)) + h + r + adpcm


# ------------------------------------------------------------ HTTP (keep-alive, base URL replaceable)
class Http:
    def __init__(self):
        self.conn = None
        self.key = None
        self.last = 0.0                       # time the connection was last used (or opened)
        self.lock = threading.Lock()

    IDLE_MAX_S = 20.0                         # an idle keep-alive connection can be dropped silently by the router / Google:
                                              # a request on it then hangs until the timeout. Older than this = reconnect.

    def _fresh(self, base):
        return self.conn is not None and self.key == base and time.time() - self.last < self.IDLE_MAX_S

    def _connect(self, base):
        u = urllib.parse.urlsplit(base)
        https = u.scheme == "https"
        port = u.port or (443 if https else 80)
        cls = http.client.HTTPSConnection if https else http.client.HTTPConnection
        self.close()
        self.conn, self.key = cls(u.hostname, port, timeout=15), base
        self.conn.connect()
        self.last = time.time()
        return u

    def warm(self, base=None):
        """Open the connection now (call while the user is still talking, it saves the TLS handshake later)."""
        base = base or API_BASE
        with self.lock:
            if not self._fresh(base):
                try:
                    self._connect(base)
                except OSError:
                    self.conn = None

    def post(self, base, path, body, headers, timeout):
        """Returns (status, response bytes). Raises OSError / http.client.HTTPException on transport problems."""
        with self.lock:
            for attempt in (0, 1):
                reused = self._fresh(base)
                try:
                    if not reused:
                        self._connect(base)
                    self.conn.timeout = timeout
                    if self.conn.sock:
                        self.conn.sock.settimeout(timeout)
                    self.conn.request("POST", path, body=body, headers=headers)
                    r = self.conn.getresponse()
                    data = r.read()
                    self.last = time.time()
                    if r.getheader("Connection", "").lower() == "close":
                        self.close()
                    return r.status, data
                except (ConnectionError, http.client.RemoteDisconnected, http.client.BadStatusLine, http.client.CannotSendRequest) as e:
                    self.close()
                    if attempt == 0 and reused:        # a stale keep-alive connection: once more on a fresh one
                        continue
                    raise e
                except Exception:
                    self.close()
                    raise

    def close(self):
        try:
            if self.conn:
                self.conn.close()
        except Exception:
            pass
        self.conn = None


# ------------------------------------------------------------ quota memory
class Quota:
    """Rests a model+key after a 429 for 10 min. Persisted (by key SLOT number, never the key) so a restart does not burn calls."""

    def __init__(self, path=QUOTA_FILE, clock=time.time):
        self.path, self.clock = path, clock
        self.until = {}
        self._soft = {}
        try:
            with open(path, encoding="utf-8") as f:
                self.until = {k: float(v) for k, v in json.load(f).items()}
        except (OSError, ValueError, AttributeError):
            self.until = {}

    @staticmethod
    def name(kind, model, slot):
        return "%s|%s|%d" % (kind, model, slot)

    def usable(self, kind, model, slot):
        n = self.name(kind, model, slot)
        now = self.clock()
        return self.until.get(n, 0) <= now and self._soft.get(n, 0) <= now

    def rest(self, kind, model, slot, seconds, persist):
        n = self.name(kind, model, slot)
        (self.until if persist else self._soft)[n] = self.clock() + seconds
        if persist:
            self.save()

    def clear(self, kind, model, slot):
        n = self.name(kind, model, slot)
        self._soft.pop(n, None)
        if self.until.pop(n, None) is not None:
            self.save()

    def save(self):
        now = self.clock()
        live = {k: v for k, v in self.until.items() if v > now}
        self.until = live
        try:
            tmp = self.path + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(live, f)
            os.replace(tmp, self.path)
        except OSError:
            pass


# ------------------------------------------------------------ the pipeline
class AiResult:
    def __init__(self):
        self.heard = self.reply = ""
        self.adpcm = b""
        self.brain_model = self.tts_model = ""
        self.brain_ms = self.tts_ms = self.encode_ms = 0.0
        self.samples = 0
        self.not_heard = False


def _short(body):
    try:
        j = json.loads(body)
        return str(j.get("error", {}).get("message", ""))[:100]
    except (ValueError, AttributeError):
        return ""


class PcAi:
    def __init__(self, keys=None, quota=None, http_client=None, log=print):
        self.keys = keys if keys is not None else load_keys()
        self.quota = quota or Quota()
        self.http = http_client or Http()
        self.log = log
        self.history = []                     # [(heard, reply)], oldest first
        self.nothink = set()                  # models that rejected the thinking config (sent without it from now on)
        self.have_keys = any(self.keys)

    def _mask(self, text):
        for k in self.keys:
            if k:
                text = text.replace(k, "***")
        return text

    def warm(self):
        self.http.warm(API_BASE)

    def _call(self, kind, models, make_body, timeout):
        """model x key fallback like the firmware, skipping rested pairs. Returns (model, resp bytes, ms, body).
        A model's own ttfb (gemtext.h) replaces `timeout`: no answer within it = next model (45 s rest). An HTTP 400 that
        mentions thinking is retried once on the same model with no thinking config (the only case with an extra call)."""
        t0 = time.time()
        attempts = 0
        reasons = []
        for mi, (model, style, ttfb) in enumerate(models):
            for slot, key in enumerate(self.keys):
                if not key or not self.quota.usable(kind, model, slot):
                    continue
                styles = [style]
                while styles:
                    cur = styles.pop(0)
                    if model in self.nothink:                 # learned: this model answered 400 to the thinking config
                        cur = 0
                    if attempts >= MAX_ATTEMPTS or time.time() - t0 > STAGE_DEADLINE_S:
                        raise PcAiError("%s: %s" % (kind, "; ".join(reasons) or "too many attempts"))
                    attempts += 1
                    body = make_body(cur)
                    ts = time.time()
                    try:
                        st, data = self.http.post(API_BASE, "/v1beta/models/%s:generateContent" % model, body,
                                                  {"x-goog-api-key": key, "Content-Type": "application/json"}, ttfb or timeout)
                    except (OSError, http.client.HTTPException) as e:
                        why = "%s %s" % (model, type(e).__name__)
                        self.log("  [PC-AI] %s: %s (%.1f s)" % (kind, why, time.time() - ts))
                        reasons.append(why)
                        self.quota.rest(kind, model, slot, REST_SOFT_S, False)
                        break
                    ms = (time.time() - ts) * 1000
                    if st == 200:
                        self.quota.clear(kind, model, slot)
                        if cur == 0 and style:
                            self.nothink.add(model)
                        return model, data, ms, body
                    msg = self._mask(_short(data))
                    why = "%s HTTP %d%s" % (model, st, (" " + msg) if msg else "")
                    self.log("  [PC-AI] %s key#%d: %s" % (kind, slot + 1, why))
                    if st == 400 and cur and b"think" in data.lower():       # this model dislikes the thinking config
                        self.log("  [PC-AI] %s: %s -> once more without thinking config" % (kind, model))
                        styles.append(0)
                        continue
                    reasons.append("%s %d" % (model, st))
                    if st == 429:
                        self.quota.rest(kind, model, slot, REST_429_S, True)
                    elif st in (403, 404):
                        self.quota.rest(kind, model, slot, REST_429_S, True)
                    else:
                        self.quota.rest(kind, model, slot, REST_SOFT_S, False)
        raise PcAiError("%s: %s" % (kind, "; ".join(reasons) or "no usable model/key (all resting)"))

    def _brain_once(self, models, wav, soul, hist):
        model, data, ms, _ = self._call("brain", models, lambda s: brain_body(wav, s, soul, hist), BRAIN_TIMEOUT_S)
        try:
            j = json.loads(data)
            parts = j["candidates"][0]["content"]["parts"]
            text = [p["text"] for p in parts if "text" in p][-1]
        except (ValueError, KeyError, IndexError, TypeError):
            raise PcAiError("brain: unreadable answer from %s" % model)
        parsed = parse_brain_reply(text)
        if not parsed:
            raise PcAiError("brain: no speech in answer from %s" % model)
        return parsed[0], parsed[1], model, ms

    def brain(self, wav, soul):
        """Fast lite models first. Only when a lite model says it did not hear anything, ONE big model gets a short try
        (its own ttfb); if that is slow or fails, the lite answer ("seni duyamadim") stands. Never a long wait."""
        hist = format_history(self.history)
        lite = [m for m in BRAIN_MODELS if "lite" in m[0]]
        big = [m for m in BRAIN_MODELS if "lite" not in m[0]]
        if not lite:
            return self._brain_once(big, wav, soul, hist)
        try:
            heard, reply, model, ms = self._brain_once(lite, wav, soul, hist)
        except PcAiError:
            return self._brain_once(big, wav, soul, hist)
        if (heard.strip() not in ("", "-") and reply != NOT_HEARD) or not big:
            return heard, reply, model, ms
        self.log("  [PC-AI] brain: %s did not hear it, one short try on %s" % (model, big[0][0]))
        try:
            h2, r2, m2, ms2 = self._brain_once(big[:1], wav, soul, hist)
            return h2, r2, m2, ms + ms2
        except PcAiError:
            return heard, reply, model, ms

    def tts(self, text, voice):
        """Returns (adpcm bytes, model, ms of the API call, encode ms, sample count)."""
        model, data, ms, _ = self._call("tts", TTS_MODELS, lambda s: tts_body((TTS_PREFIX if s else "") + text, voice), TTS_TIMEOUT_S)
        try:
            j = json.loads(data)
            inl = next(p["inlineData"] for p in j["candidates"][0]["content"]["parts"] if "inlineData" in p)
            raw = base64.b64decode(inl["data"])
            a, rate = decode_tts_audio(raw, inl.get("mimeType", ""))
        except (ValueError, KeyError, IndexError, TypeError, StopIteration):
            raise PcAiError("tts: unreadable audio from %s" % model)
        t = time.time()
        pcm = resample_box(a, rate)[: CLIP_MAX_BYTES * 2]
        if len(pcm) < PLAY_RATE // 4:
            raise PcAiError("tts: audio too short from %s" % model)
        adpcm = ima_encode(pcm)
        return adpcm, model, ms, (time.time() - t) * 1000, len(pcm)

    def run(self, wav, soul, voice):
        """wav: 16 bit mono PCM WAV bytes (16 kHz). Raises PcAiError (a TTS failure carries .heard / .reply so the caller can ask
        the dragon to speak the text itself without a second brain call). The conversation history is updated after the brain."""
        if not self.have_keys:
            raise PcAiError("no API key on the PC")
        r = AiResult()
        r.heard, r.reply, r.brain_model, r.brain_ms = self.brain(wav, soul)
        r.not_heard = r.heard == "-"
        if not r.not_heard:
            self.history = (self.history + [(r.heard, r.reply)])[-HIST_KEEP:]
        try:
            r.adpcm, r.tts_model, r.tts_ms, r.encode_ms, r.samples = self.tts(r.reply, voice)
        except PcAiError as e:
            e.heard, e.reply = r.heard, r.reply
            raise
        return r
