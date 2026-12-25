"""Send SOUL.md to the dragon over the USB cable when it is plugged in (else WiFi) (stored in the board's NVS, applied immediately, no recompile).
Usage: python push_soul.py [ip-or-host] [--reset]     (default host: deskbuddy.local)
       --reset  go back to the soul compiled into the firmware"""
import pathlib
import sys
import urllib.error

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import serial_link  # noqa: E402
from make_soul_header import ROOT, soul_text, MAX_BYTES  # noqa: E402


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]   # --wifi: skip the USB cable
    reset = "--reset" in sys.argv
    host = args[0] if args else "deskbuddy.local"
    body = b"" if reset else soul_text(ROOT / "SOUL.md").encode("utf-8")
    if len(body) > MAX_BYTES:
        sys.exit(f"SOUL.md is {len(body)} bytes, limit is {MAX_BYTES}")
    link = serial_link.DragonLink(host, prefer_serial="--wifi" not in sys.argv)
    link.start()
    try:
        if link.mode in (None, "none"):
            raise OSError("no USB cable link and no WiFi address")
        out = link.call_bytes("POST", "/soul", body, timeout=15, ctype="text/plain; charset=utf-8")
        print(f"200: {out.decode(errors='replace').strip()}")
    except urllib.error.HTTPError as e:
        print(f"Failed: HTTP {e.code} {e.read().decode(errors='replace').strip()}")
        sys.exit(1)
    except Exception as e:  # noqa: BLE001
        print(f"Failed: {e}\nIf '{host}' is not found, pass the IP shown on the dragon's menu: python push_soul.py 192.168.x.x")
        sys.exit(1)
    finally:
        link.stop()
    print(f"{'reset to default' if reset else str(len(body)) + ' bytes sent'}")


if __name__ == "__main__":
    main()
