"""Deskbuddy - verify the exact Gemini HTTP requests the firmware sends (firmware/dragonbuddy/gemini.cpp).

What it does (about 4 API calls in total, no loops):
  1. GET /v1beta/models                       -> checks every model name used by the firmware exists
  2. TTS call                                  -> speech for a test sentence (that is the fake "recording")
  3. brain call                                -> the recording as 8 kHz 16 bit WAV (after the same mu-law
                                                  squeeze the firmware does) -> "DUYDUM: ... CEVAP: ..."
  4. TTS call with the brain's reply           -> speech, decoded exactly like the firmware does
The requests are byte-identical to the firmware's (same JSON layout, same HTTP/1.0 head); they are sent over a
plain TLS socket, not through a library. Keys are read from firmware/dragonbuddy/secrets.h and never printed.
Responses/requests (no keys inside) are saved in firmware/hosttest/data/ for the host tests (net_tests.cpp).

    python pc/gemini_check.py                 normal run
    python pc/gemini_check.py --probe         also call every TTS / brain model once (saves their replies)
"""
import audioop
import base64
import hashlib
import io
import json
import os
import re
import socket
import ssl
import sys
import time
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
FW = os.path.join(HERE, "..", "firmware", "dragonbuddy")
DATA = os.path.join(HERE, "..", "firmware", "hosttest", "data")
HOST = "generativelanguage.googleapis.com"
PLAY_RATE = 12000


# ------------------------------------------------------------ constants shared with the firmware
def read(path):
    return open(os.path.join(FW, path), encoding="utf-8").read()


def c_unescape(s):
    return re.sub(r'\\(["\\n])', lambda m: {"n": "\n", '"': '"', "\\": "\\"}[m.group(1)], s)


GT = read("gemtext.h")


def gdef(name):
    return c_unescape(re.search(r"#define\s+" + name + r'\s+"((?:[^"\\]|\\.)*)"', GT).group(1))


PERSONA = gdef("GEM_PERSONA")
RULES, HIST_PRE, USER_LINE = gdef("GEM_RULES"), gdef("GEM_HIST_PRE"), gdef("GEM_USER_LINE")
TTS_PREFIX = gdef("GEM_TTS_PREFIX")
MAX_TOKENS = int(re.search(r"#define\s+GEM_MAX_OUT_TOKENS\s+(\d+)", GT).group(1))


def model_table(name):
    blk = GT[GT.index(name + "[]"):]
    blk = blk[:blk.index("};")]
    return [(m.group(1), int(m.group(2))) for m in re.finditer(r'\{"([^"]+)",\s*(\d+)(?:,\s*\d+)?\}', blk)]


BRAIN, TTS = model_table("GEM_BRAIN"), model_table("GEM_TTS")
VOICE = re.search(r"GEM_VOICE_LIST\s+\"([^\"]+)\"", GT).group(1)

sec = read("secrets.h")
KEYS = []
for n in ("GEMINI_API_KEY", "GEMINI_API_KEY_2", "GEMINI_API_KEY_3"):
    m = re.search(r'#define\s+' + n + r'\s+"([^"]*)"', sec)
    if m and len(m.group(1)) > 10:
        KEYS.append(m.group(1))
if not KEYS:
    sys.exit("No key in secrets.h")


def mask(text):
    for k in KEYS:
        text = text.replace(k, "***")
    return text


# ------------------------------------------------------------ request bodies (same layout as streamdec.cpp)
def esc(s):
    return json.dumps(s, ensure_ascii=False)[1:-1]


def brain_head(history=None):
    system = PERSONA + "\n\n" + RULES + (("\n\n" + HIST_PRE + history) if history else "")
    return ('{"systemInstruction":{"parts":[{"text":"' + esc(system) + '"}]},"contents":[{"role":"user","parts":[{"text":"'
            + esc(USER_LINE) + '"},{"inlineData":{"mimeType":"audio/wav","data":"')


def brain_tail(style, max_tokens=MAX_TOKENS):
    t = {0: "", 1: ',"thinkingConfig":{"thinkingLevel":"minimal"}', 2: ',"thinkingConfig":{"thinkingBudget":0}',
         3: ',"thinkingConfig":{"thinkingLevel":"low"}'}[style]
    return '"}}]}],"generationConfig":{"maxOutputTokens":%d%s}}' % (max_tokens, t)


def tts_body(text, voice=VOICE):
    return ('{"contents":[{"parts":[{"text":"' + esc(text) + '"}]}],"generationConfig":{"responseModalities":["AUDIO"],'
            '"speechConfig":{"voiceConfig":{"prebuiltVoiceConfig":{"voiceName":"' + esc(voice) + '"}}}}}')


def wav16(pcm, rate):
    b = io.BytesIO()
    with wave.open(b, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate); w.writeframes(pcm)
    return b.getvalue()


def mulaw_roundtrip_pcm(pcm):
    """What the firmware does to a recording: stored as mu-law, expanded again while sending."""
    return audioop.ulaw2lin(audioop.lin2ulaw(pcm, 2), 2)


def brain_body(pcm8k, style, history=None):
    """pcm8k: 16 bit mono PCM at 8 kHz. Returns the full request body (bytes)."""
    wav = wav16(mulaw_roundtrip_pcm(pcm8k), 8000)
    return (brain_head(history) + base64.b64encode(wav).decode() + brain_tail(style)).encode("utf-8")


# ------------------------------------------------------------ HTTP
def http_head(model, key, n):
    return (f"POST /v1beta/models/{model}:generateContent HTTP/1.0\r\nHost: {HOST}\r\nx-goog-api-key: {key}\r\n"
            f"Content-Type: application/json\r\nContent-Length: {n}\r\nConnection: close\r\n\r\n").encode()


def request(raw_head, body, timeout=60):
    t0 = time.time()
    s = socket.create_connection((HOST, 443), timeout=15)
    s = ssl.create_default_context().wrap_socket(s, server_hostname=HOST)
    s.settimeout(timeout)
    s.sendall(raw_head + body)
    chunks = []
    while True:
        c = s.recv(65536)
        if not c:
            break
        chunks.append(c)
    data = b"".join(chunks)
    head, _, rest = data.partition(b"\r\n\r\n")
    line = head.split(b"\r\n")[0].decode()
    return int(line.split()[1]), time.time() - t0, head, rest


def post_model(model, key_idx, body):
    return request(http_head(model, KEYS[key_idx], len(body)), body)


def get_models(ki=0):
    k = KEYS[ki]
    raw = (f"GET /v1beta/models?pageSize=200 HTTP/1.0\r\nHost: {HOST}\r\nx-goog-api-key: {k}\r\nConnection: close\r\n\r\n").encode()
    st, dt, _, body = request(raw, b"")
    return st, dt, body


def tts_pcm(body):
    """Decode a TTS response body the simple way (reference for the C++ decoder)."""
    j = json.loads(body)
    d = j["candidates"][0]["content"]["parts"][0]["inlineData"]
    raw = base64.b64decode(d["data"])
    if raw[:4] == b"RIFF":
        w = wave.open(io.BytesIO(raw))
        return w.readframes(w.getnframes()), w.getframerate(), d["mimeType"]
    m = re.search(r"rate=(\d+)", d["mimeType"])
    return raw, int(m.group(1)) if m else 24000, d["mimeType"]


def save(name, data):
    os.makedirs(DATA, exist_ok=True)
    open(os.path.join(DATA, name), "wb").write(data)


def call_with_fallback(table, make_body, label):
    """model x key fallback like the firmware: returns (model, key#, status, latency, body)"""
    for model, style in table:
        for ki in range(len(KEYS)):
            body = make_body(style)
            st, dt, head, rest = post_model(model, ki, body)
            txt = mask(rest[:200].decode(errors="replace").replace("\n", " "))
            print(f"  {label:5s} {model:30s} key#{ki + 1} -> {st}  {dt:5.2f}s  body {len(body)} B, reply {len(rest)} B")
            if st == 200:
                return model, style, ki, st, dt, body, rest
            print("        ", txt[:160])
            if st not in (429, 500, 503, 504):
                break
    return None


def main():
    probe = "--probe" in sys.argv
    print("1) model list")
    st, dt, body = get_models()
    names = {m["name"].split("/")[-1] for m in json.loads(body)["models"]}
    print(f"  GET /v1beta/models -> {st} {dt:.2f}s, {len(names)} models")
    for ki in range(1, len(KEYS)):
        st2, dt2, _ = get_models(ki)
        print(f"  key#{ki + 1}: GET /v1beta/models -> {st2} {dt2:.2f}s")
    for n, _ in BRAIN + TTS:
        print(f"  {n:32s} {'ok' if n in names else 'MISSING'}")

    print("2) TTS for the test 'recording'")
    spoken = "Merhaba ejderha, bugün hava nasıl olacak? Bana çok kısa bir fıkra anlatır mısın?"
    r = call_with_fallback(TTS, lambda s: tts_body((TTS_PREFIX if s else "") + spoken).encode("utf-8"), "tts")
    if not r:
        sys.exit("TTS failed")
    pcm24, rate, mime = tts_pcm(r[6])
    print(f"  mime={mime} rate={rate} samples={len(pcm24) // 2} ({len(pcm24) / 2 / rate:.1f}s)")
    pcm8, _ = audioop.ratecv(pcm24, 2, 1, rate, 8000, None)
    save("rec_8k.wav", wav16(pcm8, 8000))
    save("tts_resp_a.json", r[6])

    print("3) brain call with the recording (mu-law squeezed, 8 kHz 16 bit WAV)")
    for st_ in (0, 1, 2, 3):
        save(f"brain_req_think{st_}.json", brain_body(pcm8, st_))
    hist_body = brain_body(pcm8, 2, 'Kullanici: "Selam"\nEjderha: Merhaba!\\ \u00e7\u0131ld\u0131rm\u0131\u015f \u2603')
    save("brain_req_history.json", hist_body)
    rb = call_with_fallback(BRAIN, lambda s: brain_body(pcm8, s), "brain")
    if not rb:
        sys.exit("brain failed")
    model, style, ki, _, dt, body, resp = rb
    save("brain_resp.json", resp)
    j = json.loads(resp)
    text = j["candidates"][0]["content"]["parts"][-1]["text"]
    print(f"  {model} key#{ki + 1} {dt:.2f}s: {text!r}")
    reply = text.split("CEVAP:")[-1].strip() if "CEVAP:" in text else text.strip()

    print("4) TTS for the reply")
    r2 = call_with_fallback(TTS, lambda s: tts_body((TTS_PREFIX if s else "") + reply).encode("utf-8"), "tts")
    if r2:
        pcm, rate2, mime2 = tts_pcm(r2[6])
        print(f"  mime={mime2} rate={rate2} {len(pcm) / 2 / rate2:.1f}s of speech, reply body {len(r2[6])} B")
        save("tts_resp_b.json", r2[6])
        save("tts_reply_text.txt", reply.encode("utf-8"))

    if probe:
        print("5) probe: every TTS model once")
        for i, (m, _) in enumerate(TTS):
            st, dt, head, rest = post_model(m, 0, tts_body("Merhaba!").encode("utf-8"))
            info = ""
            if st == 200:
                try:
                    p, rt, mm = tts_pcm(rest)
                    info = f"mime={mm} rate={rt} {len(p) / 2 / rt:.1f}s"
                    save(f"tts_probe_{i}.json", rest)
                except Exception as e:
                    info = "parse error " + str(e)
            else:
                info = mask(rest[:160].decode(errors="replace").replace("\n", " "))
            print(f"  {m:32s} {st} {dt:.2f}s {info}")
    print("done")


if __name__ == "__main__":
    main()
