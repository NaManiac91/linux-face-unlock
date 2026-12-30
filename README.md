# 👤 Linux Face Unlock (Native Userspace C++ Edition)

A lightweight, high-performance **100% userspace facial recognition convenience unlock daemon (`userspace-face-unlock`)** for X11 Linux desktops that unlocks your screen locker using facial recognition when you return in front of your PC.

> **Security Notice (No Hardware Anti-Spoofing / Liveness):** Standard RGB webcam matching (YuNet + SFace) is intended as **convenience unlock, not hardened biometric security**. It does **not** perform true liveness or presentation-attack detection (PAD) and can be spoofed by printed photos, phone/tablet screens, or video replay. Keep a strong password enabled; `/etc/pam.d/` and login authentication remain completely untouched. In addition, enrolled embeddings (`user_embeddings.npy`) are stored **unencrypted** on disk (protected by POSIX `0700` directory / `0600` file permissions); use full-disk encryption (LUKS/`fscrypt`) if at-rest encryption is required.

Designed with **native multi-Desktop Environment (DE) auto-detection**, supporting **XFCE**, **Cinnamon**, **MATE**, and a generic `org.freedesktop.ScreenSaver` / `loginctl` profile (X11 sessions; Wayland/GNOME lack X11 `libXss`/DPMS idle/display monitoring).

Written in **modern C++17** using OpenCV's native Deep Neural Network (`dnn`) module with YuNet and SFace ONNX models.

---

## 🌟 Key Features & Architectural Guarantees

* **Multi-Desktop Environment Support:**
  * **Automatic DE Detection:** Seamlessly inspects `$XDG_CURRENT_DESKTOP` (and `$DESKTOP_SESSION` fallback) at startup with zero user intervention required.
  * **XFCE (`org.xfce.ScreenSaver`):** Unlocks via `xfce4-screensaver-command -d` with query fallback `xfce4-screensaver-command -q`.
  * **Cinnamon (`org.cinnamon.ScreenSaver`):** Unlocks via `cinnamon-screensaver-command -d` with query fallback `cinnamon-screensaver-command -q`.
  * **MATE (`org.mate.ScreenSaver`):** Unlocks via `mate-screensaver-command -d` with query fallback `mate-screensaver-command -q`.
  * **Generic / KDE / freedesktop (`org.freedesktop.ScreenSaver`):** Unlocks via `loginctl unlock-session`.
* **Zero System Pollution (Pure Userspace):** No third-party PPAs, no system-level package bloat, and **no PAM modifications** in `/etc/pam.d/`. `sudo`, `polkit`, and the initial login manager remain 100% untouched.
* **Rootless & Secure:** Runs entirely under non-root user permissions and is managed via `systemd --user`.
* **Native C++ Performance:** Compiles to a single, compact binary (~250 KB). Starts in under 40 milliseconds with zero Python runtime overhead.
* **High Performance (AVX2 Accelerated):** Uses the official native **OpenCV Zoo** ONNX pipeline:
  * **Face Detection:** `cv::FaceDetectorYN` (YuNet 2022mar ONNX, compatible with LTS OpenCV 4.5.4+)
  * **Face Recognition:** `cv::FaceRecognizerSF` (SFace 2021dec ONNX)
* **Energy & Battery Conscious:**
  * **Low Idle Overhead:** Combines native session D-Bus `ActiveChanged` signal monitoring with a lightweight 0.5–1s polling loop and a 20s rate-limited watchdog query.
  * **Hardware Laptop Lid Awareness:** Automatically queries `/proc/acpi/button/lid/` to avoid activating the webcam while closed against the keyboard, and triggers recognition upon lid opening (within the per-lock-cycle retry limit).
  * **X11 User Activity Detection:** Uses native `XScreenSaverQueryInfo` (`libXss`) to wake from standby cooldown upon mouse or keyboard movement on X11 sessions.
  * **DPMS Display Sleep Awareness:** Skips camera capture while the monitor is powered down by DPMS.
  * **Ambient & Face Quality Checks (Not Liveness/PAD):** Rejects dark/blurry frames and tiny bounding boxes, verifies single-face framing, and requires consecutive matching frames (default 2, Cosine Similarity $\ge$ 0.42). *Does not defend against printed photos or screens.*
  * **Per-Lock-Cycle Attempt Limit:** Caps total failed biometric attempts per lock cycle (requiring password unlock once exhausted) and checks inter-sample consistency during enrollment.

---

## 📂 Project Directory Structure

```text
linux-face-unlock/
├── CMakeLists.txt               # Modern CMake build configuration
├── Makefile                     # Convenience build shortcuts (make, make install)
├── LICENSE                      # GNU General Public License v3.0 (GPLv3)
├── config.json                  # Device paths, thresholds, and power timeouts
├── models/                      # OpenCV Zoo ONNX neural network models
│   ├── face_detection_yunet_2022mar.onnx
│   └── face_recognition_sface_2021dec.onnx
├── data/                          # Optional local data dir (chmod 0700; runtime default is ~/.local/share/linux-face-unlock/)
├── src/                         # Native C++ source code
│   ├── main.cpp                 # Unified CLI driver (--daemon, --test, --enroll)
│   ├── gui_main.cpp             # GTK3 companion GUI entry point
│   ├── gui_window.hpp / .cpp    # GTK3 tabs: Status/Service, Enrollment/Test, Settings
│   ├── gui_process.hpp / .cpp   # Non-blocking bounded GIO subprocess helpers (systemctl/journalctl)
│   ├── daemon.hpp / .cpp        # Background service loop & power management
│   ├── process_utils.hpp / .cpp # Shell-free posix_spawnp execution & tokenizer
│   ├── face_engine.hpp / .cpp   # YuNet detection & SFace recognition pipeline (.npy v1/v2/v3)
│   ├── camera_utils.hpp / .cpp  # V4L2-only camera capture, listing & ambient validation
│   ├── power_monitor.hpp / .cpp # Hardware lid switch & X11 idle/DPMS monitor
│   ├── dbus_listener.hpp / .cpp # Native D-Bus session signal listener (sender/path validated)
│   └── config.hpp / .cpp        # JSON configuration parser, writer & path resolver
├── tests/                       # Unit and multi-DE regression test suites
│   └── test_multi_de.cpp        # Automated tests for DE detection, profiles, and security checks
├── linux-face-unlock.desktop    # Freedesktop Application Menu entry
└── linux-face-unlock.service.in # Hardened systemd --user service unit template
```

---

## 🛠️ Build & Installation

### 1. Install Build Dependencies (Debian / Ubuntu / Linux Mint)

```bash
sudo apt update
sudo apt install -y build-essential cmake pkg-config libopencv-dev libx11-dev libxss-dev libxext-dev libdbus-1-dev libgtk-3-dev nlohmann-json3-dev
```

*(To build only the headless daemon without the GTK3 GUI, pass `-DBUILD_GUI=OFF` to CMake.)*

### 2. Build from Source

```bash
# Build using make shortcut:
make

# Or manually using CMake:
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

This builds the standalone daemon at `build/linux-face-unlock` and the native GTK3 settings/enrollment GUI at `build/linux-face-unlock-gui`.

### 🖥️ Graphical Interface (`linux-face-unlock-gui`)

For a 100% point-and-click experience on Linux Mint (Cinnamon, MATE, XFCE) without editing JSON or using the CLI:

```bash
# Launch from local build (pass --config ./config.json to use local models/data):
./build/linux-face-unlock-gui --config ./config.json
# or
make gui
```

After running `make && make install` or installing the `.deb` package, **"Linux Face Unlock"** also appears directly in your desktop Application Menu (`Settings → System → Security`).

The GUI provides three tabs:
1. **Status & Service:** Displays detected DE, camera, ONNX models, enrollment status, `systemd --user` Start/Stop/Restart controls, autostart on login toggle, and the latest 20 `journalctl --user` log lines.
2. **Face Enrollment & Test:** Guided 5-sample enrollment (`straight`, `left`, `right`, `up`, `down`), embedding deletion with confirmation, and a live diagnostic test showing face detection, cosine similarity vs. threshold, brightness, and sharpness.
3. **Settings:** Native editor for `config.json` (camera device dropdown, DE profile, biometric thresholds, power/lid/DPMS toggles, and retry/standby delays) with atomic saves and daemon restart prompt.

### 3. Enroll Your Face

Run the interactive enrollment tool to capture your facial variations (straight, slight left/right/up/down):

```bash
./build/linux-face-unlock --config ./config.json --enroll
```

The tool will capture 5 consistent samples, extract 128-D normalized embedding vectors, and save them unencrypted with `chmod 0600` permissions (in a `0700` app data directory) into `~/.local/share/linux-face-unlock/user_embeddings.npy`. For relative `embeddings_file` values, resolution checks `~/.local/share/linux-face-unlock/` and legacy `~/.local/share/xfce-face-unlock/` first, then falls back to the directory of `--config` when explicitly specified.

### 4. Diagnostic & Live Test

To test the webcam capture, ambient checks, and real-time similarity score without locking your screen:

```bash
./build/linux-face-unlock --config ./config.json --test
```

### 5. System Diagnostics & Status Check

To inspect your desktop environment auto-detection, camera availability, neural models, enrolled templates, and background daemon status:

```bash
./build/linux-face-unlock --config ./config.json --status
# or
make status
```

### 6. Enable the Background Service (`systemd --user`)

To run the daemon automatically in the background on every desktop login:

#### Option A: System-Wide Installation (Recommended)
```bash
# Build as normal user, then install binary, GUI, desktop entry, ONNX models, and systemd service:
make && make install

# Enable and start the user service:
systemctl --user daemon-reload
systemctl --user enable --now linux-face-unlock.service
```

*(To uninstall later: `make uninstall`)*

#### Option B: Run from Local Workspace Build (Without Root)
```bash
# Copy the local service generated by setup.sh:
mkdir -p ~/.config/systemd/user/
cp build/linux-face-unlock.service ~/.config/systemd/user/
systemctl --user daemon-reload
systemctl --user enable --now linux-face-unlock.service
```

To monitor live service activity and unlock logs:
```bash
journalctl --user -u linux-face-unlock.service -f
```

### 7. Build Debian/Linux Mint Package (`.deb`)

To generate a native `.deb` package ready for distribution via GDebi or APT:

```bash
make package
```
The package will be generated at `build/linux-face-unlock_1.0.0_amd64.deb`.

---

## ⚙️ Configuration (`config.json`)

All profiles, thresholds, and parameters can be tuned in `~/.config/linux-face-unlock/config.json` (saved with `0600` permissions). For safety, `config.json` is **not** auto-loaded from the current working directory; pass `--config <path>` explicitly to use a custom file:

### Desktop Environment Selection
* `desktop_environment`: Target desktop environment profile. Accepted values:
  * `"auto"` *(default)*: Dynamically inspects `$XDG_CURRENT_DESKTOP` (and `$DESKTOP_SESSION`) at startup and selects the matching profile.
  * `"xfce"`: Uses `org.xfce.ScreenSaver` and `xfce4-screensaver-command -d`.
  * `"cinnamon"`: Uses `org.cinnamon.ScreenSaver` and `cinnamon-screensaver-command -d`.
  * `"mate"`: Uses `org.mate.ScreenSaver` and `mate-screensaver-command -d`.
  * `"kde"`, `"gnome"`, `"generic"`: Currently map to `org.freedesktop.ScreenSaver` and `loginctl unlock-session`.
  * `"custom"`: Disables automatic profile assignment, relying strictly on explicit commands and D-Bus settings in `unlock`.

### Precedence & Custom Command Overrides
If specified in `config.json` under `"unlock"`, explicit settings always override the auto-detected or profile defaults:
* `unlock.primary_command`: Command array executed upon biometric match (e.g. `["xfce4-screensaver-command", "-d"]`).
* `unlock.fallback_command`: Fallback command array if primary fails (default `["loginctl", "unlock-session"]`).
* `unlock.query_command`: Command executed as watchdog/fallback to query lock state (e.g. `xfce4-screensaver-command -q`).
* `unlock.screensaver_dbus_dest`: D-Bus session destination (e.g. `org.xfce.ScreenSaver`, `org.cinnamon.ScreenSaver`, `org.freedesktop.ScreenSaver`).
* `unlock.screensaver_dbus_path`: D-Bus object path (e.g. `/org/xfce/ScreenSaver`, `/org/cinnamon/ScreenSaver`, `/org/freedesktop/ScreenSaver`).
* `unlock.screensaver_dbus_interface`: D-Bus interface emitting `ActiveChanged` signal.

### Hardware & Biometric Parameters
* `camera.primary_device`: Device path or persistent symlink (default `/dev/video0`).
* `camera.capture_timeout_seconds`: Maximum camera run time per unlock attempt (default `5.0`).
* `biometrics.cosine_similarity_threshold`: Cosine similarity score required for positive match (default `0.42`, clamped to `0.36`–`0.95`).
* `biometrics.consecutive_matches_required`: Number of consecutive matching frames required (default `2`, clamped to `2`–`10`).
* `biometrics.min_brightness`: Minimum mean pixel brightness required (default `30.0`).
* `biometrics.min_sharpness_laplacian_var`: Minimum focus/sharpness variance required (default `45.0`).
* `unlock.max_consecutive_attempts`: Maximum consecutive recognition attempts upon lock before entering standby (default `2`).
* `unlock.retry_delay_seconds`: Cooldown between consecutive attempts (default `3.0`).
* `unlock.standby_delay_seconds`: Cooldown duration in standby power-save mode (default `30.0`).
* `unlock.check_dpms_state`: Pauses camera attempts if display is sleeping (DPMS Off) and triggers immediately upon display wake (default `true`).
* `unlock.check_lid_state`: Checks hardware lid switch (`/proc/acpi/button/lid`) to pause recognition while closed and trigger instantly upon lid opening (default `true`).
* `unlock.check_user_activity`: Uses native X11 idle detection (`libXss`) to instantly reset standby cooldown when user moves mouse or presses a key (default `true`).

---

## 📄 License

This project is licensed under the **GNU General Public License v3.0 (GPLv3)**. See the [LICENSE](LICENSE) file for complete details.
