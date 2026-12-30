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
#     vox_models.cfg  one model per feature of the MagicaVoxel converter (vox*/) -> release archive
#     vox/            MagicaVoxel files + vox.cfg settings, also used for the object catalog
#     vox_sections/   MagicaVoxel file with color sections + color variations (colors.cfg), also used for the catalog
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

# MagicaVoxel files -> low poly models: color sections, materials, cloth, flames, moving parts, chain + liquid
run_ok "vox models" "$(native "$DATA/vox_models.cfg")" "$(native "$OUT/vox_models.asset")" -r
same   "vox models: expected archive" "$EXPECTED/vox_models.asset" "$OUT/vox_models.asset"

# Object catalog of a vox directory: contains the hard coded object ids
cp -r "$DATA/vox" "$OUT/objects"
mkdir -p "$OUT/extra" && cp "$DATA/vox/plant/bush/plant_bush_02.vox" "$OUT/extra/stone.vox"
printf '7\n./extra/stone.vox\n./objects/plant/bush/plant_bush_02.vox\n' > "$OUT/catalog.cfg"
run_ok "catalog" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/Catalog.h")"
same   "catalog: table of contents" "$EXPECTED/vox/catalog.cfg" "$OUT/catalog.cfg"
same   "catalog: header" "$EXPECTED/vox/Catalog.h" "$OUT/Catalog.h"
same   "catalog: entries" "$EXPECTED/vox/CatalogEntries.h" "$OUT/CatalogEntries.h"

# Moved, removed + new files (sorted before the existing ones): the ids of the existing objects don't change
mkdir -p "$OUT/objects/other/bush" && mv "$OUT/objects/plant/bush/plant_bush_01.vox" "$OUT/objects/other/bush/"
rm "$OUT/objects/lamp/table/lamp_table_01.vox"
cp "$DATA/vox/plant/bush/plant_bush_02.vox" "$OUT/objects/plant/bush/plant_bush_00.vox"
run_ok "catalog: changed files" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/Catalog.h")"
same   "catalog: changed files keep their ids" "$EXPECTED/vox/CatalogChanged.h" "$OUT/Catalog.h"

# A removed line would change the ids behind it
grep -v '{ 257,' "$OUT/Catalog.h" > "$OUT/CatalogGap.h"
run_fail "catalog: gap in the ids" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/CatalogGap.h")"

# Variations that only differ in their colors (colors.cfg)
cp -r "$DATA/vox_sections" "$OUT/sections"
printf '7\n' > "$OUT/sections.cfg"
run_ok "catalog: color variations" -catalog "$(native "$OUT/sections.cfg")" ./sections "$(native "$OUT/Sections.h")"
same   "catalog: color variations share the model" "$EXPECTED/vox_sections/Sections.h" "$OUT/Sections.h"

# Errors
for file in "$DATA"/invalid_*.cfg; do
    run_fail "$(basename "$file" .cfg)" "$(native "$file")" "$(native "$OUT/x.asset")" -r
done

echo "$PASSED passed, $FAILED failed"
exit $FAILED
