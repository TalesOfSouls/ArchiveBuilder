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
#ifndef TOS_CATALOG_H
#define TOS_CATALOG_H

#define EDITOR_OBJECT_ASSET_ID_FIRST 256
#define EDITOR_OBJECT_ASSET_COUNT 4
#define EDITOR_OBJECT_ASSET_TYPE_COUNT 3
#define EDITOR_OBJECT_PRESET_COUNT 0

// id, asset, type, has emitters, colors, bounds [m], index in the presets + 1
static const EditorObjectAsset EDITOR_OBJECT_ASSETS[EDITOR_OBJECT_ASSET_COUNT] = {
    { 256, 0, 0, 0, 0x000000, 0x000000, { { 0.000000f, 0.000000f, 0.000000f }, { 0.000000f, 0.000000f, 0.000000f } } }, // lamp/table/lamp_table_01.vox
    { 257, AA_ID_PLANT_BUSH_01_VOX, 1, 0, 0x40A040, 0x8A5A30, { { -0.312500f, 0.000000f, -0.312500f }, { 0.312500f, 0.625000f, 0.312500f } } }, // other/bush/plant_bush_01.vox
    { 258, AA_ID_PLANT_BUSH_02_VOX, 2, 1, 0x40A040, 0x40A040, { { -0.125000f, 0.000000f, -0.125000f }, { 0.125000f, 0.250000f, 0.125000f } } }, // plant/bush/plant_bush_02.vox
    { 259, AA_ID_PLANT_BUSH_00_VOX, 2, 0, 0x40A040, 0x40A040, { { -0.125000f, 0.000000f, -0.125000f }, { 0.125000f, 0.250000f, 0.125000f } } }, // plant/bush/plant_bush_00.vox
};

// id of the vox file, colors of its lights, colors of its sections (not persistent)
static const EditorObjectPreset EDITOR_OBJECT_PRESETS[EDITOR_OBJECT_PRESET_COUNT + 1] = {
};

// name, category (not persistent)
static const EditorObjectAssetType EDITOR_OBJECT_ASSET_TYPES[EDITOR_OBJECT_ASSET_TYPE_COUNT] = {
    { "Small Lamp", EDITOR_OBJECT_ASSET_CATEGORY_LAMP },
    { "Bush", EDITOR_OBJECT_ASSET_CATEGORY_OTHER },
    { "Bush", EDITOR_OBJECT_ASSET_CATEGORY_PLANT },
};

#endif
