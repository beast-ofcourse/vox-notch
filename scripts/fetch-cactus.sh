#!/usr/bin/env bash
# Fetches the pinned Cactus engine, a user-local libc++ toolchain, and the
# Needle 3 + Whistle weights for the Needle backend. No root required.
# Usage: scripts/fetch-cactus.sh [--engine-only|--models-only]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/third_party/cactus"
CACHE="$DEST/.rpm-cache"
MODELS_DIR="${VOX_NEEDLE_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/vox-notch/models}"

FETCH_ENGINE=1
FETCH_MODELS=1
for arg in "$@"; do
    case "$arg" in
        --engine-only) FETCH_MODELS=0 ;;
        --models-only) FETCH_ENGINE=0 ;;
        -h|--help)
            echo "usage: $0 [--engine-only|--models-only]"
            exit 0
            ;;
        *)
            echo "usage: $0 [--engine-only|--models-only]" >&2
            exit 2
            ;;
    esac
done

for cmd in curl sha256sum; do
    command -v "$cmd" >/dev/null || { echo "fetch-cactus: $cmd is required" >&2; exit 1; }
done

sha_of() {
    sha256sum "$1" | cut -d' ' -f1
}

download() {
    local dst="$1" url="$2" want="$3"
    mkdir -p "$(dirname "$dst")"
    if [ -f "$dst" ] && [ "$(sha_of "$dst")" = "$want" ]; then
        echo "ok       $dst (cached)"
        return 0
    fi
    echo "download $url"
    curl -fL --retry 3 --connect-timeout 20 -o "$dst.part" "$url"
    local got
    got="$(sha_of "$dst.part")"
    if [ "$got" != "$want" ]; then
        rm -f "$dst.part"
        echo "fetch-cactus: SHA-256 mismatch for $url" >&2
        echo "  expected $want" >&2
        echo "  got      $got" >&2
        exit 1
    fi
    mv -f "$dst.part" "$dst"
    echo "saved    $dst ($(du -h "$dst" | cut -f1))"
}

if [ "$FETCH_ENGINE" = 1 ]; then
    [ "$(uname -m)" = "x86_64" ] || { echo "fetch-cactus: engine artifacts are linux-x86_64 only" >&2; exit 1; }
    for cmd in rpm2cpio cpio; do
        command -v "$cmd" >/dev/null || { echo "fetch-cactus: $cmd is required to extract libc++" >&2; exit 1; }
    done
    echo "Fetching Cactus 4.2.2 engine and libc++ 22.1.8 headers/runtime..."
    download "$DEST/cactus.h" \
        "https://huggingface.co/Cactus-Compute/cactus/resolve/main/releases/4.2.2/linux-x86_64/cactus.h" \
        "79d1afac0ae2945590b55253de71a69c4e8ac79bd4e7d5d53bafd4ece36bab1b"
    download "$DEST/linux-x86_64/libcactus.a" \
        "https://huggingface.co/Cactus-Compute/cactus/resolve/main/releases/4.2.2/linux-x86_64/libcactus.a" \
        "293170536a490f556aceb51834244d88572366236c7bc8554af1523f6a1b9b63"

    RPMS=(
        "libcxx-22.1.8-4.fc44.x86_64.rpm ef8a6a5622472b0fe89a38596fce00d5a39d9642aceff7a39dcc41f454814516"
        "libcxxabi-22.1.8-4.fc44.x86_64.rpm a2cbbe96714fca3fdd8a6b2343accadeccc1036466b92b69b24af2b19cf90533"
        "libcxx-devel-22.1.8-4.fc44.x86_64.rpm 9c9b15ea4595f11b3d1e49c56d8b58bdea3849390a6a8e8568d18f1527d0dc7f"
        "libcxxabi-devel-22.1.8-4.fc44.x86_64.rpm 93900b4e580e591fe9c5ff2967308bf2b651bf20388e6be07810e946d7fad06e"
    )
    for spec in "${RPMS[@]}"; do
        IFS=' ' read -r rpm sha <<<"$spec"
        download "$CACHE/$rpm" \
            "https://dl.fedoraproject.org/pub/fedora/linux/updates/44/Everything/x86_64/Packages/l/$rpm" \
            "$sha"
    done

    LIBCXX="$DEST/libcxx"
    if [ ! -f "$LIBCXX/usr/include/c++/v1/vector" ] || [ ! -f "$LIBCXX/usr/lib64/libc++.so.1" ] ||
       [ ! -f "$LIBCXX/usr/lib64/libc++abi.so.1" ]; then
        rm -rf "$LIBCXX"
        mkdir -p "$LIBCXX"
        for spec in "${RPMS[@]}"; do
            IFS=' ' read -r rpm _ <<<"$spec"
            (cd "$LIBCXX" && rpm2cpio "$CACHE/$rpm" | cpio -idm --quiet)
        done
    fi
    [ -f "$LIBCXX/usr/include/c++/v1/vector" ] && [ -f "$LIBCXX/usr/lib64/libc++.so.1" ] &&
        [ -f "$LIBCXX/usr/lib64/libc++abi.so.1" ] ||
        { echo "fetch-cactus: libc++ extraction failed" >&2; exit 1; }
    echo "ok       $LIBCXX"
fi

if [ "$FETCH_MODELS" = 1 ]; then
    echo "Fetching Needle 3 and Whistle weights (~52 MB) into $MODELS_DIR ..."
    download "$MODELS_DIR/needle3.cact" \
        "https://huggingface.co/Cactus-Compute/needle3/resolve/main/needle3.cact" \
        "c9d915eca282ed42d1a09b143b592adb4cc6744ffe2d294adf5cfc5548170c38"
    download "$MODELS_DIR/whistle.cact" \
        "https://huggingface.co/Cactus-Compute/whistle/resolve/main/whistle.cact" \
        "b6e02f048568ac5d01a2042556c658061e699acbc0aa2a1439f52f3d461dffeb"
fi

if [ "$FETCH_ENGINE" = 1 ]; then
    echo "Engine ready. Rebuild with: cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j"
fi
