# Print settings / Baskı ayarları

Tested on a Bambu Lab P1S, 0.4 mm nozzle, PLA, Textured PEI plate. Other printers work with the same numbers.
Bambu Lab P1S, 0.4 mm nozul, PLA ve Textured PEI tabla ile denendi. Başka yazıcılarda da aynı değerler çalışır.

**Import the STLs as they are. Don't rotate them: the file orientation is the print orientation.**
**STL'leri olduğu gibi içe aktar. Döndürme: dosyadaki yön, baskı yönüdür.**

## Common settings / Ortak ayarlar

| Setting / Ayar | Value / Değer |
|---|---|
| Wall loops / Duvar sayısı | 3 |
| Top / bottom layers / Üst / alt katman | 4 / 4 |
| Infill / Doluluk | 15% |
| Brim | Outer brim only / Sadece dış brim |

## Plates / Plakalar

Print the fit gauge first: `STL/Fit gauge/00-print-first-CYD-fit-gauge.stl`. Hold your board behind it and check that the 4 holes line up.
Önce ölçü kalıbını bas: `STL/Fit gauge/00-print-first-CYD-fit-gauge.stl`. Kartını arkasına tut, 4 deliğin hizalandığını kontrol et.

| Plate / Plaka | Files / Dosyalar | Color / Renk | Layer / Katman | Supports / Destek | Brim | Time / Süre |
|---|---|---|---|---|---|---|
| 1. Front panel / Ön panel | `Black/02-black-front-panel` | Black / Siyah | 0.20 | Only under the raised rim if your slicer asks / Sadece kabarık kenarın altına, gerekirse | 3 mm | ~2 h |
| 2. Small black parts / Küçük siyah parçalar | `Black/04`, `05`, `13`, `14` (all optional / hepsi isteğe bağlı) | Black / Siyah | 0.16 | Off / Kapalı | Off / Kapalı | ~20 min |
| 3. Cream parts / Krem parçalar | All of `Cream/` / `Cream/` klasörünün hepsi | Cream / Krem | 0.16 | Off / Kapalı | **5 mm** | ~20 min |
| 4. Rear shell / Arka gövde | `Black/01-rear-shell-with-wings-spikes-and-feet` | Black / Siyah | 0.20 | **Painted tree / Boyanmış ağaç** (below / aşağıda) | 3 mm | ~2.5 h, ~80 g |

## Rear shell supports / Arka gövde destekleri

- **Type:** tree (auto), **on build plate only**. / **Tür:** ağaç (otomatik), **sadece tabladan**.
- **Top Z distance:** 0.25 · **XY distance:** 0.45 · **Top interface layers:** 2 · **Interface spacing:** 0.35.
- **Paint (Bambu: support painting, key L):** / **Boya (Bambu: destek boyama, L tuşu):**
  - **Enforce (blue) / Zorla (mavi):** under the outer wing tips and the four feet. / Dış kanat uçlarının ve dört ayağın altı.
  - **Block (red) / Engelle (kırmızı):** inside the case cavity, the screw holes, the speaker grille, the mic hole and the wing pockets. / Gövde içi, vida delikleri, hoparlör ızgarası, mikrofon deliği ve kanat yuvaları.
- **Check the layer preview** before printing. Add small enforcers only where something starts in mid-air.
  **Baskıdan önce katman önizlemesine bak.** Sadece havada başlayan bir yer varsa oraya küçük destek ekle.

## Removing supports / Destek temizleme

- Cut tree branches in short pieces close to the part and peel the interface layer slowly. Don't twist whole trees against the wings.
  Ağaç dallarını parçaya yakın yerden kısa kısa kes, ara katmanı yavaşça soy. Ağacı kanatlara doğru büküp koparma.
- Supports welded on? Raise Top Z distance to 0.3. Sides fused? Raise XY distance. Change one setting at a time.
  Destek yapıştıysa Top Z'yi 0.3 yap. Yanlar yapıştıysa XY mesafesini artır. Her seferinde tek ayar değiştir.
- Clean support crumbs out of the cream pockets and screw holes before gluing.
  Yapıştırmadan önce krem yuvalarındaki ve vida deliklerindeki destek kırıntılarını temizle.
