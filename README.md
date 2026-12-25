# DragonBuddy 🐉

**[Türkçe için tıkla → README.tr.md](README.tr.md)**

A small dragon that sits on your desk. It has big animated dragon eyes on a 2.8" touch screen, and you can talk to it in Turkish (Gemini AI). It also has a shortcut deck, a clock and a pomodoro timer.

<p align="center">
  <img src="3d/Dragon-preview.png" width="380"> <img src="media/13_quirk_fly_chase.gif" width="380">
</p>

## Features

- **Dragon eyes:** big amber slit eyes that blink, look around and follow your finger. Moods include happy, sleepy, surprised, angry, sad, listening, thinking and talking. 6 eye colors.
- **Random quirks:** every now and then it chases a fly, sneezes, rolls its eyes or flares fire. See [media/](media).
- **Voice assistant:** hold the eyes, talk, and it answers out loud with a short reply in its own character (`SOUL.md`).
- **Swipe pages:** Menu ← Dragon → Deck → Clock.
- **Deck:** Claude, Instagram and Spotify buttons that open on your PC.
- **Clock and pomodoro:** a minimal white clock with a 25/5/15 minute pomodoro timer and soft chimes.
- **Cable or WiFi:** the PC script talks over the USB cable when it's plugged in and falls back to WiFi.

## How it works

```
hold the eyes ─► PC mic records ─► Gemini (hears you + writes a reply) ─► Gemini TTS (voice) ─► dragon speaks
```

The board's own microphone socket needed a cable I couldn't find, so the **PC microphone** is used. The Python script on the PC does the AI calls, and the dragon only plays the answer.

## Parts list

| Part | Qty | Notes |
|---|---|---|
| **ESP32-2432S028R "CYD"** 2.8" touch display board | 1 | Comes with a Micro-USB cable and a 4-pin JST 1.25 cable |
| **40 mm speaker**, 8 Ω, 0.5 W | 1 | Plugs into the board's `SPEAK` socket |
| **2-pin JST 1.25 cable** | 1 | Speaker → `SPEAK` socket |
| **Micro-USB data cable** | 1 | Must carry data, not just charge |
| **Screws M2.5 × 5 mm** | 4 | Board → front panel |
| **Screws M3 × 10 mm countersunk** | 4 | Front panel → rear shell |
| Screws M2 × 8 mm / M2 × 4 mm | 2 / 4 | Optional: key pod / speaker and mic carriers |
| **PLA black** (~90 g) and **PLA cream** (~5 g) | | Matte looks best |
| Gel super glue (CA) | | For the cream wings and horns |
| **A PC with a microphone** (Windows) | | Runs `pc/pc_mic.py` |
| **Free Gemini API key** | 1–3 | https://aistudio.google.com/apikey |

Optional / not used yet: INMP441 I2S microphone and 2 MX switches with keycaps. The case has room for them, but the code doesn't use them.

## Tutorial

### 1. Print the case

All files are in [3d/](3d). Settings are in [3d/PRINT-SETTINGS.md](3d/PRINT-SETTINGS.md), assembly is in [3d/PRINT-AND-ASSEMBLE.md](3d/PRINT-AND-ASSEMBLE.md).

1. Print the **fit gauge** first and check that your board's 4 holes line up.
2. Print the front panel, the cream parts and the rear shell (the big print, about 2.5 h, needs painted tree supports).

### 2. Upload the firmware

1. Install the **Arduino IDE**. In Boards Manager install **esp32 by Espressif** (3.3.x). In Library Manager install **LovyanGFX** (1.3.1).
2. In `firmware/dragonbuddy/`, copy `secrets.example.h` to **`secrets.h`**. Fill in your WiFi (must be **2.4 GHz**) and your Gemini key(s).
3. Open `firmware/dragonbuddy/dragonbuddy.ino`.
4. **Tools → Board:** ESP32 Dev Module. **Partition Scheme:** **Minimal SPIFFS (1.9MB APP with OTA/128KB SPIFFS)**. This one is required: the program doesn't fit the default slot.
5. Pick the COM port and press **Upload**. If it hangs on "Connecting...", hold the **BOOT** button.

### 3. First boot

- If the picture is upside down, press **BOOT** once to flip it.
- Tap the **4 crosshairs** in the corners as accurately as you can (touch calibration). This only happens once.
- To redo it: Menu → Recalibrate, or hold BOOT while plugging in.

### 4. Connect the speaker

Plug the 2-pin JST cable into the `SPEAK` socket and connect its two wires to the speaker. No soldering is needed, twisting the wires works. The speaker is driven from IO26.

### 5. Run the PC script

Python 3.10+ on Windows:

```
pip install -r pc/requirements.txt
python pc/pc_mic.py
```

Leave it running. It finds the dragon over the USB cable, or over WiFi at `deskbuddy.local`. `python pc/pc_mic.py --list-mics` shows your microphones and `--mic <name>` picks one.

> Before uploading new firmware, close `pc_mic.py` (it keeps the COM port busy).

### 6. Use it

| On the dragon page | What happens |
|---|---|
| Touch | Eyes follow your finger |
| Tap | It flinches |
| **Hold ~0.6 s** | Starts listening: talk, and it stops by itself when you go quiet |
| Tap while listening | Cancel |
| Swipe right | Menu (volume, eye color, sleep, flip screen, recalibrate, network) |
| Swipe left | Deck, then Clock |

On the clock page, tap the small timer icon at the bottom for the pomodoro. Tap the middle to start or pause, hold it to reset.

## Make it yours

- **Name and personality:** edit `firmware/dragonbuddy/SOUL.md`. Replace `[AD]` with the dragon's name and `[ISIM]` with yours. Then either:
  - **without reflashing:** `python pc/push_soul.py` sends it to the dragon, or
  - **built-in:** `python pc/make_soul_header.py`, then upload again.
- **"I didn't hear you" sentence:** `GEM_NOT_HEARD` and `GEM_RULES` in `firmware/dragonbuddy/gemtext.h` ("Seni duyamadım dostum..."). Change them and re-upload.
- **Deck buttons:** `INSTAGRAM_URL` and `CLAUDE_EXE` at the top of `pc/pc_mic.py`.
- **Timezone:** `configTzTime("<+03>-3", ...)` in `dragonbuddy.ino` (Turkey, UTC+3).
- **AI models:** the model lists are in `gemtext.h`. The fastest model is tried first, and the next one only when it fails.

## Troubleshooting

- **No answer / errors:** watch the `pc_mic.py` window. `429` means that key's free limit is used up. It rests that key for 10 minutes and tries the next one, so adding 2–3 keys helps.
- **Touch in the wrong place:** Menu → Recalibrate.
- **`deskbuddy.local` not found:** run `python pc/pc_mic.py <ip>` with the IP shown on the Menu → Network card.
- **Upload says "Sketch too big":** the partition scheme isn't Minimal SPIFFS.
- **Serial monitor:** 921600 baud.

## Known issue

On some boards, the **top-left screw post of the rear shell** (USB side) touches the corner of the PCB, so the front panel doesn't close flat. Sand or file that post down about 5 mm, or leave that one screw out.

## Folder layout

```
firmware/dragonbuddy/   Arduino code (ESP32 + LovyanGFX)
pc/                     PC script: microphone, Gemini, USB/WiFi link, deck actions
3d/                     STL / 3MF files, print settings, assembly guide
media/                  Eye animation GIFs and a video of all animations
```

Never commit `firmware/dragonbuddy/secrets.h`. It's already in `.gitignore`.

## License

MIT, see [LICENSE](LICENSE).
