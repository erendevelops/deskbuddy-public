"""USB serial + WiFi transports for the dragon (used by pc_mic.py and push_soul.py).

Wire format (same as firmware/dragonbuddy/serial_proto.h):
  frame = 0x00 0xA5 | type u8 | len u16 LE (<= 2048) | payload | crc16 u16 LE    (CRC-16/CCITT-FALSE over type, len, payload)
Bytes outside frames are the firmware's log text: they go to pc/serial_log.txt (rolling), to the console only with verbose=True.

DragonLink is the object pc_mic.py passes around instead of an IP string: call_bytes() has the HTTP shape (raises
urllib.error.HTTPError for a non-200 answer, OSError when the link is gone), poll_ptt() returns the dragon's listen state. It
prefers USB, falls back to WiFi when the cable link drops and keeps trying to get the cable link back. While the file
pc/.release_serial exists the port is closed (so a flasher can use it).
"""
import io
import os
import queue
import socket
import struct
import threading
import time
import urllib.error
import urllib.request

try:
    import serial
    import serial.tools.list_ports
except ImportError:                      # pyserial missing: WiFi only
    serial = None

HERE = os.path.dirname(os.path.abspath(__file__))
LOG_PATH = os.path.join(HERE, "serial_log.txt")
RELEASE_PATH = os.path.join(HERE, ".release_serial")
BAUD = 921600
LOG_MAX = 512 * 1024

MAX_PAYLOAD = 2048
OVERHEAD = 7
T_HELLO, T_EVT_PTT, T_EVT_DECK, T_PC_HELLO = 0x01, 0x02, 0x03, 0x04
T_REQ, T_DATA, T_ACK, T_RESP = 0x10, 0x11, 0x12, 0x13
PROTO = 1
DATA_CHUNK = 2000                        # bytes per T_DATA (firmware accepts up to 2043); 2 KB chunks: 54 KB clip in ~0.94 s (1 KB: 1.01 s)
WINDOW_CHUNKS = 1                        # stop-and-wait. Measured on the board with the speech flash pre-erased: a window of 4 lost bytes in
                                         # EVERY chunk (flash page programs also block the non-IRAM UART ISR, 128 B FIFO) = 52 resends / 54 chunks.
RESEND_S = 0.6                           # no ACK after this long: send the chunk again
HELLO_FMT = "<BBBIBII4sbB"               # proto state listen seq deck dseq uptime ip rssi flags
STATES = ("offline", "idle", "listening", "thinking", "speaking", "error")
USB_VIDS = (0x1A86, 0x10C4, 0x0403, 0x303A)     # CH340 (CYD), CP210x, FTDI, Espressif


def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def encode(ftype, payload=b""):
    payload = bytes(payload)
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("payload too big")
    body = bytes([ftype]) + struct.pack("<H", len(payload)) + payload
    return b"\x00\xa5" + body + struct.pack("<H", crc16(body))


class FrameParser:
    """feed(bytes) -> list of (type, payload). Everything outside valid frames goes to on_text(bytes). Resyncs by scanning for
    the next 0x00 0xA5 one byte after the previous 0x00 whenever a candidate frame is damaged."""

    def __init__(self, on_text=None):
        self.buf = bytearray()
        self.on_text = on_text
        self.bad = 0

    def _text(self, b):
        if self.on_text and b:
            self.on_text(bytes(b))

    def feed(self, data):
        self.buf += data
        out = []
        buf = self.buf
        while True:
            i = buf.find(0)
            if i < 0:
                self._text(buf)
                del buf[:]
                break
            if i:
                self._text(buf[:i])
                del buf[:i]
            if len(buf) < 2:
                break
            if buf[1] != 0xA5:
                self._text(buf[:1])
                del buf[:1]
                continue
            if len(buf) < 5:
                break
            ln = buf[3] | (buf[4] << 8)
            if ln > MAX_PAYLOAD:
                self.bad += 1
                del buf[:1]
                continue
            if len(buf) < ln + OVERHEAD:
                break
            if crc16(bytes(buf[2:5 + ln])) != (buf[5 + ln] | (buf[6 + ln] << 8)):
                self.bad += 1
                del buf[:1]
                continue
            out.append((buf[2], bytes(buf[5:5 + ln])))
            del buf[:ln + OVERHEAD]
        return out


class LogSink:
    """Rolling log of the firmware's text output (pc/serial_log.txt, previous half in serial_log.txt.1)."""

    def __init__(self, path=LOG_PATH, verbose=False, max_bytes=LOG_MAX):
        self.path, self.verbose, self.max = path, verbose, max_bytes
        self.f = None
        self.size = 0
        self.lock = threading.Lock()

    def write(self, b):
        with self.lock:
            try:
                if self.f is None:
                    self.f = open(self.path, "ab")
                    self.size = self.f.tell()
                self.f.write(b)
                self.f.flush()
                self.size += len(b)
                if self.size > self.max:
                    self.f.close()
                    self.f = None
                    try:
                        os.replace(self.path, self.path + ".1")
                    except OSError:
                        pass
            except OSError:
                pass
        if self.verbose:
            try:
                print(b.decode("utf-8", "replace"), end="", flush=True)
            except Exception:                    # noqa: BLE001
                pass


def find_ports():
    """Serial ports that look like a dev board (USB VID in USB_VIDS), CH340 first."""
    if serial is None:
        return []
    ports = [p for p in serial.tools.list_ports.comports() if p.vid in USB_VIDS]
    ports.sort(key=lambda p: (p.vid != 0x1A86, p.device))
    return [p.device for p in ports]


def _httperror(path, code, body):
    return urllib.error.HTTPError(path, code, "error", {}, io.BytesIO(body))


class HttpTransport:
    def __init__(self, ip):
        self.ip = ip

    def call_bytes(self, method, path, data=None, timeout=10, ctype="audio/wav"):
        req = urllib.request.Request(f"http://{self.ip}{path}", data=data, method=method)
        if data is not None:
            req.add_header("Content-Type", ctype)
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.read()


class SerialTransport:
    """One open serial port. A reader thread parses frames; call_bytes() does request/response, uploads are stop-and-wait with resend."""

    def __init__(self, port, log, baud=BAUD):
        self.port, self.log = port, log
        self.ser = None
        self.baud = baud
        self.parser = FrameParser(lambda b: log.write(b))
        self.wlock = threading.Lock()
        self.rlock = threading.Lock()            # one request at a time
        self.waiters = {}
        self.rid = 0
        self.alive = False
        self.last_rx = 0.0
        self.hello = None                        # last decoded HELLO dict
        self.hello_evt = threading.Event()
        self.listen, self.seq, self.deck, self.dseq = 0, 0, 0, 0
        self.on_event = None                     # called (from the reader thread) after every state change
        self.reader = None
        self.stats = {"frames": 0, "bad": 0}
        self.resent = 0

    def open(self):
        s = serial.Serial()
        s.port = self.port
        s.baudrate = self.baud
        s.timeout = 0.05
        s.write_timeout = 2
        s.dtr = False                            # BEFORE open(): DTR/RTS toggling would reset the board
        s.rts = False
        s.open()
        self.ser = s
        self.alive = True
        self.last_rx = time.time()
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()

    def close(self):
        self.alive = False
        s, self.ser = self.ser, None
        if s is not None:
            try:
                s.close()
            except Exception:                    # noqa: BLE001
                pass
        for q in list(self.waiters.values()):    # wake blocked requests
            q.put(("dead", None))

    def send(self, ftype, payload=b""):
        data = encode(ftype, payload)
        with self.wlock:
            s = self.ser
            if s is None:
                raise ConnectionError("serial closed")
            try:
                s.write(data)
            except Exception as e:               # noqa: BLE001
                self.alive = False
                raise ConnectionError(str(e))

    def send_hello(self):
        self.send(T_PC_HELLO, bytes([PROTO]))

    def _read_loop(self):
        try:
            while self.alive and self.ser is not None:
                n = self.ser.in_waiting
                data = self.ser.read(n if n else 1)
                if not data:
                    continue
                for ftype, pl in self.parser.feed(data):
                    self.last_rx = time.time()
                    self.stats["frames"] += 1
                    self._on_frame(ftype, pl)
        except Exception:                        # noqa: BLE001 - unplugged / closed
            pass
        self.alive = False
        for q in list(self.waiters.values()):
            q.put(("dead", None))

    def _on_frame(self, t, pl):
        if t == T_HELLO and len(pl) >= struct.calcsize(HELLO_FMT):
            proto, state, listen, seq, deck, dseq, up, ip, rssi, flags = struct.unpack_from(HELLO_FMT, pl)
            self.hello = {"proto": proto, "state": STATES[state] if state < len(STATES) else str(state), "uptime": up,
                          "ip": ".".join(str(b) for b in ip) if any(ip) else "", "rssi": rssi, "flags": flags}
            self.listen, self.seq, self.deck, self.dseq = listen, seq, deck, dseq
            self.hello_evt.set()
        elif t == T_EVT_PTT and len(pl) >= 5:
            self.listen = pl[0]
            self.seq = struct.unpack_from("<I", pl, 1)[0]
        elif t == T_EVT_DECK and len(pl) >= 5:
            self.deck = pl[0]
            self.dseq = struct.unpack_from("<I", pl, 1)[0]
        elif t == T_ACK and len(pl) >= 5:
            q = self.waiters.get(pl[0])
            if q:
                q.put(("ack", struct.unpack_from("<I", pl, 1)[0]))
        elif t == T_RESP and len(pl) >= 4:
            q = self.waiters.get(pl[0])
            if q:
                q.put(("resp", (struct.unpack_from("<H", pl, 1)[0], pl[3], pl[4:])))
        if self.on_event and t in (T_HELLO, T_EVT_PTT, T_EVT_DECK):
            self.on_event()

    def wait_hello(self, timeout=1.5, interval=0.3):
        """Send PC hellos until the dragon answers with its own."""
        t0 = time.time()
        self.hello_evt.clear()
        while time.time() - t0 < timeout:
            try:
                self.send_hello()
            except ConnectionError:
                return False
            if self.hello_evt.wait(interval):
                return True
        return False

    def call_bytes(self, method, path, data=None, timeout=10, ctype=None):
        body = data or b""
        with self.rlock:
            self.rid = (self.rid % 255) + 1
            rid = self.rid
            q = queue.Queue()
            self.waiters[rid] = q
            try:
                pb = path.encode("ascii")
                self.send(T_REQ, struct.pack("<BBI", rid, ord(method[0].upper()), len(body)) + pb)
                total, sent, acked = len(body), 0, 0
                window = WINDOW_CHUNKS * DATA_CHUNK
                deadline = time.time() + timeout
                parts = []
                last_send = 0.0
                while True:
                    if sent < total and sent - acked < window:
                        chunk = body[sent:sent + DATA_CHUNK]
                        self.send(T_DATA, struct.pack("<BI", rid, sent) + chunk)
                        sent += len(chunk)
                        last_send = time.time()
                        continue
                    try:
                        kind, val = q.get(timeout=0.1)
                    except queue.Empty:
                        now = time.time()
                        if now > deadline:
                            raise TimeoutError(f"serial: no answer for {method} {path}")
                        if not self.alive or now - self.last_rx > 3.5:
                            raise ConnectionError("serial link lost")
                        if sent > acked and now - last_send > RESEND_S:      # chunk or its ACK got lost: send the chunk again
                            self.resent += 1
                            sent = acked                                    # go back: the dragon drops out-of-order / duplicate chunks
                            if acked == 0:                                  # nothing ever ACKed: the REQ itself may be lost (flash erase / busy dragon)
                                self.send(T_REQ, struct.pack("<BBI", rid, ord(method[0].upper()), len(body)) + pb)
                            last_send = now
                        continue
                    if kind == "ack":
                        acked = max(acked, val)
                        deadline = max(deadline, time.time() + 2.0)     # progress: keep going
                    elif kind == "resp":
                        code, last, chunk = val
                        parts.append(chunk)
                        if last:
                            res = b"".join(parts)
                            if code != 200:
                                raise _httperror(path, code, res)
                            return res
                    else:
                        raise ConnectionError("serial link lost")
            finally:
                self.waiters.pop(rid, None)


class DragonLink:
    """The object pc_mic.py uses as "ip": USB serial when possible, WiFi otherwise, switching automatically."""

    def __init__(self, host=None, prefer_serial=True, port=None, verbose=False, say=print, release_path=RELEASE_PATH,
                 log_path=LOG_PATH):
        self.host = host                         # WiFi name or IP (may be None / unresolved)
        self.ip = None
        self.prefer_serial = prefer_serial and serial is not None
        self.port = port
        self.say = say
        self.release_path = release_path
        self.log = LogSink(log_path, verbose)
        self.ser = None                          # SerialTransport while the cable link is up
        self.http = None
        self.wake = threading.Event()
        self.stop_evt = threading.Event()
        self.released = False
        self.mode = None                         # "usb" | "wifi" | None
        self._next_try = 0.0
        self._next_hello = 0.0
        self._next_release_check = 0.0
        self._th = None
        self.resolve_wifi()

    # ---- WiFi side ----
    def resolve_wifi(self):
        h = (self.host or "").strip().rstrip("\\/")
        if not h:
            return False
        name, sep, port = h.partition(":")
        try:
            self.ip = socket.gethostbyname(name) + sep + port
        except OSError:
            return False
        self.http = HttpTransport(self.ip)
        return True

    # ---- selection ----
    def start(self, wait=2.0):
        """Pick the link now (blocks up to ~wait s for the cable), then keep it healthy in the background."""
        self._acquire()
        if self.mode is None and self.http is not None:
            self._set_mode("wifi")
        self._th = threading.Thread(target=self._manage, daemon=True)
        self._th.start()

    def stop(self):
        self.stop_evt.set()
        if self.ser:
            self.ser.close()
            self.ser = None

    def _set_mode(self, mode, why=""):
        if mode != self.mode:
            self.mode = mode
            self.say("Baglanti: USB kablo" if mode == "usb" else "Baglanti: WiFi" + (f" ({why})" if why else ""))

    def _acquire(self):
        if not self.prefer_serial or self.released or os.path.exists(self.release_path):
            return False
        ports = [self.port] if self.port else find_ports()
        for dev in ports:
            t = SerialTransport(dev, self.log)
            try:
                t.open()
            except Exception:                    # noqa: BLE001 - busy / gone
                continue
            if t.wait_hello(1.5):
                t.on_event = self.wake.set
                self.ser = t
                if self.http is None and t.hello and t.hello["ip"]:
                    self.ip = t.hello["ip"]
                    self.http = HttpTransport(self.ip)
                self._set_mode("usb")
                return True
            t.close()
        return False

    def _drop_serial(self, why):
        if self.ser:
            self.ser.close()
            self.ser = None
        if self.http is None:
            self.resolve_wifi()
        self._next_try = time.time() + 3.0
        self.mode = None
        if self.http is not None:
            self._set_mode("wifi", why)
        else:
            self.mode = "none"
            self.say(f"Baglanti yok ({why}); USB tekrar denenecek")

    def _manage(self):
        while not self.stop_evt.is_set():
            now = time.time()
            if now >= self._next_release_check:
                self._next_release_check = now + 0.5
                rel = os.path.exists(self.release_path)
                if rel and not self.released:
                    self.released = True
                    if self.ser:
                        self._drop_serial("seri port serbest birakildi")
                    else:
                        self.say("Seri port serbest birakildi")
                elif not rel and self.released:
                    self.released = False
                    self._next_try = 0.0
            if self.ser is not None:
                if now >= self._next_hello:
                    self._next_hello = now + 1.0
                    try:
                        self.ser.send_hello()
                    except ConnectionError:
                        pass
                if not self.ser.alive or now - self.ser.last_rx > 3.5:
                    self._drop_serial("kablo baglantisi kesildi")
            elif self.prefer_serial and not self.released and now >= self._next_try:
                self._next_try = now + 4.0
                if self._acquire():
                    self.wake.set()
            self.stop_evt.wait(0.1)

    # ---- the API pc_mic.py / push_soul.py use ----
    def call_bytes(self, method, path, data=None, timeout=10, ctype="audio/wav"):
        s = self.ser
        if s is not None and s.alive:
            try:
                return s.call_bytes(method, path, data, timeout)
            except (ConnectionError, TimeoutError) as e:
                if isinstance(e, ConnectionError) or not s.alive or time.time() - s.last_rx > 3.5:
                    self._drop_serial("kablo baglantisi kesildi")
                if self.http is None:
                    raise OSError(str(e))
                # fall through: same request over WiFi
            except OSError:
                raise
        if self.http is None:
            raise OSError("ejderhaya ulasilamiyor (USB yok, WiFi adresi yok)")
        return self.http.call_bytes(method, path, data, timeout, ctype)

    def poll_ptt(self, deck_watcher=None):
        """(listen, seq) or None when unreachable. Over USB the state is pushed by the dragon (no request needed)."""
        import json
        s = self.ser
        if s is not None and s.alive and time.time() - s.last_rx < 3.5:
            if deck_watcher is not None:
                deck_watcher.feed(s.deck, s.dseq)
            return int(s.listen), int(s.seq)
        try:
            d = json.loads(self.call_bytes("GET", "/ptt", timeout=1.5).decode(errors="replace"))
            if deck_watcher is not None and "dseq" in d:
                deck_watcher.feed(int(d.get("deck", 0)), int(d["dseq"]))
            return int(d.get("listen", 0)), int(d.get("seq", 0))
        except (OSError, ValueError):
            return None

    def wait(self, seconds):
        """Sleep, but wake early when the dragon pushes an event over USB."""
        self.wake.wait(seconds)
        self.wake.clear()

    @property
    def usb(self):
        return self.ser is not None and self.ser.alive
