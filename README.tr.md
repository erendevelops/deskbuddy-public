# DragonBuddy 🐉

**[English → README.md](README.md)**

Masanda duran küçük bir ejderha. 2.8" dokunmatik ekranında büyük, canlı ejderha gözleri var ve onunla Türkçe konuşabiliyorsun (Gemini yapay zekası). Ayrıca kısayol deck'i, saati ve pomodoro sayacı da var.

<p align="center">
  <img src="3d/Dragon-preview.png" width="380"> <img src="media/13_quirk_fly_chase.gif" width="380">
</p>

## Özellikler

- **Ejderha gözleri:** göz kırpan, etrafına bakan ve parmağını takip eden büyük amber gözler. Mutlu, uykulu, şaşkın, kızgın, üzgün, dinliyor, düşünüyor ve konuşuyor halleri var. 6 göz rengi.
- **Rastgele hareketler:** ara sıra sinek kovalıyor, hapşırıyor, göz deviriyor ya da gözlerinden ateş çıkıyor. [media/](media) klasörüne bak.
- **Sesli asistan:** gözlere basılı tut, konuş. Kendi karakterine (`SOUL.md`) göre kısa ve sesli cevap veriyor.
- **Kaydırmalı sayfalar:** Menü ← Ejderha → Deck → Saat.
- **Deck:** bilgisayarında açılan Claude, Instagram ve Spotify butonları.
- **Saat ve pomodoro:** minimal beyaz saat, 25/5/15 dakikalık pomodoro ve yumuşak bildirim sesleri.
- **Kablo ya da WiFi:** PC'deki program USB kablo takılıysa kablodan, değilse WiFi'dan konuşur.

## Nasıl çalışıyor

```
gözlere basılı tut ─► PC mikrofonu kaydeder ─► Gemini (seni duyar + cevap yazar) ─► Gemini TTS (ses) ─► ejderha konuşur
```

Kartın kendi mikrofon girişi için gereken kabloyu hiçbir yerde bulamadım, bu yüzden **bilgisayarın mikrofonu** kullanılıyor. Yapay zeka çağrılarını PC'deki Python programı yapar, ejderha sadece cevabı çalar.

## Malzeme listesi

| Parça | Adet | Not |
|---|---|---|
| **ESP32-2432S028R "CYD"** 2.8" dokunmatik ekranlı kart | 1 | Micro-USB kablo ve 4 pinli JST 1.25 kabloyla geliyor |
| **40 mm hoparlör**, 8 Ω, 0.5 W | 1 | Karttaki `SPEAK` girişine takılır |
| **2 pinli JST 1.25 kablo** | 1 | Hoparlör → `SPEAK` girişi |
| **Micro-USB veri kablosu** | 1 | Sadece şarj eden kablo olmaz, veri taşımalı |
| **M2.5 × 5 mm vida** | 4 | Kart → ön panel |
| **M3 × 10 mm havşa başlı vida** | 4 | Ön panel → arka gövde |
| M2 × 8 mm / M2 × 4 mm vida | 2 / 4 | İsteğe bağlı: tuş yuvası / hoparlör ve mikrofon tutucu |
| **Siyah PLA** (~90 g) ve **krem PLA** (~5 g) | | Mat renk en güzel duruyor |
| Jel japon yapıştırıcı | | Krem kanatlar ve boynuzlar için |
| **Mikrofonlu bir bilgisayar** (Windows) | | `pc/pc_mic.py` çalışır |
| **Ücretsiz Gemini API anahtarı** | 1–3 | https://aistudio.google.com/apikey |

İsteğe bağlı / şimdilik kullanılmıyor: INMP441 I2S mikrofon ve 2 adet MX tuş ve tuş kapağı. Kasada yerleri var ama kod onları kullanmıyor.

## Kurulum

### 1. Kasayı bas

Bütün dosyalar [3d/](3d) klasöründe. Ayarlar [3d/PRINT-SETTINGS.md](3d/PRINT-SETTINGS.md) dosyasında, montaj [3d/PRINT-AND-ASSEMBLE.md](3d/PRINT-AND-ASSEMBLE.md) dosyasında.

1. Önce **ölçü kalıbını** bas, kartının 4 deliğinin hizalandığını kontrol et.
2. Ön paneli, krem parçaları ve arka gövdeyi bas. Arka gövde en büyük baskı: yaklaşık 2.5 saat sürüyor ve boyanmış ağaç destek istiyor.

### 2. Kodu yükle

1. **Arduino IDE**'yi kur. Boards Manager'dan **esp32 by Espressif** (3.3.x), Library Manager'dan **LovyanGFX** (1.3.1) kur.
2. `firmware/dragonbuddy/` içindeki `secrets.example.h` dosyasını **`secrets.h`** adıyla kopyala. WiFi bilgilerini (**2.4 GHz** olmalı) ve Gemini anahtarlarını yaz.
3. `firmware/dragonbuddy/dragonbuddy.ino` dosyasını aç.
4. **Tools → Board:** ESP32 Dev Module. **Partition Scheme:** **Minimal SPIFFS (1.9MB APP with OTA/128KB SPIFFS)**. Bu şart: program varsayılan alana sığmıyor.
5. COM portunu seç ve **Upload**'a bas. "Connecting..." yazısında takılırsa kartın **BOOT** tuşuna basılı tut.

### 3. İlk açılış

- Görüntü ters ise **BOOT** tuşuna bir kere bas, ekran döner.
- Köşelerdeki **4 artıya** sırayla olabildiğince tam bas (dokunmatik ayarı). Bu sadece bir kere yapılır.
- Tekrar yapmak için: Menü → Recalibrate, ya da fişi takarken BOOT'a basılı tut.

### 4. Hoparlörü bağla

2 pinli JST kabloyu karttaki `SPEAK` girişine tak, iki ucunu hoparlörün kablolarına bağla. Lehim gerekmez, kabloları birbirine sarmak yeterli. Hoparlör IO26'dan sürülüyor.

### 5. PC programını çalıştır

Windows'ta Python 3.10 ya da üstü ile:

```
pip install -r pc/requirements.txt
python pc/pc_mic.py
```

Açık bırak. Ejderhayı USB kablodan ya da WiFi'dan (`deskbuddy.local`) kendisi bulur. `python pc/pc_mic.py --list-mics` mikrofonlarını listeler, `--mic <isim>` ile birini seçersin.

> Yeni kod yüklemeden önce `pc_mic.py`'yi kapat, yoksa COM portunu meşgul tutar.

### 6. Kullan

| Ejderha sayfasında | Ne olur |
|---|---|
| Dokun | Gözler parmağını takip eder |
| Kısa dokun | İrkilir |
| **~0.6 sn basılı tut** | Dinlemeye başlar: konuş, sustuğunda kendisi anlar |
| Dinlerken kısa dokun | İptal |
| Sağa kaydır | Menü (ses, göz rengi, uyku, ekranı çevir, dokunmatik ayarı, ağ) |
| Sola kaydır | Deck, sonra Saat |

Saat sayfasında alttaki küçük sayaç ikonuna dokununca pomodoro açılır. Ortaya dokunup başlat ya da duraklat, basılı tutup sıfırla.

## Kendine göre ayarla

- **İsim ve karakter:** `firmware/dragonbuddy/SOUL.md` dosyasını düzenle. `[AD]` yerine ejderhanın adını, `[ISIM]` yerine kendi adını yaz. Sonra iki yoldan birini seç:
  - **kod yüklemeden:** `python pc/push_soul.py` dosyayı ejderhaya gönderir, ya da
  - **koda gömülü:** `python pc/make_soul_header.py` çalıştır, sonra kodu tekrar yükle.
- **"Seni duyamadım" cümlesi:** `firmware/dragonbuddy/gemtext.h` içindeki `GEM_NOT_HEARD` ve `GEM_RULES` ("Seni duyamadım dostum..."). İstersen değiştir ve tekrar yükle.
- **Deck butonları:** `pc/pc_mic.py` dosyasının başındaki `INSTAGRAM_URL` ve `CLAUDE_EXE`.
- **Saat dilimi:** `dragonbuddy.ino` içindeki `configTzTime("<+03>-3", ...)` (Türkiye, UTC+3).
- **Yapay zeka modelleri:** model listeleri `gemtext.h` dosyasında. Önce en hızlı model denenir, o hata verirse sıradaki.

## Sorun giderme

- **Cevap yok / hata:** `pc_mic.py` penceresine bak. `429`, o anahtarın ücretsiz limitinin dolduğu demek. Program o anahtarı 10 dakika dinlendirip sıradakini dener, bu yüzden 2–3 anahtar eklemek işe yarar.
- **Dokunmatik yanlış yere basıyor:** Menü → Recalibrate.
- **`deskbuddy.local` bulunamadı:** Menü → Network kartındaki IP ile `python pc/pc_mic.py <ip>` çalıştır.
- **Yüklerken "Sketch too big" hatası:** Partition Scheme, Minimal SPIFFS değil.
- **Seri monitör:** 921600 baud.

## Bilinen sorun

Bazı kartlarda **arka gövdenin sol üst vida direği** (USB tarafı) kartın köşesine değiyor ve ön panel düz kapanmıyor. O direği zımpara ya da eğe ile ~5 mm kısalt, ya da o tek vidayı takma.

## Klasörler

```
firmware/dragonbuddy/   Arduino kodu (ESP32 + LovyanGFX)
pc/                     PC programı: mikrofon, Gemini, USB/WiFi bağlantısı, deck butonları
3d/                     STL / 3MF dosyaları, baskı ayarları, montaj rehberi
media/                  Göz animasyonu GIF'leri ve tüm animasyonların videosu
```

`firmware/dragonbuddy/secrets.h` dosyasını asla yükleme. Zaten `.gitignore` içinde.

## Lisans

MIT, bkz. [LICENSE](LICENSE).
