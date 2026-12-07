<div align="center">

<img src="src/assets/glassos.png" alt="GlassOS Logo" width="132" />

# GlassOS

**True optical Liquid Glass for the Windows 11 Taskbar, System Tray, and Start Menu.**

[![Platform](https://img.shields.io/badge/Platform-Windows%2011%20(x64)-0078D4?style=for-the-badge&logo=windows11&logoColor=white)](https://github.com/OWNER/GlassOS/releases)
[![Built With](https://img.shields.io/badge/Built%20With-C%2B%2B20%20%7C%20D3D11%20%7C%20DirectComposition-4FA3FF?style=for-the-badge)](#build-from-source)
[![Download](https://img.shields.io/badge/Download-GlassOS__Setup.exe-2EA043?style=for-the-badge&logo=github&logoColor=white)](https://github.com/OWNER/GlassOS/releases/latest)

</div>

---

## Overview

**GlassOS** transforms the Windows 11 shell into a unified, hardware-accelerated **Liquid Glass** experience using real-time Direct3D 11 SDF refraction, curved meniscus bevels, chromatic edge dispersion, Fresnel specular rims, and DirectComposition transparency — all packaged into a single lightweight executable (`GlassOS.exe`) and one-click installer (`GlassOS_Setup.exe`).

---

## Download & Install

> [!TIP]
> Replace `OWNER` in the release links with your GitHub username before publishing your release, and attach `build/bin/GlassOS_Setup.exe` to your GitHub Release.

1. Download **`GlassOS_Setup.exe`** from the [**Latest GitHub Release**](https://github.com/OWNER/GlassOS/releases/latest).
2. Run **`GlassOS_Setup.exe`** and click **Install Now** (installs to `%LOCALAPPDATA%\GlassOS` with Start Menu & Desktop shortcuts and automatic Windows startup).
3. On first launch, the **GlassOS Control Panel** opens with a quick **Taskbar Auto-Hide** button — click **Open Taskbar Settings** → expand **Taskbar behaviors** → enable **Automatically hide the taskbar** for the cleanest floating pill look.

---

## Features

| Component | Highlights |
| :--- | :--- |
| **Unified `GlassOS.exe`** | Single executable running both the Liquid Glass Taskbar controller and the custom Start menu together, with automatic logon startup (`Task Scheduler` + `Run`) and lock-screen/sleep recovery. |
| **Liquid Glass Taskbar & Tray (`LiquidBarTAP.dll`)** | Real-time optical refraction (`RefractionEngine`), centered floating dock pill, specular glass rim, and automatic `BitBlt` fallback for the system tray overflow layer. |
| **Spatial Bento Start Menu** | Crystal-clear Liquid Glass slab with adaptive contrast halo behind white text/icons on bright backgrounds, droplet-from-pill spring animation, live Memory & Battery ring widgets, Quick Access, and All Apps search. |
| **In-UI Customization (`✎`)** | Pin/unpin apps, reorder tiles, add/remove left-rail shortcuts, browse for `.exe` files, or edit `start.json` and `settings.json` directly. |
| **GlassOS Control Panel** | Native Liquid Glass settings window (accessible from the tray icon) to toggle Taskbar Glass, Liquid Start Menu, Center Dock, and Windows Startup. |
| **Liquid Glass Installer & Uninstaller** | Self-extracting `GlassOS_Setup.exe` with embedded payloads and full `Uninstall.exe` support in **Windows Settings → Installed Apps**. |

---

## Configuration

- **`settings.json`** — Controls Taskbar pill corner radius, tint opacity, border thickness, and center-dock behavior.
- **`start.json`** — Controls Start menu `frost`, `accent`, `pinned` tiles, `sideTools`, `bottomBar`, and `quickAccess`.

---

## Build from Source

### Prerequisites
- **Windows 11 (x64)**
- **Visual Studio 2022 / 2026 (MSVC C++20)** + **Windows 11 SDK** (`10.0.26100.0` or newer)
- **CMake 3.20+** & **Ninja**

### Build Commands (PowerShell + VS x64 Developer Environment)

```powershell
# Configure
cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul && cmake -B build -G Ninja'

# Build all targets (GlassOS.exe, GlassOS_Setup.exe, LiquidBarTAP.dll)
cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Insiders\VC\Auxiliary\Build\vcvarsall.bat" x64 >nul && cmake --build build --config Release'
```

Build outputs are placed in `build\bin\`:
- `build\bin\GlassOS_Setup.exe` — Standalone self-extracting installer
- `build\bin\GlassOS.exe` — Unified Taskbar + Start Menu app
- `build\bin\LiquidBarTAP.dll` — XAML Diagnostics TAP engine
- `build\bin\settings.json` & `build\bin\start.json` — Default configs

---

## Uninstall

Uninstall **GlassOS** anytime from **Windows Settings → Apps → Installed apps**, or run:

```powershell
& "$env:LOCALAPPDATA\GlassOS\Uninstall.exe" /uninstall
```
