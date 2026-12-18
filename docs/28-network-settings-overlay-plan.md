# 28 — Network Settings Overlay

Dokumentasi arsitektur, desain visual, antarmuka sentuh, dan integrasi OS Linux untuk fitur **Pengaturan Jaringan OS (Wi-Fi, Hotspot/AP, & Status)** pada proyek **RBP-Amlogic-S905X**.

> Catatan: fitur mod performa (`librx3_core.so`, tombol mod `KEY`/`STEMS`/`RMX`/`MODS` di top header, dan tab MOD MENU) telah dicopot dari proyek ini. Overlay jaringan yang tersisa hanya mencakup tab WI-FI, HOTSPOT / AP, dan STATUS / IP.

---

## 1. Latar Belakang & Konsep Arsitektur

### A. Masalah pada Hardware XDJ-RX3 Bawaan
- Firmware Pioneer XDJ-RX3 (`/root/pdj/rbp`) dirancang untuk konsol fisik yang hanya memiliki port Ethernet Pro DJ Link (tanpa modul Wi-Fi atau Bluetooth internal).
- Di dalam kode binary `rbp`, tidak ada antarmuka grafis untuk scanning Wi-Fi, pairing Bluetooth, atau status jaringan nirkabel.

### B. Keunggulan Platform Amlogic S905X
- Perangkat TV Box dan SBC Amlogic S905X yang menjalankan **Armbian aarch64** memiliki chip nirkabel terintegrasi (Wi-Fi 802.11 b/g/n/ac dan Bluetooth 4.x/5.x).
- Pengguna membutuhkan kendali konektivitas nirkabel langsung dari layar sentuh konsol tanpa harus keluar ke shell terminal.
- Solusi diimplementasikan melalui **DirectFB Framebuffer Interposer (`fbshim.so`)**:
  1. **Indikator Jaringan di Top Header Bar** (`y: 8..44`): Menempatkan indikator status Wi-Fi di baris atas layar, menjaga area tombol native **ZOOM, GRID, STATUS & BEAT FX** tetap bersih dan tidak terhalang.
  2. **Halaman Overlay Jaringan OS (3 Tab)**: Modal dialog pada rentang `y: 50..579` untuk scanning Wi-Fi, konfigurasi hotspot/AP, dan status jaringan.

---

## 2. Tata Letak Top Header Bar (`y: 8..44`)

Pada layar utama (Waveform Performance View), area atas layar dialokasikan secara presisi:

```
+──────────────────────────────────────────────────────────────────────────────────────────────────────────+
| TRACK TITLE / ARTIST                                            [ (•) Wi-Fi  * BT ] | 00:00:00 [< INFO ]|  y: 0..50
+──────────────────────────────────────────────────────────────────────────────────────────────────────────+
```

### Koordinat & Fungsi:
1. **Wi-Fi & Bluetooth Strip** (`x: 939..1066, y: 8..44`):
   - Menampilkan glif anti-aliased Wi-Fi (28×22) dan Bluetooth (16×24).
   - **Tanpa background box biru**: Mengikuti warna dasar top bar native secara transparan.
   - Sentuhan membuka modal overlay pengaturan jaringan, dengan umpan balik warna cyan/biru elektrik sesaat pada ikon (`COL_ACCENT_HOV`).
   - Otomatis disembunyikan saat menu geser atas (Swipe-Down Menu) aktif, mencegah tumpang-tindih dengan tombol `MENU`.

---

## 3. Modal Overlay Jaringan OS (Rentang `y: 50..579`)

Ketika strip Wi-Fi / Bluetooth di top header disentuh, modal overlay terbuka pada area tengah layar (`y: 50..579`), membiarkan waveform dan deck area (`y > 580`) tetap aktif dan 100% responsif terhadap sentuhan DJ:

### Struktur Tab (3 Tab):
* **Tab 0 — WI-FI:** Status koneksi SSID, IP address `wlan0`, tombol ON/OFF, tombol SCAN, dan daftar access point yang dapat dipilih langsung.
* **Tab 1 — HOTSPOT / AP:** Konfigurasi Wi-Fi Access Point mandiri (`XDJ-RX3-DIRECT`) untuk koneksi Rekordbox iPad atau remote control tanpa router eksternal, beserta status perangkat klien yang terhubung.
* **Tab 2 — STATUS / IP:** Rangkuman konfigurasi jaringan (hostname, IP `wlan0`, IP `eth0`, akses web/VNC/SSH, dan status Pro DJ Link engine).

---

## 5. Alur Data & Eksekusi

```
Sentuhan Jari (Touchscreen)
     │
     ▼
evdev (/dev/input/event*)
     │
     ▼
fbshim.so (net_zone.c / net_ui.c)
     │
     ├── Jika touch pada Top Strip (Wi-Fi/BT):
     │   └─► net_open(NET_TAB_WIFI) membuka modal pengaturan jaringan
     │
     └── Jika touch pada area kontrol native lainnya:
         └─► Dilewatkan 100% tanpa modifikasi ke rbp
```
