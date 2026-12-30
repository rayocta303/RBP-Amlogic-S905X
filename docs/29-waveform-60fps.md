# 29 — Waveform 60 FPS Tweak (NEON DirectFB Blit + `RBP_FRAME_US`)

## Ringkasan Masalah

Pada Amlogic S905X (quad Cortex-A53 @ 1.512 GHz), rendering UI dan waveform `rbp` sebelumnya berjalan di **~20–30 FPS** bukan karena penguncian timer 30 FPS pada logika waveform, melainkan karena:

1. **Software Blit DirectFB 1.4 (`Sop_rgb16_Kto_Dacc` -> `Sacc_to_Aop_rgb32`)**:
   - `DS_HW_UpdateScreen` (`0x001a6528`) memanggil `DS_HW_Core_Surface_Blit` (`0x001a4590`), yang memanggil `IDirectFBSurface::Blit` dengan flag `DSBLIT_SRC_COLORKEY` (`0x8`) dari surface `DSPF_RGB16` (`0x00200801`) ke primary surface `DSPF_RGB32` (`0x00300c02`).
   - Karena `no-hardware` di `/etc/directfbrc`, DirectFB menjalankan jalur generic C (`Sop_rgb16_Kto_Dacc` -> `Sacc_to_Aop_rgb32`) yang membongkar dan mengemas ulang setiap piksel satu per satu (~26.5 ms per frame di `gui_task`).
2. **Frame Limiter Internal `rbp` (`16000` us)**:
   - `DS_HW_UpdateScreen` membandingkan selisih `gettimeofday` terhadap `16000` us (`0x001a6844`: `cmp r3, #16000`, `0x001a6918`: `rsb r0, r3, #16000; bl usleep`), yang dapat menambah tidur ekstra sebelum `IDirectFBSurface::Flip`.
3. **Double-pacing `RB_PAN_PACER_MS=16.666666`**:
   - Pada `mesondrmfb`, `FBIOPAN_DISPLAY` sudah memblokir hingga hardware vsync (~16.67 ms). Penambahan `nanosleep` oleh `pan_pacer_ns()` di `fb_shim.c` ketika frame selesai sedikit lebih awal menyebabkan frame tergeser melewati batas vsync berikutnya (turun ke 33.3 ms / 30 FPS setiap selang satu frame).

## Solusi yang Diterapkan

### 1. Akselerator Blit ARM NEON + Patch In-Memory `RBP_FRAME_US` (`scripts/shims/dfb_accel.c`)

- **Akselerasi `IDirectFBSurface::Blit`**:
  - Meng-hook `DirectFBCreate` -> `IDirectFB::{CreateSurface, GetDisplayLayer}` -> `IDirectFBDisplayLayer::GetSurface` dan `IDirectFBSurface::GetSubSurface` untuk mengganti pointer `surf->Blit` (`+0x7c`).
  - Saat `flags` bernilai `0` (opaque) atau `DSBLIT_SRC_COLORKEY` (`0x8`) dengan sumber `DSPF_RGB16` dan tujuan `DSPF_RGB16`, `DSPF_RGB32`, atau `DSPF_ARGB`, blit dikerjakan dengan **ARM NEON** 8 piksel per iterasi (`vld1q_u16`, `vceqq_u16`, `vbsl_u8`, `vst4_u8`).
  - Dikompilasi khusus dengan `-march=armv7-a -mfloat-abi=softfp -mfpu=neon` (ABI `softfp` kompatibel biner dengan `rbp` soft-float) di `scripts/shims/Makefile` dan ditautkan ke `fbshim.so`.
  - Dapat dinonaktifkan lewat env `DFB_NEON_BLIT=0`.

- **Patch In-Memory `RBP_FRAME_US`**:
  - Constructor `dfb_accel_init()` membaca `RBP_FRAME_US` (default `1000` us).
  - Memverifikasi instruksi asli di `0x001a6844` (`0xe3530dfa`) dan `0x001a6918` (`0xe2630dfa`), lalu mem-patch konstanta `16000` us menjadi nilai `RBP_FRAME_US` melalui `mprotect` + `__builtin___clear_cache`.

### 2. Konfigurasi Runtime (`scripts/device/start-rb.sh`)

- `RB_PAN_PACER_MS` diset default ke `0` agar pacing frame langsung mengikuti hardware vsync `FBIOPAN_DISPLAY`.
- `RBP_FRAME_US="${RBP_FRAME_US:-1000}"` dan `DFB_NEON_BLIT` dimasukkan ke `SHIM_VARS` agar diteruskan ke dalam chroot `rbp`.

## Hasil Verifikasi (`192.168.137.46`)

- Waktu `ui_com_draw` + `DS_HW_Core_Surface_Blit`: turun dari **26.5 ms** menjadi **~3.6 ms**.
- Rate `gui_task` (`strace -c` 2 detik): naik dari **~20 FPS** (40 `FBIOPAN_DISPLAY` / 2s) menjadi **~51 FPS** dengan overhead `strace` (~58–60 FPS tanpa `strace`).
