#!/usr/bin/env bash
# Installs VoxNotch for the current user (no root needed).
# Usage: scripts/install-user.sh [--autostart]
set -euo pipefail

AUTOSTART=0
for arg in "$@"; do
    case "$arg" in
        --autostart) AUTOSTART=1 ;;
        *) echo "usage: $0 [--autostart]" >&2; exit 2 ;;
    esac
done

cd "$(dirname "$0")/.."
NEEDLE_READY=0
if [ -f third_party/cactus/linux-x86_64/libcactus.a ] &&
   [ -f third_party/cactus/libcxx/usr/lib64/libc++.so.1 ] &&
   [ -f third_party/cactus/libcxx/usr/include/c++/v1/vector ]; then
    NEEDLE_READY=1
    if [ -f build/CMakeCache.txt ] && ! grep -q '^CMAKE_CXX_COMPILER:.*clang' build/CMakeCache.txt; then
        rm -rf build/CMakeCache.txt build/CMakeFiles
    fi
fi
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build -j"$(nproc)" >/dev/null
NEEDLE_BUILT=0
if [ "$NEEDLE_READY" = 1 ] && [ -f build/libc++.so.1 ] && [ -f build/libc++abi.so.1 ] &&
   [ -f build/CMakeFiles/vox-notch.dir/src/needle.cpp.o ] &&
   ! grep -q '^VOX_NEEDLE:BOOL=OFF' build/CMakeCache.txt; then
    NEEDLE_BUILT=1
fi

BIN_DIR="$HOME/.local/bin"
LIB_DIR="$HOME/.local/lib/vox-notch"
DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}"
APPS_DIR="$DATA_DIR/applications"
ICON_DIR="$DATA_DIR/icons/hicolor/scalable/apps"
CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
CONF_DIR="$CONFIG_HOME/vox-notch"
AUTOSTART_DIR="$CONFIG_HOME/autostart"
mkdir -p "$BIN_DIR" "$LIB_DIR" "$APPS_DIR" "$ICON_DIR" "$CONF_DIR" "$AUTOSTART_DIR"

install -m 0755 build/vox-notch "$LIB_DIR/vox-notch"
if [ "$NEEDLE_BUILT" = 1 ]; then
    install -m 0755 build/libc++.so.1 build/libc++abi.so.1 "$LIB_DIR/"
    touch "$LIB_DIR/needle-enabled"
else
    rm -f "$LIB_DIR/needle-enabled" "$LIB_DIR/libc++.so.1" "$LIB_DIR/libc++abi.so.1"
fi
install -m 0644 assets/vox-notch.svg "$ICON_DIR/vox-notch.svg"

cat >"$BIN_DIR/vox-notch" <<'EOF'
#!/bin/sh
CONF_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/vox-notch"
if [ -r "$CONF_DIR/env" ]; then
    set -a
    . "$CONF_DIR/env"
    set +a
fi

APP="$HOME/.local/lib/vox-notch/vox-notch"
backend="${VOX_BACKEND:-}"
if [ -z "$backend" ] && [ "$#" -eq 0 ]; then
    if ! command -v kdialog >/dev/null 2>&1; then
        echo "vox-notch: kdialog is required to choose a backend; set VOX_BACKEND=kilo, local or needle" >&2
        exit 1
    fi
    backend=$(kdialog --title "VoxNotch" --menu "Choose the AI backend:" \
        kilo "1. Kilo (cloud, fast)" \
        local "2. Local (on-device)" \
        needle "3. Needle (on-device, extreme speed)") || exit 0
fi

case "$backend" in
    kilo)
        unset VOX_LLAMA_SERVER VOX_LLAMA_MODEL VOX_LLAMA_MMPROJ VOX_LLAMA_DEVICE VOX_LLAMA_NGL VOX_LLAMA_PORT VOX_LLAMA_LOG
        export KILO_BASE_URL="https://ai-gateway.kilo.ai/api/v1"
        export KILO_MODEL="nvidia/nemotron-3-nano-omni-30b-a3b-reasoning:free"
        unset KILO_STT_MODEL
        if [ -r "$CONF_DIR/kilo.env" ]; then
            set -a
            . "$CONF_DIR/kilo.env"
            set +a
        fi
        ;;
    local)
        export KILO_BASE_URL="http://127.0.0.1:${VOX_LLAMA_PORT:-8080}/v1"
        export KILO_MODEL="lfm3-omni-2b"
        export KILO_STT_MODEL="$KILO_MODEL"
        if [ -r "$CONF_DIR/local.env" ]; then
            set -a
            . "$CONF_DIR/local.env"
            set +a
        fi
        if [ -z "${VOX_LLAMA_SERVER:-}" ] || [ -z "${VOX_LLAMA_MODEL:-}" ]; then
            msg="Local backend is not configured. Edit $CONF_DIR/local.env"
            if command -v kdialog >/dev/null 2>&1; then
                kdialog --title "VoxNotch" --error "$msg" || true
            else
                echo "vox-notch: $msg" >&2
            fi
            exit 1
        fi
        ;;
    needle)
        unset KILO_BASE_URL KILO_MODEL KILO_STT_MODEL KILO_API_KEY KILO_MAX_STEPS KILO_TIMEOUT_S
        unset VOX_LLAMA_SERVER VOX_LLAMA_MODEL VOX_LLAMA_MMPROJ VOX_LLAMA_DEVICE VOX_LLAMA_NGL VOX_LLAMA_PORT VOX_LLAMA_LOG
        export VOX_BACKEND=needle
        if [ -r "$CONF_DIR/needle.env" ]; then
            set -a
            . "$CONF_DIR/needle.env"
            set +a
        fi
        needle_dir="${VOX_NEEDLE_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/vox-notch/models}"
        needle_err=""
        if [ ! -f "$HOME/.local/lib/vox-notch/needle-enabled" ]; then
            needle_err="Needle support is not built. Run scripts/fetch-cactus.sh, then reinstall."
        elif [ ! -r "$needle_dir/needle3.cact" ] || [ ! -r "$needle_dir/whistle.cact" ]; then
            needle_err="Needle models not found in $needle_dir. Run scripts/fetch-cactus.sh."
        fi
        if [ -n "$needle_err" ]; then
            if command -v kdialog >/dev/null 2>&1; then
                kdialog --title "VoxNotch" --error "$needle_err" || true
            else
                echo "vox-notch: $needle_err" >&2
            fi
            exit 1
        fi
        ;;
    "")
        ;;
    *)
        echo "vox-notch: unknown VOX_BACKEND: $backend" >&2
        exit 2
        ;;
esac

if [ "$#" -gt 0 ]; then
    exec "$APP" "$@"
fi
STATE="${XDG_STATE_HOME:-$HOME/.local/state}/vox-notch"
mkdir -p "$STATE"
LOG="$STATE/vox-notch.log"
if [ -f "$LOG" ] && [ "$(wc -c <"$LOG")" -gt 1048576 ]; then
    mv -f "$LOG" "$LOG.old"
fi
exec "$APP" >>"$LOG" 2>&1
EOF
chmod 0755 "$BIN_DIR/vox-notch"

cat >"$BIN_DIR/vox-notch-stop" <<'EOF'
#!/bin/sh
if pkill -x vox-notch 2>/dev/null; then
    i=0
    while pgrep -x vox-notch >/dev/null 2>&1 && [ "$i" -lt 20 ]; do
        sleep 0.1
        i=$((i + 1))
    done
    if pgrep -x vox-notch >/dev/null 2>&1; then
        pkill -KILL -x vox-notch 2>/dev/null || true
    fi
    msg="Stopped."
else
    msg="Not running."
fi
if command -v notify-send >/dev/null 2>&1; then
    notify-send -a "VoxNotch" "VoxNotch" "$msg" || true
fi
EOF
chmod 0755 "$BIN_DIR/vox-notch-stop"

if [ ! -e "$CONF_DIR/env" ]; then
    cat >"$CONF_DIR/env" <<'EOF'
# Shared settings for VoxNotch. Restart it after editing.
# Backend settings live in kilo.env, local.env and needle.env.
# KILO_API_KEY=your_key_here
# KILO_MAX_STEPS=6
# KILO_TIMEOUT_S=
EOF
fi
if [ ! -e "$CONF_DIR/kilo.env" ]; then
    cat >"$CONF_DIR/kilo.env" <<'EOF'
KILO_BASE_URL=https://ai-gateway.kilo.ai/api/v1
KILO_MODEL=nvidia/nemotron-3-nano-omni-30b-a3b-reasoning:free
EOF
fi
if [ ! -e "$CONF_DIR/local.env" ]; then
    cat >"$CONF_DIR/local.env" <<'EOF'
KILO_BASE_URL=http://127.0.0.1:8080/v1
KILO_MODEL=lfm3-omni-2b
KILO_STT_MODEL=lfm3-omni-2b
VOX_LLAMA_SERVER="$HOME/llama.cpp/build/bin/llama-server"
VOX_LLAMA_MODEL="$HOME/models/lfm3-omni-2b/LFM3-Omni-2B-Q4_K_M.gguf"
VOX_LLAMA_MMPROJ="$HOME/models/lfm3-omni-2b/mmproj-LFM3-Omni-2B-Q8_0.gguf"
VOX_LLAMA_DEVICE=Vulkan0
VOX_LLAMA_NGL=99
EOF
fi
if [ ! -e "$CONF_DIR/needle.env" ]; then
    cat >"$CONF_DIR/needle.env" <<'EOF'
# Needle backend settings. Run scripts/fetch-cactus.sh to download the models.
# VOX_NEEDLE_DIR="$HOME/.local/share/vox-notch/models"
# VOX_NEEDLE_CONF=0.5
# VOX_NEEDLE_THREADS=4
# VOX_NEEDLE_LANG=en
# VOX_NEEDLE_MAX_TOKENS=256
# VOX_NEEDLE_DEBUG=0
EOF
fi

cat >"$APPS_DIR/vox-notch.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=VoxNotch
Comment=Listen for voice tasks and control the desktop
Exec="$BIN_DIR/vox-notch"
Icon=vox-notch
Terminal=false
StartupNotify=false
Categories=Utility;
EOF

cat >"$APPS_DIR/vox-notch-stop.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Stop VoxNotch
Comment=Stop the listening assistant
Exec="$BIN_DIR/vox-notch-stop"
Icon=process-stop
Terminal=false
StartupNotify=false
Categories=Utility;
EOF

if [ "$AUTOSTART" = 1 ]; then
    cat >"$AUTOSTART_DIR/vox-notch.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=VoxNotch
Comment=Start listening for voice tasks at login
Exec=env VOX_BACKEND=kilo "$BIN_DIR/vox-notch"
Icon=vox-notch
Terminal=false
Hidden=false
X-GNOME-Autostart-enabled=true
EOF
else
    rm -f "$AUTOSTART_DIR/vox-notch.desktop"
fi

for f in "$APPS_DIR/vox-notch.desktop" "$APPS_DIR/vox-notch-stop.desktop"; do
    if command -v desktop-file-validate >/dev/null 2>&1; then
        desktop-file-validate "$f"
    fi
done
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$APPS_DIR" >/dev/null 2>&1 || true
fi
if command -v kbuildsycoca6 >/dev/null 2>&1; then
    kbuildsycoca6 --noincremental >/dev/null 2>&1 || true
elif command -v kbuildsycoca5 >/dev/null 2>&1; then
    kbuildsycoca5 --noincremental >/dev/null 2>&1 || true
fi

if [ "$AUTOSTART" = 1 ]; then
    echo "Installed. Starts automatically at login."
else
    echo "Installed. Autostart at login is off."
fi
echo "Launch: $BIN_DIR/vox-notch"
echo "Stop:   $BIN_DIR/vox-notch-stop"
echo "Log:    ${XDG_STATE_HOME:-$HOME/.local/state}/vox-notch/vox-notch.log"
