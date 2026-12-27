#!/bin/bash
# Tests of archive_builder (Linux + Windows, on Windows from Git Bash / the bash of the CI)
#
# Usage: tests/run_tests.sh [path to archive_builder]
#     default: ../build/archive_builder/archive_builder(.exe), build it first with build.sh / build.bat
#
# Test data (tests/data):
#     assets.cfg      one asset of every type the builder handles (wav, objtxt, modeltxt, langtxt, themetxt,
#                     png, bmp, tga, atlastxt + texture, fonttxt + texture, soundtxt + sound, shaders with debug blocks, other files)
#                     -> debug + release archive and the id header, compared byte by byte with tests/expected
#     invalid_*.cfg   archives that have to fail (e.g. nested debug blocks)
#
# The small wav/bmp/tga files are generated test images/sounds, the other files are copies of GameEditor assets
#
# The exit code is the number of failed tests
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DATA="$SCRIPT_DIR/data"
EXPECTED="$SCRIPT_DIR/expected"

BIN="$1"
if [ -z "$BIN" ]; then
    BIN="$SCRIPT_DIR/../../build/archive_builder/archive_builder"
    [ -f "$BIN.exe" ] && BIN="$BIN.exe"
fi

if [ ! -f "$BIN" ]; then
    echo "archive_builder not found: $BIN (build it first: build.sh / build.bat)"
    exit 1
fi

# archive_builder resolves relative paths against its own directory -> absolute native paths
native() { if command -v cygpath > /dev/null; then cygpath -w "$1"; else echo "$1"; fi; }

OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT

PASSED=0
FAILED=0
pass() { PASSED=$((PASSED + 1)); echo "  ok    $1"; }
fail() { FAILED=$((FAILED + 1)); echo "  FAIL  $1"; [ -n "$2" ] && sed 's/^/        /' "$2" | head -20; }
run_ok() { local name="$1"; shift; if "$BIN" "$@" > "$OUT/log" 2>&1; then pass "$name"; else fail "$name (exit code $?)" "$OUT/log"; fi; }
run_fail() { local name="$1"; shift; if "$BIN" "$@" > "$OUT/log" 2>&1; then fail "$name (expected an error)" "$OUT/log"; else pass "$name"; fi; }
same() { if cmp "$2" "$3" > "$OUT/diff" 2>&1; then pass "$1"; else fail "$1" "$OUT/diff"; fi; }

echo "archive_builder tests ($BIN)"

for mode in debug release; do
    flag="-d"
    [ "$mode" = "release" ] && flag="-r"

    mkdir -p "$OUT/$mode"
    run_ok "$mode archive" "$(native "$DATA/assets.cfg")" "$(native "$OUT/$mode/test.asset")" $flag
    same   "$mode archive: expected archive" "$EXPECTED/$mode/test.asset" "$OUT/$mode/test.asset"
    same   "$mode archive: expected id header" "$EXPECTED/$mode/test.h" "$OUT/$mode/test.h"
done

# Debug blocks: only the release archive is different
if cmp -s "$OUT/debug/test.asset" "$OUT/release/test.asset"; then fail "release archive without debug blocks"; else pass "release archive without debug blocks"; fi
same "debug + release: same ids" "$OUT/debug/test.h" "$OUT/release/test.h"

# Every asset of the table of contents (+ the 2 textures of the atlas/font + 1 sound of the sound set) has an id
ASSET_COUNT=$(( $(tail -n +2 "$DATA/assets.cfg" | grep -c .) + 3 ))
ID_COUNT="$(grep -c 'AA_ID_' "$OUT/debug/test.h")"
if [ "$ASSET_COUNT" = "$ID_COUNT" ]; then pass "id per asset ($ID_COUNT)"; else fail "$ID_COUNT ids for $ASSET_COUNT assets"; fi

if grep -q '(7 << 24)' "$OUT/debug/test.h"; then pass "archive id of the table of contents"; else fail "archive id 7 missing in the ids"; fi

# Errors
run_fail "no arguments"
run_fail "unknown option" "$(native "$DATA/assets.cfg")" "$(native "$OUT/x.asset")" -x
for file in "$DATA"/invalid_*.cfg; do
    run_fail "$(basename "$file" .cfg)" "$(native "$file")" "$(native "$OUT/x.asset")" -r
done

echo "$PASSED passed, $FAILED failed"
exit $FAILED
