// WiFi + mDNS + tiny HTTP server (POST /audio from pc/pc_mic.py) + AI worker. All tasks run on core 0,
// the UI loop on core 1 only calls the cheap getters below (thread-safe, never block).
#pragma once
#include <stddef.h>
#include <stdint.h>

enum BuddyState : uint8_t {
  BUDDY_OFFLINE = 0,    // no WiFi
  BUDDY_IDLE,
  BUDDY_LISTENING,      // PC started recording (POST /start)
  BUDDY_THINKING,       // recording received, waiting for Gemini (brain or TTS)
  BUDDY_SPEAKING,       // reply is playing
  BUDDY_ERROR           // last job failed; held ~5 s, then back to idle (reason in netStatusText)
};

void netBegin();                                   // WiFi connect (background), mDNS, HTTP server, worker task
BuddyState netState();
void netStatusText(char *wifiLine, int n1, char *aiLine, int n2);   // for the menu: "192.168.1.5  -54 dBm" / last error or "ready"
bool netWifiUp();
int netRssi();                                     // dBm, 0 when offline
void netLastTexts(char *heard, int n1, char *reply, int n2);        // last conversation (UTF-8)
void netSayText(const char *text);                 // speak a text (TTS only), e.g. for a menu test button; false-safe when busy

int voiceCount();
const char *voiceName(int i);
void netSetVoice(int i);
int netVoice();

// Listening toggle from the dragon page (UI loop calls these, they only set flags). The PC (pc_mic.py) polls GET /ptt
// ({"listen":0|1,"seq":N}); it records until its own voice-activity detection ends the speech, then POSTs /audio.
// listen stays 1 until (a) the /audio upload starts, (b) netPttEnd() cancels, or (c) 15 s pass without an upload.
bool netPttBegin();                                // false = busy / offline / PC mic not polling
void netPttEnd();                                  // cancel: listen -> 0, the PC drops its recording
bool netPttHeld();                                 // same as netPttActive() (old name): listening is on, no upload yet
bool netPttActive();

// Deck page: queue "open app N on the PC" (0 Claude, 1 Instagram, 2 Spotify). GET /ptt then reports "deck":N,"dseq":S
// (S increments per event); pc_mic.py runs the action when S changes. netPcConnected(): pc_mic.py polled /ptt in the last ~2 s.
void netDeckEvent(uint8_t id);
bool netPcConnected();

// ---- shared request handlers: the SAME code serves HTTP (net.cpp) and the USB serial link (serial_link.cpp) ----
// A transport implements NetIo (body reader + reply writer) and calls netDispatch with the request line it received.
struct NetIo {
  virtual bool readExact(uint8_t *p, size_t n, uint32_t timeoutMs) = 0;   // next n body bytes, false on timeout / link loss
  virtual void drain(size_t n) = 0;                                      // skip n unread body bytes
  virtual void reply(int code, const char *type, const char *body) = 0;  // exactly once per request
  virtual bool isHttp() const { return false; }
  virtual ~NetIo() {}
};
void netDispatch(bool post, const char *path, NetIo &io, long bodyLen);

// Snapshot for the serial link's pushed events / heartbeat (all cheap, thread-safe).
void netPttSnapshot(uint8_t *listen, uint32_t *seq, uint8_t *deck, uint32_t *dseq);
bool netJobBusy();
