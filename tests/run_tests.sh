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
#     vox/            MagicaVoxel files (scene graph with a rotated object + glow colors, closed cavity) + vox.cfg settings
#                     -> *.modeltxt files + object catalog, compared with tests/expected/vox
#     vox_sections/   MagicaVoxel file with named palette rows (color sections) + color variations (colors.cfg)
#                     -> compared with tests/expected/vox_sections
#     vox_sections_invalid/ invalid colors.cfg files
#     vox_parts/      moving parts (voxtxt) with a chain, a flame on a part + a liquid (vox.cfg)
#                     -> compared with tests/expected/vox_parts
#     vox_parts_invalid/ voxtxt files that can't be converted, used with the model of vox_parts
#     vox_invalid/    MagicaVoxel files that can't be converted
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

# MagicaVoxel files -> modeltxt
run_ok "vox directory" -vox "$(native "$DATA/vox")" "$(native "$OUT/vox")"
for file in lamp/table/lamp_table_01 plant/bush/plant_bush_01 plant/bush/plant_bush_02; do
    same "vox: $(basename "$file")" "$EXPECTED/vox/$file.modeltxt" "$OUT/vox/$file.modeltxt"
done
run_ok "vox file" -vox "$(native "$DATA/vox/lamp/table/lamp_table_01.vox")" "$(native "$OUT/lamp_table_01.modeltxt")"
same "vox file: same result as the directory" "$OUT/vox/lamp/table/lamp_table_01.modeltxt" "$OUT/lamp_table_01.modeltxt"

# Object catalog of a vox directory: contains the hard coded object ids
cp -r "$DATA/vox" "$OUT/objects"
mkdir -p "$OUT/extra" && cp "$DATA/vox/plant/bush/plant_bush_02.vox" "$OUT/extra/stone.vox"
printf '7\n./extra/stone.vox\n./objects/plant/bush/plant_bush_02.vox\n' > "$OUT/catalog.cfg"
run_ok "vox catalog" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/Catalog.h")"
same "vox catalog: table of contents" "$EXPECTED/vox/catalog.cfg" "$OUT/catalog.cfg"
same "vox catalog: header" "$EXPECTED/vox/Catalog.h" "$OUT/Catalog.h"
same "vox catalog: entries" "$EXPECTED/vox/CatalogEntries.h" "$OUT/CatalogEntries.h"
run_ok "vox catalog again" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/Catalog.h")"
same "vox catalog again: no new lines" "$EXPECTED/vox/catalog.cfg" "$OUT/catalog.cfg"
mkdir -p "$OUT/vox_archive"
run_ok "vox files in an archive" "$(native "$OUT/catalog.cfg")" "$(native "$OUT/vox_archive/objects.asset")" -r
if [ "$(grep -c '_VOX' "$OUT/vox_archive/objects.h")" = 4 ]; then pass "vox ids"; else fail "vox ids" "$OUT/vox_archive/objects.h"; fi

run_ok "vox catalog again" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/Catalog.h")"
same "vox catalog again: same ids" "$EXPECTED/vox/Catalog.h" "$OUT/Catalog.h"

# An object with the same name in another directory is an error (the name is the id)
mkdir -p "$OUT/objects/other/bush" && cp "$DATA/vox/plant/bush/plant_bush_01.vox" "$OUT/objects/other/bush/"
run_fail "vox catalog: duplicate name" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/Catalog.h")"
same "vox catalog: duplicate name doesn't change the table of contents" "$EXPECTED/vox/catalog.cfg" "$OUT/catalog.cfg"

# Moved, removed + new files (sorted before the existing ones): the ids of the existing objects don't change
rm "$OUT/objects/plant/bush/plant_bush_01.vox" "$OUT/objects/lamp/table/lamp_table_01.vox"
cp "$DATA/vox/plant/bush/plant_bush_02.vox" "$OUT/objects/plant/bush/plant_bush_00.vox"
run_ok "vox catalog: changed files" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/Catalog.h")"
same "vox catalog: changed files keep their ids" "$EXPECTED/vox/CatalogChanged.h" "$OUT/Catalog.h"
cp "$DATA/vox/lamp/table/lamp_table_01.vox" "$OUT/objects/lamp/table/"
run_ok "vox catalog: restored file" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/Catalog.h")"
if grep -q '{ 256, AA_ID_LAMP_TABLE_01_VOX,' "$OUT/Catalog.h"; then pass "vox catalog: restored file has its old id"; else fail "vox catalog: restored file has its old id" "$OUT/Catalog.h"; fi

# A removed line would change the ids behind it
grep -v '{ 257,' "$OUT/Catalog.h" > "$OUT/CatalogGap.h"
run_fail "vox catalog: gap in the ids" -catalog "$(native "$OUT/catalog.cfg")" ./objects "$(native "$OUT/CatalogGap.h")"

# Named color sections + variations that only differ in their colors (colors.cfg)
run_ok "vox sections" -vox "$(native "$DATA/vox_sections/crafting/pot/pot_01.vox")" "$(native "$OUT/pot_01.modeltxt")"
same "vox sections: model" "$EXPECTED/vox_sections/pot_01.modeltxt" "$OUT/pot_01.modeltxt"
cp -r "$DATA/vox_sections" "$OUT/sections"
printf '7\n' > "$OUT/sections.cfg"
run_ok "vox sections: catalog" -catalog "$(native "$OUT/sections.cfg")" ./sections "$(native "$OUT/Sections.h")"
same "vox sections: variations share the model" "$EXPECTED/vox_sections/Sections.h" "$OUT/Sections.h"
same "vox sections: only the model is in the table of contents" "$EXPECTED/vox_sections/sections.cfg" "$OUT/sections.cfg"
run_ok "vox sections: catalog again" -catalog "$(native "$OUT/sections.cfg")" ./sections "$(native "$OUT/Sections.h")"
same "vox sections: same ids + colors" "$EXPECTED/vox_sections/Sections.h" "$OUT/Sections.h"
same "vox sections: no new lines" "$EXPECTED/vox_sections/sections.cfg" "$OUT/sections.cfg"

run_ok "vox materials: metal, glass + cloth of a voxtxt file" -vox "$(native "$DATA/vox_materials/flag/flag_01.vox")" "$(native "$OUT/flag.modeltxt")"
same "vox materials: model" "$EXPECTED/vox_materials/flag.modeltxt" "$OUT/flag.modeltxt"
rm -rf "$OUT/materials"
cp -r "$DATA/vox_materials" "$OUT/materials"
run_ok "vox fire: a flame per group, not below other voxels" -vox "$(native "$DATA/vox_fire/candles.vox")" "$(native "$OUT/candles.modeltxt")"
same "vox fire: model" "$EXPECTED/vox_fire/candles.modeltxt" "$OUT/candles.modeltxt"
run_ok "vox parts: moving parts, chain, flame + liquid" -vox "$(native "$DATA/vox_parts/lamp.vox")" "$(native "$OUT/lamp.modeltxt")"
same "vox parts: model" "$EXPECTED/vox_parts/lamp.modeltxt" "$OUT/lamp.modeltxt"
for file in "$DATA"/vox_parts_invalid/*.voxtxt; do
    name="$(basename "$file" .voxtxt)"
    mkdir -p "$OUT/parts_$name" && cp "$DATA/vox_parts/lamp.vox" "$OUT/parts_$name/" && cp "$file" "$OUT/parts_$name/lamp.voxtxt"
    run_fail "vox_parts_invalid/$name" -vox "$(native "$OUT/parts_$name/lamp.vox")" "$(native "$OUT/x.modeltxt")"
done
printf '7\n' > "$OUT/materials.cfg"
run_ok "vox materials: catalog" -catalog "$(native "$OUT/materials.cfg")" ./materials "$(native "$OUT/Materials.h")"
same "vox materials: metal variation" "$EXPECTED/vox_materials/Materials.h" "$OUT/Materials.h"
for dir in "$DATA"/vox_sections_invalid/*/; do
    name="$(basename "$dir")"
    mkdir -p "$OUT/invalid_$name/crafting" && cp -r "$dir" "$OUT/invalid_$name/crafting/pot"
    printf '7\n' > "$OUT/invalid.cfg"
    run_fail "vox_sections_invalid/$name" -catalog "$(native "$OUT/invalid.cfg")" "./invalid_$name" "$(native "$OUT/Invalid.h")"
done

for file in "$DATA"/vox_invalid/*.vox; do
    run_fail "vox_invalid/$(basename "$file" .vox)" -vox "$(native "$file")" "$(native "$OUT/x.modeltxt")"
done

# Errors
run_fail "no arguments"
run_fail "unknown option" "$(native "$DATA/assets.cfg")" "$(native "$OUT/x.asset")" -x
for file in "$DATA"/invalid_*.cfg; do
    run_fail "$(basename "$file" .cfg)" "$(native "$file")" "$(native "$OUT/x.asset")" -r
done

echo "$PASSED passed, $FAILED failed"
exit $FAILED
