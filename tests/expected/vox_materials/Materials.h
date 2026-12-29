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
#ifndef TOS_MATERIALS_H
#define TOS_MATERIALS_H

#define EDITOR_OBJECT_ASSET_ID_FIRST 256
#define EDITOR_OBJECT_ASSET_COUNT 2
#define EDITOR_OBJECT_ASSET_TYPE_COUNT 1
#define EDITOR_OBJECT_PRESET_COUNT 1

// id, asset, type, has emitters, colors, bounds [m], index in the presets + 1
static const EditorObjectAsset EDITOR_OBJECT_ASSETS[EDITOR_OBJECT_ASSET_COUNT] = {
    { 256, AA_ID_FLAG_01_VOX, 0, 0, 0xCC3333, 0xD0D0D8, { { -0.031250f, 0.000000f, -0.031250f }, { 0.500000f, 0.312500f, 0.031250f } } }, // flag/flag_01.vox
    { 257, AA_ID_FLAG_01_VOX, 0, 0, 0x2040C0, 0xD0D0D8, { { -0.031250f, 0.000000f, -0.031250f }, { 0.500000f, 0.312500f, 0.031250f } }, 1 }, // flag/flag_02 = flag_01
};

// id of the vox file, colors of its lights, colors of its sections (not persistent)
static const EditorObjectPreset EDITOR_OBJECT_PRESETS[EDITOR_OBJECT_PRESET_COUNT + 1] = {
    { 256, { }, { 0x0, 0x0, 0x12040C0, 0x3909090 } }, // flag/flag_02
};

// name, category (not persistent)
static const EditorObjectAssetType EDITOR_OBJECT_ASSET_TYPES[EDITOR_OBJECT_ASSET_TYPE_COUNT] = {
    { "Flag", EDITOR_OBJECT_ASSET_CATEGORY_FLAG },
};

#endif
