#!/usr/bin/env bash
# install-macos.sh — build ModernFlurry.app, install it into /Applications and
# register the screen saver extension it contains.
#
#   scripts/install-macos.sh                configure, build and install
#   scripts/install-macos.sh --test         also build and run the tests first, and
#                                           install only if every test passes
#   scripts/install-macos.sh --no-build     install the existing build as it is
#   scripts/install-macos.sh [options] DIR  use DIR as the build directory
#
# The build directory defaults to ~/Builds/ModernFlurry, outside the repository.
# Sync clients (OneDrive, iCloud Drive) attach attributes to new files, and
# codesign then fails with "resource fork, Finder information, or similar detritus
# not allowed", so a build directory inside one, or inside the repository, gets a
# warning.
#
# Commit first if the build is to be tested: the build label names the commit it
# was built from, with +dirty for uncommitted changes.
#
# The build has already signed the app and the extension with the correct
# entitlements. Do not re-sign here: codesign --force without --entitlements
# strips the extension's sandbox entitlement, and an unsandboxed extension
# will not load.
set -euo pipefail

usage() {
    cat <<'EOF'
usage: scripts/install-macos.sh [--test | --no-build] [BUILD_DIR]
  (no option)  configure, build ModernFlurry.app and install it
  --test       build everything, run the tests, and install only if all pass
  --no-build   install the existing build in BUILD_DIR without building
  BUILD_DIR    the CMake build directory (default: ~/Builds/ModernFlurry)
EOF
}

if [ "$(id -u)" -eq 0 ]; then
    echo "ERROR: Do not run install-macos.sh as root (pluginkit registers per-user)." >&2
    exit 1
fi

RUN_TESTS=0
NO_BUILD=0
RAW_BUILD_DIR=""
for arg in "$@"; do
    case "$arg" in
        --test)     RUN_TESTS=1 ;;
        --no-build) NO_BUILD=1 ;;
        -h|--help)  usage; exit 0 ;;
        -*)         echo "ERROR: unknown option $arg" >&2; usage >&2; exit 2 ;;
        *)
            if [ -n "$RAW_BUILD_DIR" ]; then
                echo "ERROR: more than one build directory given ($RAW_BUILD_DIR, $arg)" >&2
                exit 2
            fi
            RAW_BUILD_DIR="$arg" ;;
    esac
done
if [ "$RUN_TESTS" -eq 1 ] && [ "$NO_BUILD" -eq 1 ]; then
    echo "ERROR: --test builds the tests, so it cannot be combined with --no-build." >&2
    exit 2
fi
RAW_BUILD_DIR="${RAW_BUILD_DIR:-$HOME/Builds/ModernFlurry}"

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -P)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd -P)"
if [ "$NO_BUILD" -eq 0 ]; then
    mkdir -p "$RAW_BUILD_DIR"
fi
if [ -d "$RAW_BUILD_DIR" ]; then
    BUILD_DIR="$(cd "$RAW_BUILD_DIR" && pwd -P)"
else
    BUILD_DIR="$RAW_BUILD_DIR"
fi
SRC="$BUILD_DIR/ModernFlurry.app"
LSREGISTER=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
DEST="/Applications/ModernFlurry.app"
APPEX="$DEST/Contents/PlugIns/ModernFlurryExtension.appex"
EXT_ID="com.ljferdinand.modernflurry.extension"

case "$BUILD_DIR/" in
    "$REPO"/*|*/OneDrive*|*/Library/CloudStorage/*|*"/Mobile Documents/"*)
        echo "WARNING: $BUILD_DIR is inside the repository or a synced folder;" >&2
        echo "         codesign may reject the build (see the top of this script)." >&2 ;;
esac

if [ "$NO_BUILD" -eq 0 ]; then
    if ! command -v cmake >/dev/null 2>&1; then
        echo "ERROR: cmake is not on PATH." >&2
        exit 1
    fi
    echo "==> Configuring $BUILD_DIR"
    cmake -B "$BUILD_DIR" -S "$REPO" -DCMAKE_BUILD_TYPE=Release
    if [ "$RUN_TESTS" -eq 1 ]; then
        echo "==> Building ModernFlurry.app and the tests"
        cmake --build "$BUILD_DIR" --parallel
        echo "==> Running the tests"
        # Side by side, one per CPU: the tests are separate single-threaded programs
        # that write no files.
        if ! ctest --test-dir "$BUILD_DIR" --output-on-failure --parallel "$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"; then
            echo "ERROR: a test failed, so nothing was installed." >&2
            exit 1
        fi
    else
        echo "==> Building ModernFlurry.app"
        cmake --build "$BUILD_DIR" --target ModernFlurryBundle --parallel
    fi
fi

if [ ! -d "$SRC" ]; then
    echo "ERROR: $SRC not found. Run without --no-build to build it." >&2
    exit 1
fi

# Refuse to replace a working install with a build whose signature is broken:
# macOS will not register an unsigned or invalidly signed extension, so the
# screen saver would simply vanish from System Settings.
if ! SIGCHECK="$(codesign --verify --deep --strict "$SRC" 2>&1)"; then
    echo "ERROR: $SRC is not validly signed; installing it would remove the screen saver." >&2
    echo "$SIGCHECK" | sed 's/^/  /' >&2
    echo "Re-run: scripts/install-macos.sh $BUILD_DIR   and look for a codesign error in the build." >&2
    exit 1
fi

# A running System Settings keeps a reference to the previously installed
# extension and shows an empty, inert Options sheet until it is relaunched.
if pgrep -xq "System Settings"; then
    echo "==> Quitting System Settings"
    osascript -e 'quit app "System Settings"' >/dev/null 2>&1 \
        || killall "System Settings" 2>/dev/null || true
    for _ in $(seq 1 25); do
        pgrep -xq "System Settings" || break
        sleep 0.2
    done
fi

# Stop any running instance of the old extension before replacing it.
killall ModernFlurryExtension 2>/dev/null || true

# Remove the old bundle rather than copying over it, so macOS code-signature
# caches are invalidated before the new binary is loaded.
echo "==> Installing $DEST"
rm -rf "$DEST"
ditto "$SRC" "$DEST"

echo "==> Registering the screen saver extension"
# Only the installed copy should be known to macOS. A build copy that is also
# registered (the one installed from, or an old one inside the repository) can be
# launched instead, and if it is stale or unsigned the screen saver is blocked.
{ printf '%s\n' "$SRC"; find "$REPO" -maxdepth 2 -type d -name ModernFlurry.app 2>/dev/null || true; } | sort -u | while read -r app; do
    [ -d "$app" ] || continue
    pluginkit -r "$app/Contents/PlugIns/ModernFlurryExtension.appex" 2>/dev/null || true
    "$LSREGISTER" -u "$app" 2>/dev/null || true
done || true
# Drop any other registered copy of the extension, such as one inside a build
# tree, so nothing can resolve the screen saver to a stale or unsigned copy.
pluginkit -m -v -i "$EXT_ID" 2>/dev/null | awk -F'\t' '{print $NF}' | while read -r path; do
    if [ -n "$path" ] && [ "$path" != "$APPEX" ]; then pluginkit -r "$path" 2>/dev/null || true; fi
done || true
"$LSREGISTER" -f "$DEST"
pluginkit -a "$APPEX"

# Restart the wallpaper agent only now. It caches which copy of an extension to
# launch, and restarting it before registration can pin a stale copy for good.
killall WallpaperAgent 2>/dev/null || true

LISTING="$(pluginkit -m -v -p com.apple.screensaver 2>/dev/null || true)"
if grep -qF "$EXT_ID" <<<"$LISTING"; then
    echo "Installed. Open System Settings -> Screen Saver and choose ModernFlurry."
else
    echo "WARNING: $EXT_ID is not registered. Launch $DEST once, then check:" >&2
    echo "  pluginkit -m -v -p com.apple.screensaver" >&2
    exit 1
fi
