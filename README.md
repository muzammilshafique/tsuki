# Tsuki

A fast, lightweight Linux game launcher for Epic Games, GOG, Wine/Proton, and native Linux games.

## Screenshots

![Library view](packaging/screenshots/1.png)

![Game details and settings](packaging/screenshots/2.png)

## Features

- **Fast, modern, and low RAM**: Built natively with C++ and Qt 6 / QML — starts quickly, feels smooth, and uses much less memory than Electron-based launchers.
- **Epic Games & GOG**: Sign in through your browser, download and update games, sync Epic cloud saves, import existing Heroic/Epic folders, and automatically extract GOG Windows and Linux installers.
- **All your games in one place**: Manage Windows (Wine/Proton), native Linux, Epic, and GOG games with collections, filters, hidden games, and automatic cover art (SteamGridDB / Steam).
- **Proton, Wine & UMU**: Download Proton-GE and Proton-CachyOS inside the app, use system Wine or Steam Proton, run games through UMU, manage Wine prefixes, and install dependencies with Winetricks.
- **Downloads manager**: Pause and resume downloads across restarts, limit download speed, and automatically pause downloads while you play.
- **Linux gaming tools**: Built-in support for MangoHud, GameMode, Gamescope, GPU selection, HDR, Wayland, NTSYNC, anti-cheat runtimes (EAC / BattlEye), and Xbox 360 controller emulation.
- **Keyboard & controller friendly**: Navigate the entire app with a keyboard or gamepad (Xbox and PlayStation prompts), with automatic system dark/light theme and desktop accent colors.
- **Easy maintenance**: Move game folders between drives, inspect per-game launch logs, and clean up unused artwork, logs, and caches in Settings.

## Installation

### Arch Linux

**From the AUR**

```bash
# Prebuilt binary from the latest release
yay -S tsuki-bin

# Build from the latest git commit
yay -S tsuki-git
```

**From GitHub Releases (`.pkg.tar.zst`)**

Download the latest package from [Releases](https://github.com/muzammilshafique/tsuki/releases) and run:

```bash
sudo pacman -U ./tsuki-*.pkg.tar.zst
```

### AppImage (Universal Linux)

Download the `.AppImage` from [Releases](https://github.com/muzammilshafique/tsuki/releases) (Ubuntu 22.04+, Debian 12+, Fedora, Arch, SteamOS):

```bash
chmod +x ./Tsuki-*-x86_64.AppImage
./Tsuki-*-x86_64.AppImage
```

### Ubuntu / Debian

Download the `.deb` from [Releases](https://github.com/muzammilshafique/tsuki/releases) (requires Qt 6.8+, e.g. Ubuntu 25.10+ / 26.04 LTS or Debian 13):

```bash
sudo apt install ./tsuki_*_amd64.deb
```

### Fedora

Download the `.rpm` from [Releases](https://github.com/muzammilshafique/tsuki/releases):

```bash
sudo dnf install ./tsuki-*.x86_64.rpm
```

### Optional Runtime Tools

Install any of these if you want their extra features:

- `innoextract` and `unzip` (automatic extraction for GOG Windows and Linux installers)
- `wine`, `winetricks`, `mangohud`, `gamemode`, `gamescope`, `7zip` (`p7zip`)
- `vulkan-icd-loader` (`vulkan-tools` / `vulkan-loader`), `ttf-jetbrains-mono-nerd` (Arch)

## Building from Source

### Dependencies

**Arch Linux**

```bash
sudo pacman -S cmake ninja pkgconf qt6-base qt6-declarative qt6-svg sdl2 zlib hicolor-icon-theme tar
```

**Ubuntu / Debian**

```bash
sudo apt install cmake ninja-build pkg-config g++ qt6-base-dev qt6-declarative-dev qt6-svg-dev qt6-qpa-plugins qt6-svg-plugins libqt6sql6-sqlite qml6-module-qtquick qml6-module-qtquick-controls qml6-module-qtquick-layouts qml6-module-qtquick-effects libsdl2-dev zlib1g-dev libgl-dev hicolor-icon-theme tar
```

**Fedora**

```bash
sudo dnf install cmake ninja-build gcc-c++ pkgconf-pkg-config qt6-qtbase-devel qt6-qtdeclarative-devel qt6-qtsvg-devel 'pkgconfig(sdl2)' 'pkgconfig(zlib)' hicolor-icon-theme tar
```

### Build, Test, and Install

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib
cmake --build build
ctest --test-dir build --output-on-failure
sudo cmake --install build
```

## Community

Have questions, feedback, or need help? Come hang out on Discord:

<p align="left">
  <a href="https://discord.gg/SMYDCxJEH6">
    <img src="https://img.shields.io/badge/Join%20the%20Tsuki%20Discord-5865F2?style=for-the-badge&logo=discord&logoColor=white" alt="Join the Tsuki Discord" />
  </a>
</p>

## License

Licensed under the [GNU General Public License v3.0 or later](LICENSE).
