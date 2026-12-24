#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
JOBS="${JOBS:-$(nproc)}"

build_arch() {
    local arch="$1"
    local toolchain="$2"
    local qt_dir="$3"
    local build_dir="$REPO_DIR/build-${arch}"

    cmake -S "$REPO_DIR" \
        -B "$build_dir" \
        -G "Unix Makefiles" \
        -DCMAKE_MAKE_PROGRAM=/usr/bin/make \
        -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
        -DQT6_MINGW_DIR="$qt_dir" \
        -DBUILD_TESTING=OFF

    cmake --build "$build_dir" -j"$JOBS"
}

QT6_WIN64_DIR="${QT6_WIN64_DIR:-/usr/x86_64-w64-mingw32}"
QT6_WIN32_DIR="${QT6_WIN32_DIR:-/usr/i686-w64-mingw32}"

case "${1:-all}" in
    win64|mingw64)
        build_arch "mingw64" "$REPO_DIR/packaging/toolchain-mingw64.cmake" "$QT6_WIN64_DIR"
        ;;
    win32|mingw32)
        build_arch "mingw32" "$REPO_DIR/packaging/toolchain-mingw32.cmake" "$QT6_WIN32_DIR"
        ;;
    all)
        build_arch "mingw64" "$REPO_DIR/packaging/toolchain-mingw64.cmake" "$QT6_WIN64_DIR"
        build_arch "mingw32" "$REPO_DIR/packaging/toolchain-mingw32.cmake" "$QT6_WIN32_DIR"
        ;;
    *)
        echo "Usage: $0 {all|win64|win32}" >&2
        exit 1
        ;;
esac
