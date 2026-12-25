// EN: Copy this file to "secrets.h" in the same folder and fill in the text between the quotes.
//     WiFi must be 2.4 GHz (the ESP32 can't join 5 GHz). Gemini keys: https://aistudio.google.com/apikey
//     Extra keys are optional: when one key hits its limit the next one is tried. Leave unused ones as they are.
//     secrets.h is in .gitignore: never upload it anywhere.
// TR: Bu dosyayı aynı klasöre "secrets.h" adıyla kopyala ve tırnak içlerini doldur.
//     WiFi 2.4 GHz olmalı (ESP32 5 GHz ağa bağlanamaz). Gemini anahtarı: https://aistudio.google.com/apikey
//     Ek anahtarlar isteğe bağlı: biri limite takılınca sıradaki denenir. Kullanmadıklarını olduğu gibi bırak.
//     secrets.h .gitignore içinde: hiçbir yere yükleme.
#pragma once

#define WIFI_SSID        "WIFI_ADI"
#define WIFI_PASS        "WIFI_SIFRESI"
#define GEMINI_API_KEY   "GEMINI_ANAHTARI_1"
#define GEMINI_API_KEY_2 "GEMINI_ANAHTARI_2"
#define GEMINI_API_KEY_3 "GEMINI_ANAHTARI_3"
