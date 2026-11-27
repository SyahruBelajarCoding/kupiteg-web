# KupiTEG – Smart Roasting Logger (web)

Aplikasi web untuk alat KupiTEG (ESP32 + TEG + sensor suhu).

- **ESP32 → HP lewat Bluetooth (BLE)**, memakai Web Bluetooth di Chrome Android.
- Data disimpan ke **Supabase** memakai internet HP (antrean offline otomatis).
- Di-hosting di **Vercel** (static site, tanpa build).

## Isi
| File | Fungsi |
| --- | --- |
| `index.html` | Aplikasi (Beranda, Roasting, Energi, Riwayat, Perangkat) |
| `config.js` | URL & anon key Supabase (anon key memang publik; data dilindungi RLS + PIN) |
| `supabase/schema.sql` | Tabel & fungsi database (PIN/secret sudah diganti placeholder) |
| `firmware/final_ble.cpp` | Kode ESP32 versi BLE (PlatformIO env `final_ble`) |

## Cara pakai
1. Nyalakan ESP32 (firmware `final_ble`).
2. Buka situs ini di **Chrome Android**, tekan **Hubungkan alat**, pilih `KupiTEG-01`.
3. Masukkan PIN saat diminta.
