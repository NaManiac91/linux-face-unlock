#!/usr/bin/env bash
# ==============================================================================
# setup.sh - Linux Face Unlock Environment Setup & Build Provisioning
# Licensed under GNU General Public License v3.0 (GPLv3)
# ==============================================================================

set -euo pipefail

BASE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$BASE_DIR"

echo "============================================================"
echo "  Linux Userspace Face Unlock - Native C++ Build & Setup"
echo "============================================================"

# 1. Check build toolchain & dependencies
MISSING_PKGS=()
for cmd in cmake g++ pkg-config curl; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        MISSING_PKGS+=("$cmd")
    fi
done

if [ ${#MISSING_PKGS[@]} -gt 0 ]; then
    echo "[-] Missing essential build tools: ${MISSING_PKGS[*]}" >&2
    echo "    Please run: sudo apt install build-essential cmake pkg-config curl" >&2
    exit 1
fi

# Check required development libraries via pkg-config
REQUIRED_LIBS=("opencv4" "dbus-1" "x11" "xext" "xscrnsaver" "gtk+-3.0")
for lib in "${REQUIRED_LIBS[@]}"; do
    if ! pkg-config --exists "$lib" 2>/dev/null; then
        echo "[!] Warning: Development package for '$lib' was not found via pkg-config."
        echo "    Ensure required development packages are installed:"
        echo "    sudo apt install -y libopencv-dev libdbus-1-dev libx11-dev libxext-dev libxss-dev libgtk-3-dev nlohmann-json3-dev"
    fi
done

# 2. Create directories & secure data directory
mkdir -p "$BASE_DIR/models"
mkdir -p "$BASE_DIR/data"
chmod 700 "$BASE_DIR/data"
echo "[+] Created models/ and secured data/ (chmod 0700)"

# 3. Model Download Helper
download_model() {
    local target="$1"
    local min_size="$2"
    local url1="$3"
    local url2="$4"
    local name="$5"

    if [ -f "$target" ] && [ "$(stat -c%s "$target" 2>/dev/null || stat -f%z "$target")" -ge "$min_size" ]; then
        echo "[+] $name already present and valid ($(du -h "$target" | cut -f1))."
        return 0
    fi

    echo "[*] Downloading $name..."
    if ! curl -fL --progress-bar "$url1" -o "$target"; then
        echo "[!] Primary download failed. Retrying from mirror..."
        curl -fL --progress-bar "$url2" -o "$target"
    fi

    local actual_size
    actual_size=$(stat -c%s "$target" 2>/dev/null || stat -f%z "$target")
    if [ "$actual_size" -lt "$min_size" ]; then
        echo "[-] Error: Downloaded $name file size ($actual_size bytes) is less than expected ($min_size bytes)." >&2
        rm -f "$target"
        exit 1
    fi
    echo "[+] Successfully downloaded $name ($(du -h "$target" | cut -f1))."
}

# 4. Download YuNet face detection model (2022mar version, compatible with OpenCV 4.5.4+)
YUNET_FILE="$BASE_DIR/models/face_detection_yunet_2022mar.onnx"
YUNET_URL_GH="https://github.com/opencv/opencv_zoo/raw/91fb0290f50896f38a0ab1e558b74b16bc009428/models/face_detection_yunet/face_detection_yunet_2022mar.onnx"
YUNET_URL_MIRROR="https://raw.githubusercontent.com/opencv/opencv_zoo/91fb0290f50896f38a0ab1e558b74b16bc009428/models/face_detection_yunet/face_detection_yunet_2022mar.onnx"

download_model "$YUNET_FILE" 200000 "$YUNET_URL_GH" "$YUNET_URL_MIRROR" "YuNet Detection Model"

# 5. Download SFace face recognition model
SFACE_FILE="$BASE_DIR/models/face_recognition_sface_2021dec.onnx"
SFACE_URL_GH="https://github.com/opencv/opencv_zoo/raw/main/models/face_recognition_sface/face_recognition_sface_2021dec.onnx"
SFACE_URL_MIRROR="https://huggingface.co/opencv/opencv_zoo/resolve/main/models/face_recognition_sface/face_recognition_sface_2021dec.onnx"

download_model "$SFACE_FILE" 35000000 "$SFACE_URL_GH" "$SFACE_URL_MIRROR" "SFace Recognition Model"

# 6. Build Native C++ Executable
echo "[*] Configuring and building native C++ executable..."
cmake -B "$BASE_DIR/build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BASE_DIR/build" -j"$(nproc)"
echo "[+] Build successful: $BASE_DIR/build/linux-face-unlock"
if [ -x "$BASE_DIR/build/linux-face-unlock-gui" ]; then
    echo "[+] GUI build successful: $BASE_DIR/build/linux-face-unlock-gui"
fi

# 7. Generate local systemd --user service unit
LOCAL_SERVICE_FILE="$BASE_DIR/build/linux-face-unlock.service"
echo "[*] Generating local systemd --user service unit: $LOCAL_SERVICE_FILE..."
cat <<EOF > "$LOCAL_SERVICE_FILE"
[Unit]
Description=Linux Userspace Face Unlock Daemon (Local Build)
After=graphical-session.target
PartOf=graphical-session.target

[Service]
Type=simple
WorkingDirectory=$BASE_DIR
ExecStart=$BASE_DIR/build/linux-face-unlock --daemon
Restart=always
RestartSec=3
StandardOutput=journal
StandardError=journal

[Install]
WantedBy=default.target
EOF

echo "[+] Local service file generated."
echo "============================================================"
echo "  Setup & Build Completed Successfully!"
echo "============================================================"
echo "Next Steps:"
echo "  1. Launch Settings GUI:     ./build/linux-face-unlock-gui"
echo "  2. Test live diagnostics:   ./build/linux-face-unlock --test"
echo "  3. Enroll your face:        ./build/linux-face-unlock --enroll"
echo "  4. Start daemon manually:   ./build/linux-face-unlock --daemon"
echo "  5. (Option A) Install system-wide via make:"
echo "     sudo make install"
echo "     systemctl --user daemon-reload"
echo "     systemctl --user enable --now linux-face-unlock.service"
echo "  5. (Option B) Run local build as user service without install:"
echo "     mkdir -p ~/.config/systemd/user/"
echo "     cp $LOCAL_SERVICE_FILE ~/.config/systemd/user/linux-face-unlock.service"
echo "     systemctl --user daemon-reload"
echo "     systemctl --user enable --now linux-face-unlock.service"
echo "============================================================"
