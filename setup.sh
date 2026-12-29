#!/usr/bin/env bash
# ==============================================================================
# setup.sh - Linux Face Unlock Environment Setup & Build Provisioning
# Licensed under GNU General Public License v3.0 (GPLv3)
# ==============================================================================

set -euo pipefail

BASE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$BASE_DIR"

TMP_FILES=()
cleanup() {
    local f
    for f in "${TMP_FILES[@]:-}"; do
        if [ -n "$f" ] && [ -e "$f" ]; then
            rm -f "$f"
        fi
    done
}
trap cleanup EXIT

escape_systemd_exec_arg() {
    local s="$1"
    s="${s//\\/\\\\}"
    s="${s//\"/\\\"}"
    s="${s//%/%%}"
    s="${s//\$/\$\$}"
    printf '%s' "$s"
}

verify_sha256() {
    local file="$1"
    local expected="$2"
    local actual
    actual="$(sha256sum "$file" | awk '{print $1}')"
    [ "$actual" = "$expected" ]
}

echo "============================================================"
echo "  Linux Userspace Face Unlock - Native C++ Build & Setup"
echo "============================================================"

# 1. Check build toolchain & dependencies
MISSING_PKGS=()
for cmd in cmake g++ pkg-config curl sha256sum; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        MISSING_PKGS+=("$cmd")
    fi
done

if [ ${#MISSING_PKGS[@]} -gt 0 ]; then
    echo "[-] Missing essential build tools: ${MISSING_PKGS[*]}" >&2
    echo "    Please run: sudo apt install build-essential cmake pkg-config curl coreutils" >&2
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

# 2. Create directories & secure data directory (refuse symlinks)
for d in "$BASE_DIR/models" "$BASE_DIR/data" "$BASE_DIR/build"; do
    if [ -L "$d" ]; then
        echo "[-] Error: Refusing to operate on symlink directory: $d" >&2
        exit 1
    fi
done
mkdir -p "$BASE_DIR/models" "$BASE_DIR/data" "$BASE_DIR/build"
chmod 700 "$BASE_DIR/data"
echo "[+] Created models/ and secured data/ (chmod 0700)"

# 3. Model Download Helper (HTTPS-only, pinned SHA-256, atomic move)
download_model() {
    local target="$1"
    local min_size="$2"
    local expected_sha256="$3"
    local url1="$4"
    local url2="$5"
    local name="$6"

    if [ -L "$target" ]; then
        echo "[-] Error: Refusing to overwrite symlink model path: $target" >&2
        exit 1
    fi

    if [ -f "$target" ]; then
        if verify_sha256 "$target" "$expected_sha256"; then
            echo "[+] $name already present and SHA-256 verified ($(du -h "$target" | cut -f1))."
            return 0
        fi
        echo "[!] Existing $name failed SHA-256 verification; re-downloading..." >&2
    fi

    local tmp_file
    tmp_file="$(mktemp "$BASE_DIR/models/.model-download.XXXXXX")"
    TMP_FILES+=("$tmp_file")

    local curl_opts=(-fL --proto '=https' --proto-redir '=https' --tlsv1.2 --retry 2 --connect-timeout 15 --progress-bar)

    echo "[*] Downloading $name..."
    if ! curl "${curl_opts[@]}" "$url1" -o "$tmp_file"; then
        echo "[!] Primary download failed. Retrying from mirror..."
        rm -f "$tmp_file"
        tmp_file="$(mktemp "$BASE_DIR/models/.model-download.XXXXXX")"
        TMP_FILES+=("$tmp_file")
        curl "${curl_opts[@]}" "$url2" -o "$tmp_file"
    fi

    local actual_size
    actual_size=$(stat -c%s "$tmp_file" 2>/dev/null || stat -f%z "$tmp_file")
    if [ "$actual_size" -lt "$min_size" ]; then
        echo "[-] Error: Downloaded $name file size ($actual_size bytes) is less than expected ($min_size bytes)." >&2
        exit 1
    fi

    if ! verify_sha256 "$tmp_file" "$expected_sha256"; then
        echo "[-] Error: SHA-256 checksum mismatch for downloaded $name!" >&2
        echo "    Expected: $expected_sha256" >&2
        echo "    Actual:   $(sha256sum "$tmp_file" | awk '{print $1}')" >&2
        exit 1
    fi

    chmod 0644 "$tmp_file"
    mv -f "$tmp_file" "$target"
    echo "[+] Successfully downloaded and verified $name ($(du -h "$target" | cut -f1))."
}

# Pinned OpenCV Zoo commit SHA for both models (Git LFS assets)
OPENCV_ZOO_COMMIT="91fb0290f50896f38a0ab1e558b74b16bc009428"

# 4. Download YuNet face detection model (2022mar version, compatible with OpenCV 4.5.4+)
YUNET_FILE="$BASE_DIR/models/face_detection_yunet_2022mar.onnx"
YUNET_SHA256="50ef07f702a31741ca46a4c0d947773b64143b9362780237bf0d427d6c79bab7"
YUNET_URL_GH="https://github.com/opencv/opencv_zoo/raw/${OPENCV_ZOO_COMMIT}/models/face_detection_yunet/face_detection_yunet_2022mar.onnx"
YUNET_URL_MIRROR="https://media.githubusercontent.com/media/opencv/opencv_zoo/${OPENCV_ZOO_COMMIT}/models/face_detection_yunet/face_detection_yunet_2022mar.onnx"

download_model "$YUNET_FILE" 200000 "$YUNET_SHA256" "$YUNET_URL_GH" "$YUNET_URL_MIRROR" "YuNet Detection Model"

# 5. Download SFace face recognition model (2021dec version)
SFACE_FILE="$BASE_DIR/models/face_recognition_sface_2021dec.onnx"
SFACE_SHA256="0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79"
SFACE_URL_GH="https://github.com/opencv/opencv_zoo/raw/${OPENCV_ZOO_COMMIT}/models/face_recognition_sface/face_recognition_sface_2021dec.onnx"
SFACE_URL_MIRROR="https://media.githubusercontent.com/media/opencv/opencv_zoo/${OPENCV_ZOO_COMMIT}/models/face_recognition_sface/face_recognition_sface_2021dec.onnx"

download_model "$SFACE_FILE" 35000000 "$SFACE_SHA256" "$SFACE_URL_GH" "$SFACE_URL_MIRROR" "SFace Recognition Model"

# 6. Build Native C++ Executable
echo "[*] Configuring and building native C++ executable..."
cmake -B "$BASE_DIR/build" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BASE_DIR/build" -j"$(nproc)"
echo "[+] Build successful: $BASE_DIR/build/linux-face-unlock"
if [ -x "$BASE_DIR/build/linux-face-unlock-gui" ]; then
    echo "[+] GUI build successful: $BASE_DIR/build/linux-face-unlock-gui"
fi

# 7. Generate local systemd --user service unit safely (escaped & atomic)
LOCAL_SERVICE_FILE="$BASE_DIR/build/linux-face-unlock.service"
if [ -L "$LOCAL_SERVICE_FILE" ]; then
    echo "[-] Error: Refusing to overwrite symlink service file: $LOCAL_SERVICE_FILE" >&2
    exit 1
fi
ESCAPED_EXEC_PATH="$(escape_systemd_exec_arg "$BASE_DIR/build/linux-face-unlock")"
ESCAPED_CONFIG_PATH="$(escape_systemd_exec_arg "$BASE_DIR/config.json")"
TMP_SERVICE="$(mktemp "$BASE_DIR/build/.service.XXXXXX")"
TMP_FILES+=("$TMP_SERVICE")

echo "[*] Generating local systemd --user service unit: $LOCAL_SERVICE_FILE..."
cat <<EOF > "$TMP_SERVICE"
[Unit]
Description=Linux Userspace Face Unlock Daemon (Local Build)
After=graphical-session.target
PartOf=graphical-session.target

[Service]
Type=simple
WorkingDirectory=/
ExecStart="${ESCAPED_EXEC_PATH}" --daemon --config "${ESCAPED_CONFIG_PATH}"
Restart=on-failure
RestartSec=3
UMask=0077
NoNewPrivileges=yes
RestrictSUIDSGID=yes
LockPersonality=yes
ProtectKernelTunables=yes
ProtectKernelModules=yes
ProtectControlGroups=yes
RestrictRealtime=yes
RestrictNamespaces=yes
CapabilityBoundingSet=
SystemCallArchitectures=native
StandardOutput=journal
StandardError=journal

[Install]
WantedBy=default.target
EOF
chmod 0644 "$TMP_SERVICE"
mv -f "$TMP_SERVICE" "$LOCAL_SERVICE_FILE"

echo "[+] Local service file generated."
echo "============================================================"
echo "  Setup & Build Completed Successfully!"
echo "============================================================"
echo "Next Steps:"
echo "  1. Launch Settings GUI:     ./build/linux-face-unlock-gui --config ./config.json"
echo "  2. Test live diagnostics:   ./build/linux-face-unlock --config ./config.json --test"
echo "  3. Enroll your face:        ./build/linux-face-unlock --config ./config.json --enroll"
echo "  4. Start daemon manually:   ./build/linux-face-unlock --config ./config.json --daemon"
echo "  5. (Option A) Install system-wide via make:"
echo "     sudo make install"
echo "     systemctl --user daemon-reload"
echo "     systemctl --user enable --now linux-face-unlock.service"
echo "  5. (Option B) Run local build as user service without install:"
echo "     mkdir -p ~/.config/systemd/user/"
echo "     cp \"$LOCAL_SERVICE_FILE\" ~/.config/systemd/user/linux-face-unlock.service"
echo "     systemctl --user daemon-reload"
echo "     systemctl --user enable --now linux-face-unlock.service"
echo "============================================================"
