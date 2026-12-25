"""Deskbuddy - temporary PC microphone.

The PC records you, detects the end of speech, and (default) does the AI itself: Gemini brain + speech on this PC
(pc/dragon_ai.py), then sends the finished speech clip (IMA ADPCM) to the dragon's speaker (POST /play). Much faster than
letting the ESP32 do TLS + Gemini. If the PC side fails (network, quota, ...) the old path is used: the 8 kHz recording goes to
the dragon's /audio and it thinks itself. --device-ai forces the old path.

Run:   python pc_mic.py                 (finds the dragon at deskbuddy.local)
       python pc_mic.py 192.168.1.50    (or give the IP shown on the dragon's screen)
       python pc_mic.py --list-mics      (list PC input devices)
       python pc_mic.py --keys           (old mode: Enter = start, Enter = stop)
       python pc_mic.py --device-ai      (the dragon does brain + speech itself, like before)
Then:  hold a finger still on the dragon's eye page for ~0.5 s (the pupils get big), lift it and talk.
       The script detects when you stop speaking and sends the recording by itself (tap the eyes to cancel).
       It polls GET /ptt on the dragon.
Default microphone: first input device with "Realtek" in its name.
Link: if the dragon is plugged in by USB, everything goes over the cable (pc/serial_link.py, no polling: the dragon pushes
       button / listen events); otherwise, or when the cable drops, over WiFi. One line says which: "Baglanti: USB kablo" / "WiFi".
       --no-usb = WiFi only, --port COM6 = pick the port, --verbose = print the dragon's log text (always saved to pc/serial_log.txt).
       Flashing: create the file pc/.release_serial (the port is closed within ~0.5 s, WiFi takes over), delete it when done.
Needs: pip install sounddevice numpy pyserial
"""
import io
import argparse
import json
import msvcrt
import os
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
import wave
import webbrowser
winreg = None
try:
    import winreg
except ImportError:
    pass

import numpy as np
try:
    import sounddevice as sd
except (ImportError, OSError):          # tests without audio hardware / drivers
    sd = None

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
try:
    import serial_link
except Exception as _e:                  # noqa: BLE001 - USB is optional, WiFi keeps working
    serial_link = None
    print(f"(serial_link yuklenemedi: {_e}; sadece WiFi)")
try:
    import dragon_ai
except Exception as _e:                  # noqa: BLE001 - a broken helper must never stop the old path
    dragon_ai = None
    print(f"(dragon_ai yuklenemedi: {_e}; sadece ejderha-AI yolu kullanilacak)")

REC_RATE = 16000          # recorded at this rate
SEND_RATE = 8000          # sent to the dragon at this rate (16-bit mono WAV)
DEFAULT_MIC_HINT = "realtek"

# ---- deck page (dragon's 3 app icons) -> actions on this PC. Leave "" for auto-detect, or set by hand. ----
CLAUDE_APP_ID = ""        # Start-menu AppUserModelID, e.g. "Claude_pzs8sxrjxfjjc!Claude" (auto: Get-StartApps)
CLAUDE_EXE = ""           # or a full path to claude.exe (used when no app id is found)
CLAUDE_FALLBACK_URL = "https://claude.ai/new"
INSTAGRAM_URL = "https://www.instagram.com/erendevelops/"
SPOTIFY_EXE = ""          # full path to Spotify.exe (auto: %APPDATA%\\Spotify\\Spotify.exe)
SPOTIFY_FALLBACK_URL = "https://open.spotify.com"
DECK_NAMES = ("Claude", "Instagram", "Spotify")


def _protocol_registered(name):
    if winreg is None:
        return False
    try:
        winreg.CloseKey(winreg.OpenKey(winreg.HKEY_CLASSES_ROOT, name))
        return True
    except OSError:
        return False


def _find_start_app_id(pattern):
    """AppUserModelID of a Start-menu app whose name matches (read-only PowerShell query), or ''."""
    try:
        out = subprocess.run(
            [os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "WindowsPowerShell", "v1.0", "powershell.exe"),
             "-NoProfile", "-Command",
             f"Get-StartApps | Where-Object Name -eq '{pattern}' | Select-Object -First 1 -ExpandProperty AppID"],
            capture_output=True, text=True, timeout=15).stdout.strip()
        return out.splitlines()[0].strip() if out else ""
    except (OSError, subprocess.SubprocessError):
        return ""


def resolve_deck(deck_id, app_id_lookup=_find_start_app_id, protocol_ok=_protocol_registered, exists=os.path.exists):
    """Decide HOW to open a deck app, without launching. Returns (kind, target); kind is
    'appid' | 'exe' | 'protocol' | 'url'."""
    if deck_id == 0:
        app_id = CLAUDE_APP_ID or app_id_lookup("Claude")
        if app_id:
            return "appid", app_id
        if CLAUDE_EXE and exists(CLAUDE_EXE):
            return "exe", CLAUDE_EXE
        exe = os.path.join(os.environ.get("LOCALAPPDATA", ""), "AnthropicClaude", "claude.exe")
        if exists(exe):
            return "exe", exe
        return "url", CLAUDE_FALLBACK_URL
    if deck_id == 1:
        return "url", INSTAGRAM_URL
    if deck_id == 2:
        if protocol_ok("spotify"):
            return "protocol", "spotify:"
        exe = SPOTIFY_EXE or os.path.join(os.environ.get("APPDATA", ""), "Spotify", "Spotify.exe")
        if exists(exe):
            return "exe", exe
        app_id = app_id_lookup("Spotify")
        if app_id:
            return "appid", app_id
        return "url", SPOTIFY_FALLBACK_URL
    return None


def run_deck_action(deck_id):
    """Open the app / page for a deck icon. Safe to call from any thread; never raises."""
    name = DECK_NAMES[deck_id] if 0 <= deck_id < len(DECK_NAMES) else str(deck_id)
    try:
        r = resolve_deck(deck_id)
        if r is None:
            print(f"deck: bilinmeyen dugme {deck_id}")
            return
        kind, target = r
        if kind == "appid":
            os.startfile("shell:AppsFolder\\" + target)      # starts it, or focuses it if already running
        elif kind in ("exe", "protocol"):
            os.startfile(target)
        else:
            webbrowser.open(target)
        print(f"deck: {name} acildi")
    except Exception as e:
        print(f"deck: {name} acilamadi: {e}")


def start_deck_action(deck_id):
    threading.Thread(target=run_deck_action, args=(deck_id,), daemon=True).start()


class DeckWatcher:
    """Feed it every /ptt reply's (deck, dseq). The first dseq seen is only remembered (an old click from before
    this script started must not fire); every later change runs the action in a background thread."""

    def __init__(self, action=start_deck_action):
        self.last = None
        self.action = action

    def feed(self, deck, dseq):
        if deck is None or dseq is None:
            return
        if self.last is None:
            self.last = dseq
        elif dseq != self.last:
            fire = 0 < (dseq - self.last) < 1000        # a smaller number = the dragon rebooted: just resync
            self.last = dseq
            if fire:
                self.action(deck)


def list_input_devices():
    for i, device in enumerate(sd.query_devices()):
        if device["max_input_channels"] > 0:
            print(f"{i}: {device['name']}")


def select_input_device(hint):
    devices = sd.query_devices()
    if str(hint).isdigit():
        index = int(hint)
        if index < len(devices) and devices[index]["max_input_channels"] > 0:
            return index
    else:
        needle = hint.casefold()
        for i, device in enumerate(devices):
            if device["max_input_channels"] > 0 and needle in device["name"].casefold():
                return i
    print(f"Giris mikrofonu bulunamadi: {hint}")
    print("Kullanilabilir mikrofonlar:")
    list_input_devices()
    sys.exit(2)


def find_dragon(name):
    name = name.strip().rstrip("\\/")
    host, sep, port = name.partition(":")
    try:
        return socket.gethostbyname(host) + sep + port
    except OSError:
        print(f"'{name}' bulunamadi. Ejderhanin ekraninin altinda yazan IP'yi ver:")
        print("    python pc_mic.py 192.168.x.x")
        sys.exit(1)


def call_bytes(ip, method, path, data=None, timeout=10, ctype="audio/wav"):
    if not isinstance(ip, str):                      # a serial_link.DragonLink: USB first, WiFi as fallback
        return ip.call_bytes(method, path, data, timeout, ctype)
    req = urllib.request.Request(f"http://{ip}{path}", data=data, method=method)
    if data is not None:
        req.add_header("Content-Type", ctype)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read()


def call(ip, method, path, data=None, timeout=10):
    return call_bytes(ip, method, path, data, timeout).decode(errors="replace").strip()


HP_HZ = 80.0                          # high-pass corner: removes DC, desk rumble, handling noise
TARGET_PEAK = 0.708                   # -3 dBFS
MAX_GAIN = 20.0
LIMIT_KNEE = 0.85
LAST_RECORDING = os.path.join(os.path.dirname(os.path.abspath(__file__)), "last_recording.wav")


def _highpass(a, rate=REC_RATE, hz=HP_HZ):
    try:
        from scipy.signal import butter, sosfilt
        return sosfilt(butter(2, hz, "highpass", fs=rate, output="sos"), a).astype(np.float32)
    except ImportError:               # no scipy: DC blocker with the same corner, plain loop
        r = float(np.exp(-2 * np.pi * hz / rate))
        out = np.empty_like(a)
        x1 = y1 = 0.0
        for i, x in enumerate(a.tolist()):
            y1 = x - x1 + r * y1
            x1 = x
            out[i] = y1
        return out


def soft_limit(a, knee=LIMIT_KNEE):
    """Linear below the knee, smooth tanh curve above it, never beyond +-1 (no hard clipping)."""
    m = np.abs(a)
    over = m > knee
    if not over.any():
        return a
    out = a.copy()
    out[over] = np.sign(a[over]) * (knee + (1 - knee) * np.tanh((m[over] - knee) / (1 - knee)))
    return out


def clean_audio(samples):
    """16 kHz float mono -> (cleaned float32, gain): DC + 80 Hz high-pass, peak normalised to about -3 dBFS (gain capped at
    MAX_GAIN, the peak is the 99.9th percentile so one click does not decide), soft limited."""
    if isinstance(samples, list):
        samples = np.concatenate(samples)[:, 0] if samples else np.zeros(0, np.float32)
    a = np.asarray(samples, dtype=np.float32).copy()
    if not len(a):
        return a, 1.0
    a -= a.mean()
    a = _highpass(a)
    peak = float(np.percentile(np.abs(a), 99.9))
    gain = 1.0 if peak < 1e-4 else min(MAX_GAIN, TARGET_PEAK / peak)
    return soft_limit(a * gain), gain


def _pcm16(a):
    return (np.clip(a, -1, 1) * 32767).astype("<i2")


def _wav_bytes(pcm, rate):
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm.tobytes())
    return buf.getvalue()


def _prepare(samples, announce, save):
    a, gain = clean_audio(samples)
    if announce and len(a):
        print(f"  kazanc x{gain:.1f}")
    wav16 = _wav_bytes(_pcm16(a), REC_RATE)
    if save and len(a):
        try:
            with open(LAST_RECORDING, "wb") as f:
                f.write(wav16)
        except OSError:
            pass
    return a, wav16


def to_wav(samples, announce=True):
    """Cleaned (see clean_audio) 16 kHz -> 8 kHz 16 bit WAV for the dragon's own AI path. Returns (wav bytes, seconds).
    The 16 kHz version is saved to pc/last_recording.wav."""
    a, _ = _prepare(samples, announce, True)
    a = a[: len(a) // 2 * 2].reshape(-1, 2).mean(axis=1)        # 16 kHz -> 8 kHz
    return _wav_bytes(_pcm16(a), SEND_RATE), len(a) / SEND_RATE


def to_wav16(samples, announce=True):
    """Cleaned 16 kHz WAV for the PC-side brain (better recognition). Returns (wav bytes, seconds). Saved to pc/last_recording.wav."""
    a, wav = _prepare(samples, announce, True)
    return wav, len(a) / REC_RATE


# ---- voice activity detection (sample-count based, so it is testable offline) ----
FRAME = REC_RATE * 30 // 1000        # 30 ms frames
CALIB_FRAMES = 8                     # first ~250 ms = noise floor estimate
NOISE_MULT = 3.0                     # speech = frame RMS above max(noise * 3, ABS_FLOOR)
ABS_FLOOR = 0.012                    # float RMS (about -38 dBFS)
START_MS = 250                       # speech needed before we count it as "started"
END_SILENCE_MS = 900                 # silence after speech that ends the recording
HARD_CAP_S = 10.0                    # never record longer than this
NO_SPEECH_S = 6.0                    # no speech started within this: cancel
PRE_ROLL_MS = 200                    # kept before the first speech
POST_ROLL_MS = 250                   # kept after the last speech


class Vad:
    """Feed it 30 ms frame RMS values with feed(rms). Returns None (keep going), 'stop' or 'cancel'."""

    def __init__(self, max_s=HARD_CAP_S):
        self.i = 0                    # frames seen
        self.noise = 0.0
        self.max_frames = int(min(max_s, HARD_CAP_S) * 1000 / 30)
        self.started = False
        self.run_start = None         # frame index where the current speech run began
        self.run_frames = 0           # speech frames in the current run (pre-start)
        self.gap = 0                  # silent frames since the last speech frame
        self.first = None             # first speech frame (set when started)
        self.last = None              # last speech frame
        self.level = 0.0

    def threshold(self):
        return max(self.noise * NOISE_MULT, ABS_FLOOR)

    def feed(self, rms):
        i = self.i
        self.i += 1
        self.level = rms
        if i < CALIB_FRAMES:
            self.noise = (self.noise * i + rms) / (i + 1)
            return None
        speech = rms > self.threshold()
        if not speech and self.gap > 2:                      # slowly follow the noise floor while quiet
            self.noise = 0.98 * self.noise + 0.02 * min(rms, self.noise * 2 + 1e-4)
        if speech:
            self.gap = 0
            self.last = i
            if not self.started:
                if self.run_start is None:
                    self.run_start = i
                self.run_frames += 1
                if self.run_frames * 30 >= START_MS:
                    self.started = True
                    self.first = self.run_start
        else:
            self.gap += 1
            if not self.started and self.gap * 30 > 300:     # speech run broken: start over
                self.run_start, self.run_frames = None, 0
        if self.started and self.gap * 30 >= END_SILENCE_MS:
            return "stop"
        if self.i >= self.max_frames:
            return "stop" if self.started else "cancel"
        if not self.started and self.i * 30 >= NO_SPEECH_S * 1000:
            return "cancel"
        return None

    def trim_range(self, n_samples):
        """(start, end) sample indices to keep: 200 ms pre-roll, 250 ms post-roll."""
        s = max(0, self.first * FRAME - REC_RATE * PRE_ROLL_MS // 1000)
        e = min(n_samples, (self.last + 1) * FRAME + REC_RATE * POST_ROLL_MS // 1000)
        return s, e


def frame_rms(block):
    return float(np.sqrt(np.mean(np.square(block)))) if len(block) else 0.0


def run_vad(samples, max_s=HARD_CAP_S):
    """Offline helper: returns (decision, vad). decision is 'stop', 'cancel' or None (ran out of audio)."""
    v = Vad(max_s)
    for k in range(len(samples) // FRAME):
        d = v.feed(frame_rms(samples[k * FRAME:(k + 1) * FRAME]))
        if d:
            return d, v
    return None, v


def wait_enter(limit_s=None, stop_on_interrupt=False):
    """True when Enter is pressed, False when limit_s runs out."""
    t0 = time.time()
    try:
        while True:
            if msvcrt.kbhit() and msvcrt.getwch() in "\r\n":
                return True
            if limit_s is not None and time.time() - t0 > limit_s:
                return False
            time.sleep(0.02)
    except KeyboardInterrupt:
        if stop_on_interrupt:
            return True
        raise


def send_recording(ip, samples, max_bytes=None, announce=True):
    """Convert + POST. Returns True when the dragon accepted it."""
    if len(samples) < REC_RATE * 0.3:
        print("Cok kisa, iptal.")
        cancel_dragon(ip)
        return False
    wav, secs = to_wav(samples, announce)
    for attempt in (0, 1):
        print(f"Kayit: {secs:.2f} sn, {len(wav)} byte")
        try:
            print("Kayit ejderhaya gonderiliyor...")
            call(ip, "POST", "/audio", wav, timeout=40)
            print(f"Gonderildi ({secs:.1f} sn).")
            return True
        except urllib.error.HTTPError as e:
            detail = e.read().decode(errors="replace").strip()
            if e.code == 413 and attempt == 0 and max_bytes:
                print("Kayit cok uzun, kisaltip tekrar deniyorum...")
                keep = int((max_bytes - 44) / 2 / SEND_RATE * REC_RATE) - REC_RATE // 5
                samples = samples[: max(keep, REC_RATE)]
                time.sleep(1.0)
                wav, secs = to_wav(samples, False)
                continue
            print(f"Ejderha kaydi reddetti: HTTP {e.code} {detail}")
            return False
        except OSError as e:
            print(f"Gonderilemedi: {e}")
            return False
    return False


def cancel_dragon(ip):
    try:
        call(ip, "POST", "/cancel", b"", timeout=3)
    except OSError:
        pass


def set_dragon_state(ip, body):
    try:
        call(ip, "POST", "/state", body.encode(), timeout=3)
        return True
    except (OSError, ValueError):
        return False


class Prep:
    """Runs while the user is still talking: fetches the dragon's active soul + voice and opens the TLS connection to
    Gemini, so none of that adds latency after the end of speech."""

    def __init__(self, ip, ai):
        self.ip, self.ai = ip, ai
        self.soul = None
        self.voice = None
        self.api = 0
        self.t = threading.Thread(target=self._run, daemon=True)
        self.t.start()

    def _run(self):
        try:
            self.ai.warm()
        except Exception:                # noqa: BLE001
            pass
        st = poll_status(self.ip)
        if st:
            self.api = int(st.get("api", 0) or 0)
            self.voice = st.get("voice")
        try:
            self.soul = call_bytes(self.ip, "GET", "/soul", timeout=4).decode("utf-8")
        except (OSError, ValueError):
            self.soul = None

    def result(self, wait=3.0):
        self.t.join(wait)
        return self


def fallback_soul():
    try:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from make_soul_header import ROOT, soul_text
        return soul_text(ROOT / "SOUL.md")
    except Exception:                    # noqa: BLE001
        return ""


def pc_ai_job(ip, samples, ai, prep, t_end, max_bytes=None):
    """The default path, runs in a worker thread: tell the dragon it is thinking, brain + speech here, upload the clip.
    Any PC-side failure falls back to the old path (dragon does it itself). Returns a short result string (for tests)."""
    prep.result()
    if prep.api < 2:
        print("(ejderhanin yazilimi /play bilmiyor: eski yol kullaniliyor)")
        return "old-firmware" if send_recording(ip, samples, max_bytes) else "failed"
    set_dragon_state(ip, "thinking")
    soul = prep.soul if prep.soul else fallback_soul()
    voice = prep.voice if prep.voice in dragon_ai.VOICES else dragon_ai.VOICES[0]
    wav, secs = to_wav16(samples)
    print(f"Kayit: {secs:.2f} sn -> PC'de dusunuyorum...")
    try:
        res = ai.run(wav, soul, voice)
    except dragon_ai.PcAiError as e:
        print(f"PC-AI basarisiz: {e}")
        reply = getattr(e, "reply", None)
        if reply:                        # the brain worked, only the speech failed: let the dragon speak the text itself
            print("  ejderha kendi sesiyle konusacak (/say)")
            try:
                call(ip, "POST", "/say", reply.encode("utf-8")[:250], timeout=10)
                return "say"
            except OSError as e2:
                print(f"  /say olmadi: {e2}")
                set_dragon_state(ip, "idle")
                return "failed"
        print("  eski yola geciliyor: kayit ejderhaya gidiyor (/audio)")
        ok = send_recording(ip, samples, max_bytes, announce=False)
        if not ok:
            set_dragon_state(ip, "idle")
        return "audio" if ok else "failed"
    body = dragon_ai.play_body(res.heard, res.reply, res.adpcm)
    t_up = time.time()
    try:
        call_bytes(ip, "POST", "/play", body, timeout=20, ctype="application/octet-stream")
    except urllib.error.HTTPError as e:
        print(f"Ejderha klibi reddetti: HTTP {e.code} {e.read().decode(errors='replace').strip()}")
        set_dragon_state(ip, "idle")
        return "rejected"
    except OSError as e:
        print(f"Klip gonderilemedi: {e}")
        set_dragon_state(ip, "idle")
        return "failed"
    now = time.time()
    print(f"  duyduk : {res.heard}")
    print(f"  cevap  : {res.reply}")
    print(f"  sureler: beyin {res.brain_ms:.0f} ms ({res.brain_model}) | ses {res.tts_ms:.0f} ms ({res.tts_model}) | "
          f"kodlama {res.encode_ms:.0f} ms | yukleme {(now - t_up) * 1000:.0f} ms | konusma bitisinden sese kadar {(now - t_end):.2f} s "
          f"({len(res.adpcm)} byte, {res.samples / dragon_ai.PLAY_RATE:.1f} sn ses)\n")
    return "play"


DECK_WATCHER = DeckWatcher()


def poll_ptt(ip):
    """Returns (listen, seq) or None when the dragon is not reachable. Also feeds the deck watcher."""
    if not isinstance(ip, str):
        return ip.poll_ptt(DECK_WATCHER)
    try:
        d = json.loads(call(ip, "GET", "/ptt", timeout=1.5))
        if "dseq" in d:
            DECK_WATCHER.feed(int(d.get("deck", 0)), int(d["dseq"]))
        return int(d.get("listen", 0)), int(d.get("seq", 0))
    except (OSError, ValueError):
        return None


def poll_status(ip):
    try:
        return json.loads(call(ip, "GET", "/status", timeout=2))
    except (OSError, ValueError):
        return None


def open_mic_stream(mic_id, callback):
    return sd.InputStream(samplerate=REC_RATE, channels=1, dtype="float32", device=mic_id, blocksize=FRAME,
                          callback=lambda d, f, tt, st: callback(d[:, 0].copy()))


def ptt_loop(ip, mic_id, max_s, open_stream=None, poll_s=0.08, max_bytes=None, ai=None, stop_event=None, jobs=None):
    """Hands-free: the dragon (finger held ~0.5 s on its eye page) says listen=1, we record, detect the end
    of speech ourselves and upload. open_stream(callback) can be replaced for tests.
    ai = dragon_ai.PcAi(): do the AI on this PC (None = old path: the dragon does it). stop_event / jobs: for tests."""
    open_stream = open_stream or (lambda cb: open_mic_stream(mic_id, cb))
    print("\nEjderhanin goz sayfasina parmagini ~0.5 sn basili tut (gozler buyur), sonra birak ve konus.")
    print("Konusmayi bitirince otomatik algilanir. Iptal icin gozlere bir kez dokun. Cikmak icin Ctrl+C.\n")
    import queue
    q = queue.Queue()
    stream = None
    vad = None
    pieces = []
    rec_seq = None
    done_seq = None                  # seq already handled (uploaded / cancelled): wait for a new one
    reachable = True
    watching = False
    watch_t0 = 0.0
    last_state = None
    seen_busy = False
    next_status = 0.0
    next_retry = 0.0
    next_meter = 0.0
    ai_busy = threading.Event()      # a PC-AI job is running in its thread (the main loop keeps polling /ptt meanwhile)
    prep = None

    def stop_stream():
        nonlocal stream
        if stream is not None:
            try:
                stream.stop()
                stream.close()
            except Exception:
                pass
            stream = None

    def finish(decision):
        """decision: 'stop' | 'cancel' | 'abort' (device cancelled / lost) | 'toolong'"""
        nonlocal vad, pieces, rec_seq, done_seq, watching, watch_t0, last_state, seen_busy, next_status, prep
        t_end = time.time()
        stop_stream()
        data = np.concatenate(pieces) if pieces else np.zeros(0, np.float32)
        v, seq = vad, rec_seq
        vad, pieces, rec_seq = None, [], None
        done_seq = seq
        print()
        if decision == "cancel":
            print("ses duyulmadi")
            cancel_dragon(ip)
        elif decision == "abort":
            print("Kayit iptal edildi.")
        else:
            s0, e0 = v.trim_range(len(data))
            seg = data[s0:e0]
            if ai is not None and len(seg) >= REC_RATE * 0.3 and prep is not None:
                pp = prep

                def job():
                    try:
                        pc_ai_job(ip, seg, ai, pp, t_end, max_bytes)
                    except Exception as e:           # noqa: BLE001 - never let the worker die silently
                        print(f"PC-AI hatasi: {e}")
                        set_dragon_state(ip, "idle")
                    finally:
                        ai_busy.clear()
                ai_busy.set()
                th = threading.Thread(target=job, daemon=True)
                if jobs is not None:
                    jobs.append(th)
                th.start()
            elif send_recording(ip, seg, max_bytes):
                watching, watch_t0, last_state, seen_busy, next_status = True, time.time(), None, False, 0.0
        prep = None

    try:
        while not (stop_event is not None and stop_event.is_set()):
            t = time.time()
            if not reachable and t < next_retry:
                time.sleep(0.05)
                continue
            p = poll_ptt(ip)
            if p is None:
                if reachable:
                    print("(ejderhaya ulasilamiyor, her 2 sn'de bir tekrar denenecek...)")
                reachable = False
                next_retry = time.time() + 2.0
                if vad is not None:
                    finish("abort")
                watching = False
                continue
            if not reachable:
                reachable = True
                print("Ejderha tekrar baglandi.")
            listen, seq = p

            if vad is not None and (not listen or seq != rec_seq):
                finish("abort")                                  # cancelled on the dragon
            if listen and vad is None and seq != done_seq and not ai_busy.is_set():
                pieces = []
                q.queue.clear()
                try:
                    stream = open_stream(q.put)
                    stream.start()
                    vad, rec_seq, watching = Vad(max_s), seq, False
                    prep = Prep(ip, ai) if ai is not None else None
                    print("dinliyor... konus (bitince kendim anlarim)")
                except Exception as e:
                    stop_stream()
                    print(f"Mikrofon acilamadi: {e}")
                    done_seq = seq

            if vad is not None:                                  # process the audio that arrived
                decision = None
                while decision is None and not q.empty():
                    blk = q.get()
                    pieces.append(blk)
                    decision = vad.feed(frame_rms(blk))
                    if time.time() >= next_meter:
                        next_meter = time.time() + 0.2
                        bar = "#" * min(30, int(vad.level * 300))
                        state = "konusuyor" if vad.started else "bekliyor "
                        print(f"\r  [{state}] {bar:<30}", end="", flush=True)
                if decision:
                    finish(decision)

            if watching and time.time() >= next_status:
                next_status = time.time() + 0.4
                st = poll_status(ip)
                if st:
                    state = st.get("state")
                    if state != last_state:
                        print(f"  ejderha: {state}")
                        last_state = state
                    if state in ("thinking", "speaking"):
                        seen_busy = True
                    done = seen_busy and state in ("idle", "error")
                    if done or time.time() - watch_t0 > 90:
                        watching = False
                        if st.get("heard"):
                            print(f"  duyduk : {st['heard']}")
                        if st.get("reply"):
                            print(f"  cevap  : {st['reply']}")
                        if st.get("error") and state == "error":
                            print(f"  hata   : {st['error']}")
                        print()
            if hasattr(ip, "wait"):
                ip.wait(poll_s)                                  # USB: wakes at once when the dragon pushes an event
            else:
                time.sleep(poll_s)
    except KeyboardInterrupt:
        stop_stream()
        raise


def main():
    try:
        sys.stdout.reconfigure(errors="replace")
    except Exception:
        pass
    parser = argparse.ArgumentParser(description="PC microphone to Deskbuddy")
    parser.add_argument("ip", nargs="?", default="deskbuddy.local")
    parser.add_argument("--mic", default=DEFAULT_MIC_HINT,
                        help="input device name fragment or device number (default: Realtek)")
    parser.add_argument("--list-mics", action="store_true", help="list available input devices")
    parser.add_argument("--device-ai", action="store_true", help="the dragon does brain + speech itself (old path, slower)")
    parser.add_argument("--no-usb", action="store_true", help="WiFi only (do not look for the USB cable)")
    parser.add_argument("--port", default=None, help="serial port of the dragon (default: auto-detect the CH340)")
    parser.add_argument("--verbose", action="store_true", help="also print the dragon's USB log text to the console")
    parser.add_argument("--keys", action="store_true", help="old mode: Enter key starts / stops the recording")
    args = parser.parse_args()
    if args.list_mics:
        list_input_devices()
        return

    mic_id = select_input_device(args.mic)
    mic_name = sd.query_devices(mic_id)["name"]
    link = None
    if serial_link is not None:
        link = serial_link.DragonLink(args.ip, prefer_serial=not args.no_usb, port=args.port, verbose=args.verbose)
        link.start()
        if link.mode in (None, "none"):
            link = None
    if link is not None:
        ip = link
        try:
            info = call(ip, "GET", "/info")
        except OSError as e:
            print(f"Ejderhaya ulasilamiyor: {e}")
            sys.exit(1)
        where = "USB kablo" if link.usb else link.ip
    else:
        ip = find_dragon(args.ip)
        try:
            info = call(ip, "GET", "/info")
        except OSError as e:
            print(f"Ejderhaya ulasilamiyor ({ip}): {e}")
            sys.exit(1)
        where = ip
    max_bytes = int(info.split("=")[1]) if info.startswith("max=") else 65536
    max_s = (max_bytes - 44) / 2 / SEND_RATE - 0.2
    print(f"Ejderha bulundu: {where}  (en fazla {max_s:.1f} saniye konusabilirsin)")
    print(f"Mikrofon: {mic_name}")
    if not args.keys:
        ai = None
        if args.device_ai:
            print("Mod: ejderha kendi AI'sini kullanir (--device-ai)")
        elif dragon_ai is None or not dragon_ai.PcAi().have_keys:
            print("Mod: PC'de API anahtari yok, ejderha kendi AI'sini kullanir")
        else:
            ai = dragon_ai.PcAi()
            print("Mod: AI bu PC'de calisir (daha hizli); sorun olursa ejderhanin kendi AI'sine donerim")
        try:
            ptt_loop(ip, mic_id, max_s, max_bytes=max_bytes, ai=ai)
        finally:
            if link is not None:
                link.stop()
        return
    keys_loop(ip, mic_id, max_s)


def keys_loop(ip, mic_id, max_s):
    while True:
        print("\nEnter = konusmaya basla")
        wait_enter()
        chunks = []
        stream = sd.InputStream(samplerate=REC_RATE, channels=1, dtype="float32",
                                device=mic_id,
                                callback=lambda d, f, t, s: chunks.append(d.copy()))
        try:
            stream.start()
            call(ip, "POST", "/start", b"")
        except Exception as e:
            if stream.active:
                stream.stop()
            stream.close()
            print(f"Mikrofon veya ejderha baglantisi baslatilamadi: {e}")
            continue
        print("Dinliyor... bitince Enter'a bas (Ctrl+C de kaydi durdurup gonderir)")
        pressed = wait_enter(max_s, stop_on_interrupt=True)
        stream.stop()
        stream.close()
        if not pressed:
            print("(sure doldu)")
        if not chunks:
            call(ip, "POST", "/cancel", b"")
            continue
        wav, secs = to_wav(chunks)
        print(f"Kayit: {secs:.2f} sn, {len(wav)} byte")
        if secs < 0.4:
            print("Cok kisa, tekrar dene.")
            call(ip, "POST", "/cancel", b"")
            continue
        try:
            print("Kayit ejderhaya gonderiliyor...")
            # Firmware can wait up to 30 s for a complete body; give its
            # explicit incomplete-body response time to arrive.
            call(ip, "POST", "/audio", wav, timeout=40)
            print(f"Gonderildi ({secs:.1f} sn). Ejderhayi dinle; Serial Monitor'de dusunme ve API durumunu gorebilirsin.")
        except urllib.error.HTTPError as e:
            detail = e.read().decode(errors="replace").strip()
            print(f"Ejderha kaydi reddetti: HTTP {e.code} {detail}")
        except OSError as e:
            print(f"Gonderilemedi: {e}")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nGorusuruz!")
