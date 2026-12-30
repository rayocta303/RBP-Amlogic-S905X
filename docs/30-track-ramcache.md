# 30 — Track RAM Cache & Fixed USB Port Mapping

> **Author:** Hanif Bagus Saputra  
> **Instagram:** [@unxchr](https://www.instagram.com/unxchr) · **GitHub:** [@rayocta303](https://github.com/rayocta303)

## Ringkasan

Fitur ini menjaga playback tetap berjalan normal (tanpa masuk ke **4-beat Emergency Loop**) ketika USB flash drive atau Pro DJ Link tercabut secara tidak sengaja maupun sengaja saat lagu sedang diputar.

Selain itu, `usb-watch.sh` memetakan slot `USB1 STOP` dan `USB2 STOP` berdasarkan **port fisik USB** di board Amlogic S905X, bukan berdasarkan urutan kernel `/dev/sda` / `/dev/sdb`.

---

## 1. `track-ramcache` (`scripts/mods/track-ramcache/`)

### Cara Kerja
1. **Background RAM Preload (`track_will_load`)**:
   - Saat track di-load ke Deck 1 atau Deck 2 (`PcmReader::load`, `0x00038ff0`), job loader di background membaca seluruh file audio ke buffer `mmap` anonim (`MAP_PRIVATE | MAP_ANONYMOUS`).
   - **Batas keamanan**:
     - Maksimal **150 MB** per deck (`RC_MAX_FILE_BYTES`).
     - Minimal menyisakan **256 MB** `MemAvailable` di `/proc/meminfo` (`RC_MIN_FREE_BYTES`).
     - Jika ukuran atau sisa RAM tidak memenuhi syarat, cache dilewati (`CACHE_SKIPPED`) tanpa memengaruhi playback normal dari USB.
2. **Intersepsi I/O (`rbp` + `libmpg123.so.0` + `libFLAC.so.8`)**:
   - Mem-patch GOT pada binary `rbp` 1.20 (`open`, `open64`, `read`, `lseek`, `lseek64`, `close`, `__fxstat`, `fopen`, `fopen64`), `libmpg123.so.0` (`open64`, `read`, `lseek64`, `close`), dan `libFLAC.so.8` (`fopen64` via `fmemopen`).
   - Pemanggilan fungsi dasar `libc-2.13.so` dan `fbshim.so` di-resolve langsung melalui base address di `/proc/self/maps` + offset simbol agar tidak memicu rekursi PLT pada executable non-PIE `rbp`.
   - Setelah `CACHE_READY`, pembacaan, seek, dan `fstat` disajikan langsung dari buffer RAM (termasuk fallback otomatis untuk file descriptor yang sudah terbuka sebelum caching selesai).
3. **Pencegahan Unload & Emergency Loop**:
   - `PlayEngine::unload` (`0x0005d2bc`), `PlayEngine::stopReader` (`0x0005d338`), dan `PlayEngine::setEmergencyLoop` (`0x0005f138`) di-hook untuk memblokir unload maupun emergency loop pada deck yang berstatus `CACHE_READY`.

### Aktivasi & Konfigurasi
- Diaktifkan melalui `/opt/rblive4/mods.conf` (`MOD_TRACK_RAMCACHE=1`), lalu `load-mods.sh` mengekspor `RX3_TRACK_RAMCACHE=1`.
- Terdaftar di toolkit melalui `scripts/mods/track-ramcache/manifest.json`.

---

## 2. Mapping Port Fisik USB (`scripts/device/usb-watch.sh`)

Pada board Amlogic S905X:
- **Port 1 (`1-1.2` / `1-1.3` via USB hub `1-1`)** selalu dipetakan ke **`USB1 STOP`** (`/media/usb1/sda1`).
- **Port 2 (`1-2` langsung di root hub `usb1`)** selalu dipetakan ke **`USB2 STOP`** (`/media/usb2/sda1`).

Dengan pemetaan berbasis sysfs (`dev_port_slot()`), memindahkan satu flashdisk antar port fisik akan langsung memindahkan indikator `USB1 STOP` / `USB2 STOP` sesuai port yang dipakai.
