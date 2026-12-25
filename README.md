


<div align="center">
  <h1>
  <img alt="sightproc" src="https://raw.githubusercontent.com/Findowry/SightProc/main/data/icons/sightproc.svg" width="150">
  <br>
  SightProc
  <br>
  </h1>

**`Your sight into /proc.`**

A native GNU/Linux system monitor and process manager built with C++20 and Qt6 Widgets.

</h2>
</div>

<br/>

## Screenshots
![Performance tab with Breeze Light](docs/screenshots/performance.png)
*Performance tab with Breeze Light*

![Processes tab with Oxygen Light](docs/screenshots/process.png)
*Processes tab with Oxygen Light* 



<details>
<summary>More screenshots (My blurry setup, Services, Processes...)</summary>

![Performance tab with my setup](docs/screenshots/withblurandrice.png)
*Performance tab with my Kvantum blur setup*

![Detailed processes tab](docs/screenshots/more.png)
*Detailed processes tab*

![Services tab with Breeze Dark](docs/screenshots/service.png)
*Services tab with Breeze Dark*

</details>

## Design Philosophy 

### Please theme this app!
It seems weird, right? Especially in this time when every app forces you to use its own style. Not here. **SightProc gives you full control over your theming.** No QSS, no QML, no restrictive theming and just pure QStyle. You should decide how apps should look on your device, not the developer. (also low ram usage thanks to that)
- **Native `QStyle` & `QPalette`:** All controls follow the desktop's active style engine (such as **Kvantum**, **Breeze**, or **Oxygen**) and system color palette without overrides.
- **Custom `QPainter` Charts:** Live performance charts are implemented directly as `QWidget` subclasses without external charting dependencies. Series colors, tooltips, and translucent table palettes.
- **Translucent Surfaces and Blur Support:** List and table views expose an adjustable opacity setting (`0%–100%`) so background blur effects can pass through cleanly when supported by the active theme and compositor.
- **Powerful When Needed:** SightProc is at first look easy to learn and use; and powerful and detailed when you need it.
- **Windows Task Manager Like Design:** The design in performance tab is inspired by Windows 8+ Task Manager and Mission Center and the design in processes tab is inspired by Windows 8+ Task Manager, Mission Center and GNOME/MATE System Monitor.
- **I Made The Icon:** I'm bad at drawing. I know. I didn't want to also vibe code the SVG icon. (although most of this readme is also llm written, i changed it a bit)

## Features

- **Performance Tab**
  - Hardware list with mini sparklines: **CPU** (total utilization + toggleable logical core grid + combined all threads UI), **Memory & Swap/ZRAM**, **Disks / NVMe**, **Network Interfaces**, **GPUs**, **hwmon Fans**, **Batteries**, and **Thermal Sensors**.
  - Multi-series `hwmon` thermal sensor selection: plot specific temperature sensors together on the main chart from either the sensor table checkboxes or **+ Select Sensors**.
  - Additional per-device indicator charts separated by resizable vertical splitters (`QSplitter`) and customizable technical spec rows.
  - Optional smooth-sliding chart updates matched to the active refresh rate and floating numeric hover callouts.
  - GPU monitoring reads `/sys/class/drm` (including Intel `i915`/`xe`, `amdgpu`, and multi-GPU hybrid setups) and loads `libnvidia-ml.so.1` dynamically at runtime via `dlopen` (using NVML `_v2`/`_v3` ABI structures with SM/NVENC/NVDEC utilization), with sleeping discrete GPUs (`D3cold`) left unpolled unless explicitly enabled.

- **Applications Tab**
  - Groups desktop applications using `.desktop` entries and `cgroup` hierarchy, summing per-app **CPU %**, **Memory (RAM)**, **Private Memory**, **Shared Memory**, **Disk I/O**, **TCP Network**, **GPU %**, and **VRAM**.

- **Processes Tab**
  - Reads `/proc` across the full system process table with a one-click **Tree View** toggle button (synced with **View → Process Tree View**) for expandable PPID tree hierarchy (`ProcessTreeModel`) or flat list view, desktop icon resolution, and full binary/script name restoration beyond Linux's 15-byte `comm` limit.
  - Uses hybrid incremental model updates (`beginInsertRows`, `beginRemoveRows`, `dataChanged`) to avoid full table resets on routine process churn, falling back safely to a reset on mode switches, PID reuse, or reparenting.
  - Full process control via context menu: all standard POSIX/Linux signals (1–31), custom `nice` priority (`-20..19`), and `pkexec` elevation when needed—protected against PID reuse using `pidfd_open`/`pidfd_send_signal` and `/proc/[pid]/stat` `starttime` verification.
  - Includes live search, quick filters, and a **Details...** dialog exposing `/proc` memory breakdowns, environment variables, open file descriptors/sockets, and lazy-loaded `.so` shared libraries (from `/proc/<pid>/maps`) with `(deleted)` library detection.

- **Services Tab**
  - Lists `systemd` system and user service units via `systemctl`, supports start/stop/restart/reload/enable/disable actions with status filters and displays `journalctl` output for the selected unit also with live follow support. sorry, it's systemd only.

- **Preferences & Desktop Integration**
  - Configurable refresh interval in the `500 ms–5 s` range (`500 ms`, `1 s`, `2 s`, `3 s` selectable in the UI); `500–5000 ms` supported.
  - Instant English and Turkish UI switching persisted alongside scale factors (`Ctrl` + Mouse Wheel per tab) and an optional setting to use your active desktop icon theme's `utilities-system-monitor` icon.
  - Status bar displays the active Qt style, detected display session compositor or window manager (`<comm> (Wayland)` via `SO_PEERCRED` or `<comm> (X11)` via dynamically loaded `libX11.so.6` `_NET_WM_PID`), and the runtime Qt version (`qVersion()`).
  - Customizing the colors under performance tab is supported.
  - Config files are saved under $XDG_CONFIG_HOME (mostly `~/.config/sightproc/sightproc.conf`)
   I love XDG standards.
- **and more! :P**
## Tested Environment

- **OS:** Arch Linux
- **Desktop:** KDE Plasma (Wayland)
- **Styles tested:** Breeze, Oxygen, My Kvantum theme setup
- **Device:** Laptop (Intel Core i7-13700H, NVIDIA GeForce RTX 4070 Laptop)

## Installation

All prebuilt binaries are compiled on **Debian 12 Bookworm (`glibc 2.36+` / Qt 6.4.2 ABI)** using **System-Qt** (no bundled Qt libraries), so SightProc uses your system's native Qt 6.4+ libraries and active desktop theme (`Breeze`, `Oxygen`, `Kvantum`, `qt6ct`, etc.). This is intentional because the other way, SightProc doesn't respect your system theme. 

> [!NOTE]
> If you still want a SightProc AppImage build with Qt libraries bundled in it, you can look at v1.2.0 and older versions. These builds won't be created anymore, **and since these are older versions they don't have latest fixes, patches and features it's definitely not recommended to use these versions.**

**Runtime requirement:** `glibc >= 2.36`, `libstdc++`, and system **Qt 6.4+** (`qt6-base` and `qt6-svg` — on Debian/Ubuntu: `libqt6widgets6` + `libqt6svg6`, on Fedora: `qt6-qtbase-gui` + `qt6-qtsvg`, on Arch: `qt6-base` + `qt6-svg`).

### System-Qt AppImage (`x86_64`)

Download `SightProc-<version>-x86_64.AppImage` (and optionally `SHA256SUMS.txt`) from the [GitHub Releases](https://github.com/Findowry/SightProc/releases) page, mark it executable, and run:

```bash
chmod +x SightProc-v1.3.0-x86_64.AppImage
./SightProc-v1.3.0-x86_64.AppImage
```

### Portable `.tar.xz` Archive (`x86_64`)

If you prefer not to use AppImage/FUSE, download `SightProc-<version>-linux-x86_64.tar.xz` from [GitHub Releases](https://github.com/Findowry/SightProc/releases), extract it (contains a self-contained `SightProc-<version>-linux-x86_64/usr` tree), and run or install into `/usr/local`:

```bash
tar -xJf SightProc-v1.3.0-linux-x86_64.tar.xz
./SightProc-v1.3.0-linux-x86_64/usr/bin/sightproc
```

### Arch Linux (`PKGBUILD`)

An Arch Linux `PKGBUILD` template is available at [`packaging/PKGBUILD`](packaging/PKGBUILD), and a verified `PKGBUILD` with real SHA-256 checksums is attached to each [GitHub Release](https://github.com/Findowry/SightProc/releases).

**Recommended (from GitHub Releases — verified checksums):**

Download `PKGBUILD` (and optionally `SHA256SUMS.txt`) from the latest release **into an empty directory**, then run:

```bash
# Optional: verify the downloaded PKGBUILD against SHA256SUMS.txt
sha256sum -c --ignore-missing SHA256SUMS.txt

# Build, test, install, and clean up build artifacts
BUILDDIR=/tmp/sightproc-build makepkg -sic
```

From a local repository clone (template — uses sha256sums=('SKIP')):
```bash
cd packaging
makepkg -sic
```

This app is currently not on AUR because I don't have an AUR account, and since they temporarily stopped account creation since June-July 2026, and still didn't open it due to attacks, I can't upload it to AUR. Yes, 2026 is nearly ending yet we are still waiting.
### Build from Source (CMake + Ninja)

SightProc requires a C++20 compiler (such as G++ or Clang++), CMake (`>= 3.22`), Ninja, and Qt 6 (`>= 6.4`, `Qt6::Widgets` + `Qt6::Svg`; `Qt6::Test` if running tests). Qt 6.4–6.9 and Qt 6.10+ are both supported automatically with no extra flags.

Install dependencies on Arch Linux:
```bash
sudo pacman -S --needed base-devel cmake ninja qt6-base qt6-svg
```

Configure, build and run tests:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

Run directly from the build directory (the SVG icon [`data/icons/sightproc.svg`](data/icons/sightproc.svg) is embedded via Qt resources):

```bash
./build/sightproc
```

Optional system installation:

```bash
sudo cmake --install build --prefix /usr
```

## AI-Assisted Development Notice

SightProc's architecture, telemetry scope, Zero-QSS design constraints, and user experience were designed and directed by a human author. The C++20 and Qt6 Widgets source code was %100 generated using LLM coding agents. (Antigravity)

## Why Did I Start This Project?
I wanted a system monitor that was fast, lightweight, detailed, and respects my system theme. KDE System Monitor wasn't fast and didn't care much about my theme. Mission Center was almost the thing I wanted. It looked Windows-like on the performance tab and it was not basic (but also not as detailed as SightProc). Since it was originally a GTK4/Libadwaita app, I used it by changing .config/gtk-4.0/gtk.css but still, it didn't look that much of my system theme. Also, I liked how GNOME/MATE System Monitors can show more details and are fast. So, with vibe coding, this project was born.

## License

All source code and [`data/icons/sightproc.svg`](data/icons/sightproc.svg) are released under the **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**. See [`LICENSE`](LICENSE) for the full text.
