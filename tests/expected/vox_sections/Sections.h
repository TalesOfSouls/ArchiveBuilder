/**
 * Object ids of the vox files, updated by archive_builder -catalog
 *
 * The hard coded ids are stored in the maps: never change, sort or remove a line. New files are added at the end,
 * a file is identified by its name (the directory may change), a removed file keeps its line without an asset.
 * The variations of colors.cfg have the asset of their vox file + an entry in EDITOR_OBJECT_PRESETS.
 *
 * @copyright Jingga
 * @license   OMS License 2.0
 * @link      https://jingga.app
 */
#pragma once
#ifndef TOS_SECTIONS_H
#define TOS_SECTIONS_H

#define EDITOR_OBJECT_ASSET_ID_FIRST 256
#define EDITOR_OBJECT_ASSET_COUNT 3
#define EDITOR_OBJECT_ASSET_TYPE_COUNT 1
#define EDITOR_OBJECT_PRESET_COUNT 2

// id, asset, type, has emitters, colors, bounds [m], index in the presets + 1
static const EditorObjectAsset EDITOR_OBJECT_ASSETS[EDITOR_OBJECT_ASSET_COUNT] = {
    { 256, AA_ID_POT_01_VOX, 0, 1, 0x4A311E, 0xFFF0A0, { { -0.781250f, -0.008908f, -0.687500f }, { 0.781250f, 2.055517f, 0.687500f } } }, // crafting/pot/pot_01.vox
    { 257, AA_ID_POT_01_VOX, 0, 1, 0x9A7B4E, 0xFFF0A0, { { -0.781250f, -0.008908f, -0.687500f }, { 0.781250f, 2.055517f, 0.687500f } }, 1 }, // crafting/pot/pot_02 = pot_01
    { 258, AA_ID_POT_01_VOX, 0, 1, 0x4A311E, 0xFFF0A0, { { -0.781250f, -0.008908f, -0.687500f }, { 0.781250f, 2.055517f, 0.687500f } }, 2 }, // crafting/pot/pot_03 = pot_01
};

// id of the vox file, colors of its lights, colors of its sections (not persistent)
static const EditorObjectPreset EDITOR_OBJECT_PRESETS[EDITOR_OBJECT_PRESET_COUNT + 1] = {
    { 256, { 0xFFD87F }, { 0x14A4B54, 0x19A7B4E } }, // crafting/pot/pot_02
    { 256, { 0xFFD87F }, { 0x0, 0x0, 0x0, 0x0, 0x1D8B850 } }, // crafting/pot/pot_03
};

// name, category (not persistent)
static const EditorObjectAssetType EDITOR_OBJECT_ASSET_TYPES[EDITOR_OBJECT_ASSET_TYPE_COUNT] = {
    { "Pot", EDITOR_OBJECT_ASSET_CATEGORY_CRAFTING },
};

#endif
