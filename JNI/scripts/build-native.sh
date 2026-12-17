#!/usr/bin/env sh
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

fail() {
    printf '%s\n' "$*" >&2
    exit 1
}

[ "$#" -le 1 ] || fail "Pass at most one native classifier."
CLASSIFIER="${1-linux_amd64}"
[ "$CLASSIFIER" = linux_amd64 ] || fail "Local native packaging supports linux_amd64. Requested '$CLASSIFIER'."
case "$(uname -s):$(uname -m)" in
    Linux:x86_64 | Linux:amd64) ;;
    *) fail "Local native packaging requires a Linux x86-64 host." ;;
esac

BUILD_DIR="$REPO_ROOT/cmake_build"
TARGET_DIR="$REPO_ROOT/JNI/openzl-jni/src/main/resources/lib/$CLASSIFIER"
LIBRARY="libopenzl_jni.so"
SINGLE_CONFIG_OUTPUT="$BUILD_DIR/cli/$LIBRARY"
RELEASE_OUTPUT="$BUILD_DIR/cli/Release/$LIBRARY"

# Remove previous outputs so a failed refresh cannot leave a staged library.
rm -f "$TARGET_DIR/$LIBRARY" "$SINGLE_CONFIG_OUTPUT" "$RELEASE_OUTPUT"
cmake -S "$REPO_ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release \
    "-DOPENZL_JNI_EXPECTED_CLASSIFIER=$CLASSIFIER"
cmake --build "$BUILD_DIR" --config Release --target openzl_jni

OUTPUT="$RELEASE_OUTPUT"
if [ ! -f "$OUTPUT" ] || [ ! -s "$OUTPUT" ]; then
    OUTPUT="$SINGLE_CONFIG_OUTPUT"
fi
[ -f "$OUTPUT" ] && [ -s "$OUTPUT" ] || fail "CMake built openzl_jni without producing $SINGLE_CONFIG_OUTPUT or $RELEASE_OUTPUT."

mkdir -p "$TARGET_DIR"
STAGED="$(mktemp "$TARGET_DIR/.$LIBRARY.XXXXXX")"
trap 'rm -f "$STAGED"' 0
cp -p "$OUTPUT" "$STAGED"
mv -f "$STAGED" "$TARGET_DIR/$LIBRARY"
printf 'Staged %s\n' "$TARGET_DIR/$LIBRARY"
