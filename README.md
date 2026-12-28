# ArchiveBuilder

Creates the asset archives (`.asset`) of the engine + the C header with the asset ids from a table of contents (`.cfg`).

```
archive_builder <toc.cfg> <out.asset> [-d|-r]
```

* `-d` debug archive (default): the debug blocks of shaders are kept
* `-r` release archive: the shader lines between `// @debug_begin` and `// @debug_end` are removed
* Use absolute paths (relative paths are resolved against the directory of the exe)

The first line of the `.cfg` is the archive id, every other line is an asset (`./` = relative to the `.cfg`).
Supported: `.wav` (qoa), `.ivf` (AV1 video, + the `.wav` file with the same name as its sound), `.soundtxt` (sound set, format: `../cOMS/audio/SoundSet.h`, + its `.wav` files), `.objtxt`, `.modeltxt`, `.langtxt`, `.themetxt`, `.atlastxt` + `.fonttxt` (+ their texture),
`.png`/`.bmp`/`.tga` (qoi), `.fs`/`.vs`/`.hlsl` (optimized + lz4), everything else lz4.

## Build

`build.bat [-d|-r]` (Windows, MSVC, x64/arm64) or `build.sh [-d|-r]` (Linux, g++, x86_64/aarch64), output `../build/archive_builder/`.
Needs cOMS next to this repository (`../cOMS`).

Third party code (stb_image) is vendored in `third_party/`, versions and licenses are listed in `third_party/README.md`.

## Tests

`bash tests/run_tests.sh [path to archive_builder]` builds a debug + release archive of `tests/data/assets.cfg`
(one asset of every type) and compares the archives + id headers byte by byte with `tests/expected`.
The GitHub workflow runs it on Windows + Linux, x64 + arm64, debug + release.

After an intended change of the archive format, update `tests/expected`:

```sh
../build/archive_builder/archive_builder "$PWD/tests/data/assets.cfg" "$PWD/tests/expected/debug/test.asset" -d
../build/archive_builder/archive_builder "$PWD/tests/data/assets.cfg" "$PWD/tests/expected/release/test.asset" -r
```
