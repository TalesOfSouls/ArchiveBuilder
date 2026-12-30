# ArchiveBuilder

Creates the asset archives (`.asset`) of the engine + the C header with the asset ids from a table of contents (`.cfg`).

```
archive_builder <toc.cfg> <out.asset> [-d|-r]
```

* `-d` debug archive (default): the debug blocks of shaders are kept
* `-r` release archive: the shader lines between `// @debug_begin` and `// @debug_end` are removed
* Use absolute paths (relative paths are resolved against the directory of the exe)

The first line of the `.cfg` is the archive id, every other line is an asset (`./` = relative to the `.cfg`).
Supported: `.vox` (MagicaVoxel, see below), `.wav` (qoa), `.ivf` (AV1 video, + the `.wav` file with the same name as its sound), `.soundtxt` (sound set, format: `../cOMS/audio/SoundSet.h`, + its `.wav` files), `.objtxt`, `.modeltxt`, `.langtxt`, `.themetxt`, `.atlastxt` + `.fonttxt` (+ their texture),
`.png`/`.bmp`/`.tga` (qoi), `.fs`/`.vs`/`.hlsl` (optimized + lz4), everything else lz4.

## MagicaVoxel models

`.vox` files can be used directly in a `.cfg`, they are converted to models while the archive is built (id `AA_ID_<NAME>_VOX`).

* z up / front -y (MagicaVoxel) becomes y up / front +z, the origin is the bottom center, all objects of a file are merged
* The voxels become a low poly surface (see below), only its visible part is created
* Colors with the material `emit` glow and are a light source (max. 4 different glow colors)

A `vox.cfg` file changes the settings of its directory + the directories below it (one setting per line):

| Setting                | Default              |                                                              |
|------------------------|----------------------|--------------------------------------------------------------|
| `voxels_per_meter 64`  | 16                   | scale                                                        |
| `light 0`              | 1                    | 0 = glow colors don't illuminate their surroundings          |
| `fire 1`               | 0                    | 1 = the glow colors are flames: fire particles + flickering light, the voxels are only visible without the particles |
| `liquid water`         | -                    | color section that is a liquid (moving surface), several lines possible |
| `name Small Lamp`      | name of the directory | name of the type in the catalog (only this directory)       |
| `group Tree`           | parent directory     | text behind the name of the type, `-` = nothing              |

Statements that MagicaVoxel can't store (`memory`, `emitter` blocks, materials with an id >= 90) can be written in
`<name>.voxtxt` next to `<name>.vox`. They are added to the model, `emitter` blocks replace the automatic lights + flames.

Materials: the material type of a color in MagicaVoxel (`MATL` chunk) becomes a material of the model, max. 7 different ones per file.
`Metal` (metallic, roughness; metallic 0 + low roughness = glossy, e.g. water or glazed clay) and `Glass` / `Blend` (transparency, roughness)
are supported. Faces behind glass are kept.

Cloth isn't made of voxels: a mesh with a `cloth` material + a texture in the `.voxtxt` file, it is moved by the wind.
The meshes of a `.voxtxt` need `layout pos nrm uv0 col sec`, the sections are the ones of the `.vox` file or additional `section` lines.

```
asset 1 tex cloth/fabric.png

mat 90 flag_cloth
    tex base 1
    # attachment: top, side (left edge) or corners, weight, stiffness, flutter, wind
    cloth side 0.2 0.1 0.6 1
    flags vcolor double
end
```

Moving parts are `part` blocks of the `.voxtxt` file, max. 8 per model. The pivot + length are in meters in the model (x, y = height, z = front),
`voxels` is a box in MagicaVoxel coordinates (first + last voxel, optional only one color section):

```
# part <name> <motion> <pivot>, motion: swing (pendulum), rotate, hang (chain, rope or hinge with physics)
part lantern hang 0 1.375 0
    # hang: length of the flexible chain below the pivot (0 = stiff), max. angle, weight, air drag, effect of the wind
    length 0.75
    angle 45
    weight 1.5
    drag 1
    wind 1
    voxels 0 0 0 6 6 21
end

part pendulum swing 0 1.4375 0.0625
    # axis (hang: hinge, without it the part can move in all directions), max. angle, seconds per swing or rotation (negative = other direction)
    axis 0 0 1
    angle 7
    period 2
    voxels 4 3 10 6 3 22 metal
end

# Box that is a liquid, the same as the setting of vox.cfg
liquid 11 1 1 15 11 1
```

A voxel belongs to the last part that contains it. The automatic lights + flames of a part move with it, own `emitter` blocks use the
name of the part as bone. The faces of a chain are split so that it can bend.

Color sections: the name of a palette row in MagicaVoxel (note next to the palette) becomes a section of the model
(`Pot rim` -> `section pot_rim 0xRRGGBB`), the editor can change its color for every placed object. Rows with the same name
belong together. The most common color of a section is its default color, the other ones are lighter or darker shades of it.
Rows without a name have a fixed color, a model can have 16 sections.

Variations that only have other colors are lines of `colors.cfg` in the directory of the `.vox` file, sections that aren't
listed keep their color:

```
# <name> <vox file> <section> <color> [<section> <color> ...]
pot_02 pot_01 pot_rim 0x4A4B54 pot_bottom 0x9A7B4E
```

`0xRRGGBB:metal` also turns the section into metal (e.g. the iron version of a clay pot), `0xRRGGBB:matte` removes the metal.

A directory with many objects (`category/[group/]type/name_01.vox`) can be turned into an object catalog:

```
archive_builder -catalog <toc.cfg> <vox directory as it is written in the toc> <header.h>
```

The C header is the table of the object ids: every line has a hard coded id + the asset id, type, colors and size of the object
(`<header>Entries.h` contains one entry per type). The command reads the existing ids from the header and only adds new ones:

* new file: next free id
* moved to another directory: keeps its id, objects are identified by their file name
* deleted: the line stays without an asset (warning), the file gets its id back if it is added again

A variation of `colors.cfg` has an id like a file with its name, but the asset of its `.vox` file. Replacing a file by a
variation with the same name keeps the id. The table `EDITOR_OBJECT_PRESETS` of the header contains the colors.

The `.cfg` is updated too, its order (= asset ids) doesn't matter. `.vox` lines outside of the directory are normal assets.
Saved maps contain the object ids: **never change, sort or remove a line of the header**.

### Low poly

The voxels are always turned into a low poly surface (`VoxLowPoly.h`):

1. Single voxels on a flat side + small color noise are removed
2. The steps of round shapes + slopes are smoothed, all other edges are real ones and remain sharp
3. Edges are collapsed as long as the surface stays close to the original one (`VOX_LOWPOLY_ERROR_*`), color borders are kept

The most important settings are `VOX_LOWPOLY_ERROR_MIN`, `_MAX` + `_SIZE` (larger = fewer triangles). The voxels of flexible chains remain.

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
../build/archive_builder/archive_builder "$PWD/tests/data/vox_models.cfg" "$PWD/tests/expected/vox_models.asset" -r
```
