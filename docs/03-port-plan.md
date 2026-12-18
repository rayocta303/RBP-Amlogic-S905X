# 03 — Port Plan & Architecture Migration to Amlogic S905X

This document outlines the architectural reuse map, modifications, and enhancements implemented in **RBP-Amlogic-S905X** to bring the standalone Pioneer XDJ-RX3 rekordbox engine to Amlogic S905X hardware with 4-channel controller support.

---

## 1. Architectural Reuse & Adaptation Map

| Component | Source Baseline ([rbpi4b](https://github.com/salesforcedoc/rbpi4b)) | Adapted for RBP-Amlogic-S905X |
|---|---|---|
| **Binary Patcher** | `patch-rbp` (Python/C) | **Reused:** Disables Pioneer board checks and hardware watchdog. |
| **Runtime Chroot** | `scripts/build-chroot.sh` | **Adapted:** Assembles soft-float ARM32 environment for Armbian aarch64 on Cortex-A53 (`/opt/rblive4/rbx3-run`). |
| **Display Stack** | Patched DirectFB 1.4 fbdev | **Tuned for `meson-drm`:** Configured for native 1280×800 RGB565 HDMI output without rotation overhead. |
| **Shadow Framebuffer** | `fbshim.so` (single-buffer display) | **Enhanced:** Added clipping regions for active modals, eliminating 60Hz flickering on single-buffered `/dev/fb0`. |
| **Touch Translation** | Fake `tsc2007` emulation | **Enhanced:** Added multi-touch support for USB capacitive touch panels (`wch.cn USB2IIC_CTP_CONTROL`, Goodix). |
| **4-Channel Controller**| 2-channel DDJ-FLX4 only | **Added:** Dedicated 4-channel mapping for Pioneer **DDJ-FLX6** (`map_flx6.c`), 720 PPR jog, 6 FX racks, and Merge FX. |
| **DSP Anti-Glitch** | None (DSP clicks on channel switch) | **Added:** Automated Beat FX silence before channel switches to eliminate audio pops. |
| **Network Overlay** | None (no wireless on the RX3) | **Added:** Native-styled Wi-Fi / Hotspot / Status settings overlay rendered through `fbshim.so` (see [docs/28](28-network-settings-overlay-plan.md)). |

---

## 2. Key Enhancements Specific to Amlogic S905X

### 2.1 DirectFB Presentation over `meson-drm`
Amlogic's kernel DRM driver (`meson-drm`) exposes `/dev/fb0` as a DRM plane. The patched DirectFB driver communicates with this plane in single-buffered mode. To prevent visible tearing and flickering, `fbshim.so` intercepts `mmap` calls on `/dev/fb0` and introduces an in-memory shadow framebuffer (`g_shadow_fb`). During `FBIOPAN_DISPLAY` or `FBIO_WAITFORVSYNC`, the completed frame is blitted atomically to the hardware scanout buffer.

### 2.2 Native-Styled Network Settings Overlay
Because the S905X platform exposes a wireless chip (`wlan0`) that the native RBP firmware has no UI for, `fbshim.so` renders a network settings overlay that matches the Pioneer panel aesthetic. A Wi‑Fi / Bluetooth status strip in the top header (`x: 939..1066, y: 8..44`) opens a modal dialog (`y: 50..579`) with three tabs — **WI‑FI**, **HOTSPOT / AP**, and **STATUS / IP** — for scanning networks, configuring a standalone Pro DJ Link access point, and reading link status. The dialog leaves the native performance controls (**ZOOM, GRID, STATUS & BEAT FX** and the deck areas below `y: 580`) 100% visible and responsive. See [docs/28](28-network-settings-overlay-plan.md).

### 2.3 USB PC Control / HID
For setups that drive the unit from a host PC running rekordbox (Performance Mode), `knobshim.so` and the evdev pipeline expose the S905X as a USB control surface. See [docs/23](23-usb-hid-pc-plan.md).
