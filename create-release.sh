#!/usr/bin/env bash
set -euo pipefail

REPOSITORY_DIR="${BCDSCRIBE_REPOSITORY_DIR:-$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)}"
APPIMAGE_PATH="${BCDSCRIBE_APPIMAGE_PATH:-$REPOSITORY_DIR/dist/BCDScribe-x86_64.AppImage}"
EXE_PATH="${BCDSCRIBE_EXE_PATH:-}"
WIN_ZIP_PATH="${BCDSCRIBE_WIN_ZIP_PATH:-$REPOSITORY_DIR/dist/BCDScribe-x86_64-windows.zip}"
PKG_PATH="${BCDSCRIBE_PKG_PATH:-}"
DRY_RUN=0

for argument in "$@"; do
    case "$argument" in
        --dry-run) DRY_RUN=1 ;;
        --help|-h)
            printf 'Usage: ./create-release.sh [--dry-run]\n'
            exit 0
            ;;
        *)
            printf 'Unknown option: %s\n' "$argument" >&2
            exit 2
            ;;
    esac
done

if ! git -C "$REPOSITORY_DIR" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    printf 'Release skipped: not inside a Git working tree.\n' >&2
    exit 0
fi
if ! command -v gh >/dev/null 2>&1; then
    printf 'Release skipped: GitHub CLI (gh) is not installed.\n' >&2
    exit 0
fi
if ! gh auth status --hostname github.com >/dev/null 2>&1; then
    printf 'Release skipped: authenticate GitHub CLI with `gh auth login`.\n' >&2
    exit 0
fi
if (( ! DRY_RUN )) && ! "$REPOSITORY_DIR/ensure-publish-remote.sh"; then
    printf 'Release skipped: could not prepare the GitHub source/fork remotes.\n' >&2
    exit 0
fi
if ! git -C "$REPOSITORY_DIR" remote get-url origin >/dev/null 2>&1; then
    printf 'Release skipped: configure the origin remote first.\n' >&2
    exit 0
fi

BRANCH="$(git -C "$REPOSITORY_DIR" symbolic-ref --quiet --short HEAD || true)"
if [[ -z "$BRANCH" ]]; then
    printf 'Release skipped: the repository is in detached-HEAD state.\n' >&2
    exit 0
fi

ACCOUNT="$(gh api user --jq '.login')"
if [[ "$ACCOUNT" == "UsefulVideos" ]]; then
    REPOSITORY="UsefulVideos/BCDScribe"
    FORK_HAS_RELEASE=1
else
    REPOSITORY="${ACCOUNT}/BCDScribe"
    FORK_PARENT="$(gh api "repos/$REPOSITORY" --jq 'if .fork then .parent.full_name else "" end' 2>/dev/null || true)"
    if [[ "${FORK_PARENT,,}" != "usefulvideos/bcdscribe" ]]; then
        printf 'Release skipped: %s is not a verified fork of UsefulVideos/BCDScribe.\n' \
            "$REPOSITORY" >&2
        exit 0
    fi
    FORK_HAS_RELEASE=0
fi

HEAD_COMMIT="$(git -C "$REPOSITORY_DIR" rev-parse HEAD)"
LATEST_TAG="$(gh release list --repo "$REPOSITORY" --limit 100 --json tagName,isLatest \
    --jq '[.[] | select(.isLatest)] | first | .tagName // empty')"
if [[ "$ACCOUNT" != "UsefulVideos" && -n "$LATEST_TAG" ]]; then
    FORK_HAS_RELEASE=1
fi

if [[ -z "$LATEST_TAG" && "$ACCOUNT" != "UsefulVideos" ]]; then
    LATEST_TAG="$(gh release list --repo UsefulVideos/BCDScribe --limit 100 --json tagName,isLatest \
        --jq '[.[] | select(.isLatest)] | first | .tagName // empty')"
fi

if [[ -z "$LATEST_TAG" ]]; then
    NEXT_TAG="v0.1.0"
    NOTES_START=()
else
    if [[ ! "$LATEST_TAG" =~ ^v([0-9]+)\.([0-9]+)\.([0-9]+)$ ]]; then
        printf 'Release skipped: latest tag %s is not a vMAJOR.MINOR.PATCH version.\n' "$LATEST_TAG" >&2
        exit 0
    fi
    major="${BASH_REMATCH[1]}"
    minor="${BASH_REMATCH[2]}"
    patch="${BASH_REMATCH[3]}"

    if ! git -C "$REPOSITORY_DIR" rev-parse --verify --quiet "refs/tags/$LATEST_TAG" >/dev/null; then
        TAG_REMOTE=origin
        if [[ "$ACCOUNT" != "UsefulVideos" && "$FORK_HAS_RELEASE" == 0 ]]; then
            TAG_REMOTE=upstream
        fi
        git -C "$REPOSITORY_DIR" fetch --quiet "$TAG_REMOTE" "refs/tags/$LATEST_TAG:refs/tags/$LATEST_TAG"
    fi
    RELEASE_COMMIT="$(git -C "$REPOSITORY_DIR" rev-parse "$LATEST_TAG^{commit}")"
    if [[ "$HEAD_COMMIT" == "$RELEASE_COMMIT" && "$FORK_HAS_RELEASE" == 1 ]]; then
        printf 'Release skipped: HEAD is already released as %s.\n' "$LATEST_TAG"
        exit 0
    fi
    if [[ "$HEAD_COMMIT" != "$RELEASE_COMMIT" ]] &&
       ! git -C "$REPOSITORY_DIR" merge-base --is-ancestor "$RELEASE_COMMIT" "$HEAD_COMMIT"; then
        printf 'Release skipped: HEAD does not descend from latest release %s.\n' "$LATEST_TAG" >&2
        exit 0
    fi

    NEXT_PATCH=$((10#$patch + 1))
    NEXT_TAG="v${major}.${minor}.${NEXT_PATCH}"
    NOTES_START=(--notes-start-tag "$LATEST_TAG")
fi

# Prefer the freshly built MinGW-w64 binary from build-mingw64 before dist fallbacks
if [[ -z "$EXE_PATH" ]]; then
    for candidate in \
        "$REPOSITORY_DIR/build-mingw64/bcdscribe.exe" \
        "$REPOSITORY_DIR/build-mingw64/src/bcdscribe.exe" \
        "$REPOSITORY_DIR/build-mingw64/BCDScribe.exe" \
        "$REPOSITORY_DIR/build-mingw64/src/BCDScribe.exe" \
        "$REPOSITORY_DIR/dist/BCDScribe-x86_64.exe" \
        "$REPOSITORY_DIR/dist/BCDScribe.exe"
    do
        if [[ -f "$candidate" ]]; then
            EXE_PATH="$candidate"
            break
        fi
    done
fi

# Build the MinGW-w64 Windows binary on demand if no prebuilt .exe is present yet
if [[ -z "$EXE_PATH" ]] && (( ! DRY_RUN )) &&
   command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1; then
    MINGW_BUILD_DIR="$REPOSITORY_DIR/build-mingw64"
    mkdir -p "$MINGW_BUILD_DIR" "$REPOSITORY_DIR/dist"
    if [[ -f "$MINGW_BUILD_DIR/CMakeCache.txt" ]] && grep -q "CMAKE_GENERATOR:INTERNAL=Ninja" "$MINGW_BUILD_DIR/CMakeCache.txt"; then
        rm -rf "$MINGW_BUILD_DIR" && mkdir -p "$MINGW_BUILD_DIR"
    fi
    if command -v x86_64-w64-mingw32-cmake >/dev/null 2>&1; then
        x86_64-w64-mingw32-cmake -S "$REPOSITORY_DIR" -B "$MINGW_BUILD_DIR" \
            -G "Unix Makefiles" -DCMAKE_MAKE_PROGRAM=/usr/bin/make -DBUILD_TESTING=OFF
    else
        cmake -S "$REPOSITORY_DIR" -B "$MINGW_BUILD_DIR" \
            -G "Unix Makefiles" -DCMAKE_MAKE_PROGRAM=/usr/bin/make \
            -DCMAKE_SYSTEM_NAME=Windows \
            -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc \
            -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++ \
            -DCMAKE_FIND_ROOT_PATH=/usr/x86_64-w64-mingw32 \
            -DBUILD_TESTING=OFF
    fi
    cmake --build "$MINGW_BUILD_DIR" -j"$(nproc)"
    for built_exe in \
        "$MINGW_BUILD_DIR/bcdscribe.exe" \
        "$MINGW_BUILD_DIR/src/bcdscribe.exe" \
        "$MINGW_BUILD_DIR/BCDScribe.exe" \
        "$MINGW_BUILD_DIR/src/BCDScribe.exe"
    do
        if [[ -f "$built_exe" ]]; then
            EXE_PATH="$REPOSITORY_DIR/dist/BCDScribe-x86_64.exe"
            cp -f "$built_exe" "$EXE_PATH"
            break
        fi
    done
fi

# Bundle MinGW-w64 runtime DLLs and Qt6 qwindows plugin into a standalone Windows zip
PACKAGED_WIN_ASSET=""
if [[ -n "$EXE_PATH" && -f "$EXE_PATH" ]] && command -v zip >/dev/null 2>&1; then
    SYSROOT="/usr/x86_64-w64-mingw32"
    STAGE_DIR="$(mktemp -d "${TMPDIR:-/tmp}/bcdscribe-win64.XXXXXX")"
    trap 'rm -rf "$STAGE_DIR"' EXIT
    mkdir -p "$STAGE_DIR/platforms"
    cp -f "$EXE_PATH" "$STAGE_DIR/BCDScribe.exe"

    SEARCH_DIRS=(
        "$SYSROOT/bin"
        "$SYSROOT/lib/qt6/bin"
    )
    OBJDUMP="x86_64-w64-mingw32-objdump"
    if command -v "$OBJDUMP" >/dev/null 2>&1; then
        copy_deps() {
            local file="$1"
            local seen_var="$2"
            local dll found dir
            while IFS= read -r dll; do
                [[ -n "$dll" ]] || continue
                case "${!seen_var}" in
                    *"|${dll,,}|"*) continue ;;
                esac
                eval "${seen_var}=\"\${${seen_var}}${dll,,}|\""
                found=""
                for dir in "${SEARCH_DIRS[@]}"; do
                    if [[ -f "$dir/$dll" ]]; then
                        found="$dir/$dll"
                        break
                    fi
                done
                if [[ -n "$found" ]]; then
                    cp -f "$found" "$STAGE_DIR/"
                    copy_deps "$found" "$seen_var"
                fi
            done < <("$OBJDUMP" -p "$file" 2>/dev/null | awk '/DLL Name:/{print $3}')
        }
        SEEN_DLLS="|"
        copy_deps "$STAGE_DIR/BCDScribe.exe" SEEN_DLLS
        QWINDOWS_SRC="$SYSROOT/lib/qt6/plugins/platforms/qwindows.dll"
        if [[ -f "$QWINDOWS_SRC" ]]; then
            cp -f "$QWINDOWS_SRC" "$STAGE_DIR/platforms/"
            copy_deps "$QWINDOWS_SRC" SEEN_DLLS
        fi
    fi

    if (( ! DRY_RUN )); then
        mkdir -p "$(dirname -- "$WIN_ZIP_PATH")"
        rm -f "$WIN_ZIP_PATH"
        (cd "$STAGE_DIR" && zip -qr "$WIN_ZIP_PATH" .)
        PACKAGED_WIN_ASSET="$WIN_ZIP_PATH"
    fi
fi

# Rebuild Arch package on demand to match the exact release version being published
RELEASE_PKG_VER="${NEXT_TAG#v}"
PKG_DIR="$REPOSITORY_DIR/packaging"

find_matching_pkg() {
    local dir="$1"
    local ver="$2"
    [[ -n "$ver" ]] || return 0
    ls -t \
        "$dir"/bcdscribe-git-"${ver}"-*.pkg.tar.* \
        "$dir"/bcdscribe-git-"${ver}".r*.pkg.tar.* \
        "$REPOSITORY_DIR"/dist/bcdscribe-git-"${ver}"-*.pkg.tar.* \
        "$REPOSITORY_DIR"/dist/bcdscribe-git-"${ver}".r*.pkg.tar.* \
        2>/dev/null | head -n 1 || true
}

if [[ -z "$PKG_PATH" ]]; then
    PKG_PATH="$(find_matching_pkg "$PKG_DIR" "$RELEASE_PKG_VER")"
fi

if [[ -z "$PKG_PATH" ]] && (( ! DRY_RUN )) && command -v makepkg >/dev/null 2>&1; then
    rm -f "$PKG_DIR"/bcdscribe-git-*.pkg.tar.* "$REPOSITORY_DIR"/dist/bcdscribe-git-*.pkg.tar.*
    (
        cd "$PKG_DIR"
        rm -rf src pkg
        BCDSCRIBE_RELEASE_VER="$RELEASE_PKG_VER" makepkg -Cf --noconfirm
        cp -f ./*.pkg.tar.* "$REPOSITORY_DIR/dist/" 2>/dev/null || true
    )
    PKG_PATH="$(find_matching_pkg "$PKG_DIR" "$RELEASE_PKG_VER")"
fi

if [[ -n "$PKG_PATH" && -f "$PKG_PATH" ]]; then
    PKG_BASENAME="$(basename "$PKG_PATH")"
    if [[ "$PKG_BASENAME" != bcdscribe-git-"${RELEASE_PKG_VER}"-* &&
          "$PKG_BASENAME" != bcdscribe-git-"${RELEASE_PKG_VER}".r* ]]; then
        printf 'Error: Arch package %s does not match release version %s.\n' \
            "$PKG_BASENAME" "$RELEASE_PKG_VER" >&2
        exit 1
    fi
elif (( ! DRY_RUN )); then
    printf 'Error: no Arch package matching %s found for %s.\n' \
        "$RELEASE_PKG_VER" "$NEXT_TAG" >&2
    exit 1
fi

ASSETS=()
[[ -f "$APPIMAGE_PATH" ]] && ASSETS+=("$APPIMAGE_PATH")
if [[ -n "$PACKAGED_WIN_ASSET" && -f "$PACKAGED_WIN_ASSET" ]]; then
    ASSETS+=("$PACKAGED_WIN_ASSET")
elif [[ -n "$EXE_PATH" && -f "$EXE_PATH" ]]; then
    ASSETS+=("$EXE_PATH")
fi
[[ -n "$PKG_PATH" && -f "$PKG_PATH" ]] && ASSETS+=("$PKG_PATH")

if (( ${#ASSETS[@]} == 0 )); then
    printf 'Release skipped: no release assets found (checked AppImage at %s and Windows .exe candidates).\n' \
        "$APPIMAGE_PATH" >&2
    exit 0
fi

if (( DRY_RUN )); then
    printf 'Would create %s from commit %s and upload %s (plus bundled Windows zip at %s if zip is available)\n' \
        "$NEXT_TAG" "$HEAD_COMMIT" "${ASSETS[*]}" "$WIN_ZIP_PATH"
    exit 0
fi

cd "$REPOSITORY_DIR"
gh release create "$NEXT_TAG" "${ASSETS[@]}" \
    --repo "$REPOSITORY" \
    --target "$HEAD_COMMIT" \
    --title "BCDScribe $NEXT_TAG" \
    --generate-notes \
    "${NOTES_START[@]}"