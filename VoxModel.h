/**
 * Converts MagicaVoxel files (*.vox) into the model format of the engine (*.modeltxt, cOMS/object/Model.h)
 *
 * vox:     z = up, front = -y, voxel units
 * model:   y = up, front = +z, meters, origin = bottom center of the model
 *
 * Only the visible faces are used (closed cavities are removed), neighboring faces with the same color are merged.
 * The colors are stored per vertex. Colors with the MagicaVoxel material "emit" become emissive materials, every
 * group of similar glow colors also gets a light emitter (the state of the emissive materials needs 12 bytes).
 *
 * Several objects in a file (scene graph) are merged into one model.
 *
 * Color sections: a named row of the palette (note next to the palette in MagicaVoxel) is a section of the model, its color
 * can be changed for every placed object. Rows with the same name belong to the same section. The colors of a row are
 * shades of the section, the most common one is its color. Rows without a name have a fixed color.
 *
 * Materials: "metal", "glass" + "blend" of MagicaVoxel (metallic, roughness, transparency) become materials of the model, all
 * other colors are rough. The faces behind glass are part of the model.
 *
 * Settings of a directory + its sub directories: vox.cfg (the nearest one that contains the setting is used)
 *      voxels_per_meter <number>   default 16, small objects like weapons need more
 *      light <0|1>                 0 = the emissive colors glow but don't illuminate their surroundings
 *      fire <0|1>                  1 = the emissive voxels are flames: every connected group gets a fire particle emitter
 *      liquid <section>            the surface of this section is a liquid (water, molten metal, ...), can be used several times
 *      name <text>                 name of the objects in the catalog (only the directory itself)
 *      group <text|->              name behind the one of the type, "-" = only the type (e.g. "Oak" + "Tree"),
 *                                  default = name of the parent directory
 *
 * <name>.voxtxt next to <name>.vox (optional): modeltxt statements that MagicaVoxel can't store, e.g. memory +
 *      emitter blocks (particles, light, sound, ...). They are added to the model, emitters replace the automatic lights.
 *      It can also contain meshes, e.g. the textured cloth of a flag: "layout pos nrm uv0 col sec" + vertices, faces and
 *      sections. The numbers of its sections start behind the ones of the vox file.
 *      Moving parts (ModelPart in cOMS/object/Model.h) also need the voxels they consist of, only the ones of a section if
 *      its name is added. Voxel coordinates like in MagicaVoxel, both corners are part of the box:
 *          part pendulum swing 0 1.4 0.1
 *              angle 6
 *              voxels 4 3 10 6 3 22 metal
 *          end
 *      "liquid <x> <y> <z> <x> <y> <z> [<section>]" = the voxels are a liquid, for a single file instead of the setting above
 *
 * colors.cfg (optional): variations of the vox files in the directory that only have different section colors. They get
 *      their own object id in the catalog like a vox file, one variation per line (sections not listed keep their color):
 *      <name> <name of the vox file without its ending> <section> <0xRRGGBB> [<section> <0xRRGGBB> ...]
 *      "0xRRGGBB:metal" + "0xRRGGBB:matte" also change the material of the section, e.g. an iron version of a clay pot
 *
 * @copyright Jingga
 * @license   OMS License 2.0
 * @link      https://jingga.app
 */
#pragma once
#ifndef ARCHIVE_BUILDER_VOX_MODEL_H
#define ARCHIVE_BUILDER_VOX_MODEL_H

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define VOX_DEFAULT_VOXELS_PER_METER 16.0
#define VOX_SETTINGS_FILE "vox.cfg"
#define VOX_EXTRA_EXTENSION ".voxtxt"
#define VOX_COLORS_FILE "colors.cfg"

// Rows of the palette with 8 colors, the first one contains the colors 1 - 8
#define VOX_PALETTE_ROWS 32

// Max. sections of a model, same as MODEL_SECTION_MAX
#define VOX_SECTIONS_MAX 16

// Max. size of the merged objects of a file [voxels]
#define VOX_SIZE_MAX 1024
#define VOX_VOLUME_MAX (256ULL * 1024 * 1024)

// Moving parts of a model, same as MODEL_PART_MAX
#define VOX_PARTS_MAX 8

// Max. meshes of a model (SCENE2_EDITOR_ASSET_MESHES_MAX of the editor)
#define VOX_MESHES_MAX 16

// The faces of a flexible chain/string are split, every part of it can be bent [voxels]
#define VOX_CHAIN_STEP 2

// Layer of a voxel: moving part + 1 (0 = doesn't move) + flags
#define VOX_LAYER_PART 0x0F
#define VOX_LAYER_FLAME 0x10
#define VOX_LAYER_LIQUID 0x20

// Different metal + glass materials of a model
#define VOX_SURFACES_MAX 7

// Vertex layout of the meshes in a voxtxt file
#define VOX_EXTRA_LAYOUT "layout pos nrm uv0 col sec"

// Flags of the section colors: is set + other material, same as MAP_OBJECT_SECTION_*
#define VOX_CATALOG_COLOR_SET 0x01000000
#define VOX_CATALOG_METAL 0x02000000
#define VOX_CATALOG_MATTE 0x04000000

// Groups of glow colors, every group has its own material + light emitter
#define VOX_GLOW_GROUPS_MAX 4

// Max. emitters of a model (EDITOR_OBJECT_EMITTERS_TYPE_MAX of the editor)
#define VOX_EMITTERS_MAX 16

// Colors with a larger distance are different glow groups [degree]
#define VOX_GLOW_HUE_DISTANCE 50.0

// Threads used to convert many files
#define VOX_THREADS_MAX 16

/**
 * Calls work(index) for every index in [0, count), several indices are handled at the same time
 */
template<typename Work>
void vox_parallel(int32_t count, const Work& work)
{
    std::atomic<int32_t> next(0);
    const auto run = [&]() {
        for (int32_t i = next++; i < count; i = next++) {
            work(i);
        }
    };

    const int32_t cpus = (int32_t) std::thread::hardware_concurrency();
    int32_t thread_count = cpus < 1 ? 1 : cpus;
    thread_count = thread_count > VOX_THREADS_MAX ? VOX_THREADS_MAX : thread_count;
    thread_count = thread_count > count ? count : thread_count;

    std::vector<std::thread> threads;
    for (int32_t i = 1; i < thread_count; ++i) {
        threads.emplace_back(run);
    }
    run();
    for (std::thread& thread : threads) {
        thread.join();
    }
}

struct VoxSettings {
    double voxels_per_meter = VOX_DEFAULT_VOXELS_PER_METER;
    bool light = true;
    bool fire = false;
    std::vector<std::string> liquids;
    std::string name;
    std::string group;
};

struct VoxVoxel {
    uint8_t x, y, z, color;
};

struct VoxShape {
    int32_t size[3];
    std::vector<VoxVoxel> voxels;
};

// Position + rotation of an object: rotation[row][column]
struct VoxTransform {
    int32_t rotation[3][3];
    int32_t translation[3];
};

struct VoxNode {
    enum Type { NONE, TRANSFORM, GROUP, SHAPE } type = NONE;
    VoxTransform transform = {};
    bool hidden = false;
    std::vector<int32_t> children;
};

// Material of a color
struct VoxSurface {
    double metallic = 0.0;
    double roughness = 0.85;
    double alpha = 1.0;

    bool operator==(const VoxSurface& other) const
    {
        return metallic == other.metallic && roughness == other.roughness && alpha == other.alpha;
    }
};

// Merged voxels of a file
struct VoxGrid {
    int32_t size[3];
    std::vector<uint8_t> colors;

    // sRGB per color index + is it emissive?
    uint8_t palette[256][3];
    bool emissive[256];
    VoxSurface surfaces[256];

    // Sections in the order of their names
    std::vector<std::string> sections;

    // Section per color index + 1, 0 = none
    uint8_t color_sections[256];

    uint8_t get(int32_t x, int32_t y, int32_t z) const
    {
        return x < 0 || y < 0 || z < 0 || x >= size[0] || y >= size[1] || z >= size[2]
            ? (uint8_t) 0
            : colors[(size_t) x + (size_t) size[0] * ((size_t) y + (size_t) size[1] * (size_t) z)];
    }
};

// Connected emissive voxels, model space
struct VoxFlame {
    double center[2];
    double bottom;
    double width;
    double height;
    double color[3];

    // Moving part + 1, 0 = none
    int32_t part;
};

// Moving part of a voxtxt file
struct VoxPart {
    std::string name;

    // Lower end of the flexible chain [voxels], the voxels above it are split. Not flexible = above the model
    double chain_end;
};

struct VoxGlow {
    // Linear color, max. component = 1
    double color[3];
    double hue;

    // Visible area [m2] + its center (model space)
    double area;
    double center[3];
};

// Variation of a vox file with different section colors (sRGB 0xRRGGBB)
struct VoxPreset {
    std::string name;
    std::string model;
    std::vector<std::pair<std::string, uint32_t>> colors;
};

// Result of a conversion without the text
struct VoxModelInfo {
    double bounds_min[3];
    double bounds_max[3];
    int32_t vertex_count;
    int32_t light_count;

    // The model needs emitters (lights, particles, ...)
    bool has_emitter;

    // Colors of the automatic lights (sRGB 0xRRGGBB)
    uint32_t light_colors[VOX_GLOW_GROUPS_MAX];

    // Colors of a preset per section, 0xFFFFFFFF = color of the model
    uint32_t section_colors[VOX_SECTIONS_MAX];

    // Most common visible colors (sRGB 0xRRGGBB), the second one is clearly different from the first one
    uint32_t color;
    uint32_t color2;
};

// Reads little endian values, a read behind the end sets the error flag
struct VoxReader {
    const uint8_t* pos;
    const uint8_t* end;
    bool failed = false;

    int32_t i32()
    {
        if (end - pos < 4) {
            failed = true;
            pos = end;

            return 0;
        }

        const uint32_t value = (uint32_t) pos[0] | (uint32_t) pos[1] << 8 | (uint32_t) pos[2] << 16 | (uint32_t) pos[3] << 24;
        pos += 4;

        return (int32_t) value;
    }

    std::string text()
    {
        const int32_t length = i32();
        if (length < 0 || end - pos < length) {
            failed = true;
            pos = end;

            return "";
        }

        const std::string value((const char *) pos, (size_t) length);
        pos += length;

        return value;
    }

    // Value of a key in a dictionary, the other entries are skipped
    std::vector<std::pair<std::string, std::string>> dict()
    {
        std::vector<std::pair<std::string, std::string>> values;
        const int32_t count = i32();
        for (int32_t i = 0; i < count && !failed; ++i) {
            const std::string key = text();
            values.push_back({ key, text() });
        }

        return values;
    }
};

static
std::string vox_dict_get(const std::vector<std::pair<std::string, std::string>>& dict, const char* key)
{
    for (const auto& entry : dict) {
        if (entry.first == key) {
            return entry.second;
        }
    }

    return "";
}

/**
 * Rotation of the scene graph: bits 0-1 + 2-3 = column of the value in the first + second row, bits 4-6 = signs of the rows
 */
static
bool vox_rotation(int32_t bits, int32_t out[3][3])
{
    const int32_t first = bits & 3;
    const int32_t second = (bits >> 2) & 3;
    if (first > 2 || second > 2 || first == second) {
        return false;
    }

    memset(out, 0, sizeof(int32_t) * 9);
    out[0][first] = bits & (1 << 4) ? -1 : 1;
    out[1][second] = bits & (1 << 5) ? -1 : 1;
    out[2][3 - first - second] = bits & (1 << 6) ? -1 : 1;

    return true;
}

struct VoxInstance {
    int32_t shape;
    VoxTransform transform;
};

static
bool vox_scene_collect(
    const std::vector<VoxNode>& nodes, int32_t id, const VoxTransform& parent, int32_t depth,
    std::vector<VoxInstance>& instances
)
{
    if (id < 0 || (size_t) id >= nodes.size() || depth > 64) {
        return false;
    }

    const VoxNode& node = nodes[(size_t) id];
    if (node.hidden) {
        return true;
    }

    if (node.type == VoxNode::SHAPE) {
        // The other models are the next frames of an animation
        if (!node.children.empty()) {
            instances.push_back({ node.children[0], parent });
        }

        return true;
    }

    VoxTransform transform = parent;
    if (node.type == VoxNode::TRANSFORM) {
        for (int32_t r = 0; r < 3; ++r) {
            for (int32_t c = 0; c < 3; ++c) {
                transform.rotation[r][c] = 0;
                for (int32_t k = 0; k < 3; ++k) {
                    transform.rotation[r][c] += parent.rotation[r][k] * node.transform.rotation[k][c];
                }
            }

            transform.translation[r] = parent.translation[r];
            for (int32_t k = 0; k < 3; ++k) {
                transform.translation[r] += parent.rotation[r][k] * node.transform.translation[k];
            }
        }
    }

    for (const int32_t child : node.children) {
        if (!vox_scene_collect(nodes, child, transform, depth + 1, instances)) {
            return false;
        }
    }

    return true;
}

/**
 * Sets the sections of the grid
 *
 * @param const std::vector<std::string>&   names   Names of the palette rows (NOTE chunk)
 * @param VoxGrid*                          grid    Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_sections(const std::vector<std::string>& names, VoxGrid* grid)
{
    grid->sections.clear();
    memset(grid->color_sections, 0, sizeof(grid->color_sections));

    for (int32_t i = 0; i < (int32_t) names.size() && i < VOX_PALETTE_ROWS; ++i) {
        std::string name = names[(size_t) i];
        for (char& c : name) {
            c = c >= 'A' && c <= 'Z' ? (char) (c + 32) : c;
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
                c = '_';
            }
        }

        // MagicaVoxel stores "NOTE" as the first name of a palette without names
        if (name.empty() || name == "note") {
            continue;
        }

        size_t section = 0;
        while (section < grid->sections.size() && grid->sections[section] != name) {
            ++section;
        }
        if (section == grid->sections.size()) {
            if (section >= VOX_SECTIONS_MAX) {
                return "Too many color sections (named rows of the palette)";
            }
            grid->sections.push_back(name);
        }

        // The first name is the one at the top of the palette, the first color is at its bottom
        const int32_t row = VOX_PALETTE_ROWS - 1 - i;
        for (int32_t color = row * 8 + 1; color <= row * 8 + 8 && color < 256; ++color) {
            grid->color_sections[color] = (uint8_t) (section + 1);
        }
    }

    return NULL;
}

/**
 * Parses a vox file + merges all of its objects
 *
 * @param const uint8_t*    data    File
 * @param size_t            size    [bytes]
 * @param VoxGrid*          grid    Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_parse(const uint8_t* data, size_t size, VoxGrid* grid)
{
    if (size < 20 || memcmp(data, "VOX ", 4) != 0) {
        return "Not a MagicaVoxel file";
    }

    std::vector<VoxShape> shapes;
    std::vector<VoxNode> nodes;
    std::vector<bool> layers_hidden;
    std::vector<int32_t> node_layers;
    std::vector<std::string> row_names;
    bool has_palette = false;
    memset(grid->emissive, 0, sizeof(grid->emissive));

    VoxReader file = { data + 8, data + size };
    while (file.end - file.pos >= 12) {
        char id[4];
        memcpy(id, file.pos, 4);
        file.pos += 4;
        const int32_t content = file.i32();
        const int32_t children = file.i32();
        if (content < 0 || children < 0 || file.end - file.pos < content) {
            return "Damaged file (chunk size)";
        }

        VoxReader chunk = { file.pos, file.pos + content };
        // The chunks inside of MAIN follow directly
        file.pos += content;

        if (memcmp(id, "SIZE", 4) == 0) {
            VoxShape shape;
            for (int32_t i = 0; i < 3; ++i) {
                shape.size[i] = chunk.i32();
                if (shape.size[i] < 1 || shape.size[i] > 256) {
                    return "Invalid object size";
                }
            }
            shapes.push_back(shape);
        } else if (memcmp(id, "XYZI", 4) == 0) {
            const int32_t count = chunk.i32();
            if (shapes.empty() || count < 0 || (chunk.end - chunk.pos) / 4 < count) {
                return "Damaged file (voxels)";
            }

            VoxShape& shape = shapes.back();
            shape.voxels.resize((size_t) count);
            for (int32_t i = 0; i < count; ++i) {
                VoxVoxel voxel = { chunk.pos[i * 4], chunk.pos[i * 4 + 1], chunk.pos[i * 4 + 2], chunk.pos[i * 4 + 3] };
                if (voxel.x >= shape.size[0] || voxel.y >= shape.size[1] || voxel.z >= shape.size[2]) {
                    return "Voxel outside of the object";
                }
                shape.voxels[(size_t) i] = voxel;
            }
        } else if (memcmp(id, "RGBA", 4) == 0) {
            if (content < 1024) {
                return "Damaged file (palette)";
            }

            // The first color of the file has the index 1
            for (int32_t i = 0; i < 255; ++i) {
                memcpy(grid->palette[i + 1], chunk.pos + i * 4, 3);
            }
            has_palette = true;
        } else if (memcmp(id, "NOTE", 4) == 0) {
            const int32_t count = chunk.i32();
            row_names.clear();
            for (int32_t i = 0; i < count && !chunk.failed; ++i) {
                row_names.push_back(chunk.text());
            }
            if (chunk.failed) {
                return "Damaged file (names of the palette)";
            }
        } else if (memcmp(id, "MATL", 4) == 0) {
            const int32_t color = chunk.i32();
            const auto dict = chunk.dict();
            const std::string type = vox_dict_get(dict, "_type");
            if (!chunk.failed && color >= 0 && color < 256 && (type == "_metal" || type == "_glass" || type == "_blend")) {
                const auto number = [&](const char* key, double fallback) {
                    const std::string value = vox_dict_get(dict, key);

                    return value.empty() ? fallback : oms_min(oms_max(atof(value.c_str()), 0.0), 1.0);
                };

                // Glass is never completely invisible
                VoxSurface* const surface = &grid->surfaces[color];
                surface->metallic = type == "_glass" ? 0.0 : number("_metal", type == "_metal" ? 1.0 : 0.0);
                surface->roughness = oms_max(number("_rough", 0.1), 0.05);
                surface->alpha = type == "_metal" ? 1.0 : 1.0 - oms_min(number("_trans", type == "_glass" ? 0.5 : 0.0), 0.9);
            }
            if (!chunk.failed && color >= 0 && color < 256 && type == "_emit") {
                const std::string emit = vox_dict_get(dict, "_emit");
                grid->emissive[color] = emit.empty() || atof(emit.c_str()) > 0.0;
            }
        } else if (memcmp(id, "LAYR", 4) == 0) {
            const int32_t layer = chunk.i32();
            const auto dict = chunk.dict();
            if (!chunk.failed && layer >= 0 && layer < 1024) {
                if (layers_hidden.size() <= (size_t) layer) {
                    layers_hidden.resize((size_t) layer + 1);
                }
                layers_hidden[(size_t) layer] = vox_dict_get(dict, "_hidden") == "1";
            }
        } else if (memcmp(id, "nTRN", 4) == 0 || memcmp(id, "nGRP", 4) == 0 || memcmp(id, "nSHP", 4) == 0) {
            const int32_t node_id = chunk.i32();
            const auto attributes = chunk.dict();
            if (chunk.failed || node_id < 0 || node_id > 1024 * 1024) {
                return "Damaged file (scene)";
            }

            VoxNode node;
            node.hidden = vox_dict_get(attributes, "_hidden") == "1";
            int32_t layer = -1;
            if (id[1] == 'T') {
                node.type = VoxNode::TRANSFORM;
                node.children.push_back(chunk.i32());
                chunk.i32();
                layer = chunk.i32();
                const int32_t frames = chunk.i32();
                const auto frame = frames > 0 ? chunk.dict() : std::vector<std::pair<std::string, std::string>>();

                const std::string rotation = vox_dict_get(frame, "_r");
                if (!vox_rotation(rotation.empty() ? 4 : atoi(rotation.c_str()), node.transform.rotation)) {
                    return "Invalid rotation in the scene";
                }

                const std::string translation = vox_dict_get(frame, "_t");
                int32_t* const t = node.transform.translation;
                if (!translation.empty() && sscanf(translation.c_str(), "%d %d %d", &t[0], &t[1], &t[2]) != 3) {
                    return "Invalid translation in the scene";
                }
            } else {
                const bool is_shape = id[1] == 'S';
                node.type = is_shape ? VoxNode::SHAPE : VoxNode::GROUP;
                const int32_t count = chunk.i32();
                for (int32_t i = 0; i < count && !chunk.failed; ++i) {
                    node.children.push_back(chunk.i32());
                    if (is_shape) {
                        chunk.dict();
                    }
                }
            }

            if (chunk.failed) {
                return "Damaged file (scene)";
            }

            if (nodes.size() <= (size_t) node_id) {
                nodes.resize((size_t) node_id + 1);
                node_layers.resize((size_t) node_id + 1, -1);
            }
            nodes[(size_t) node_id] = node;
            node_layers[(size_t) node_id] = layer;
        }
    }

    if (shapes.empty()) {
        return "No objects in the file";
    }

    if (!has_palette) {
        return "The file has no palette, save it with MagicaVoxel";
    }

    const char* const section_error = vox_sections(row_names, grid);
    if (section_error) {
        return section_error;
    }

    // The layers are at the end of the file
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (node_layers[i] >= 0 && (size_t) node_layers[i] < layers_hidden.size() && layers_hidden[(size_t) node_layers[i]]) {
            nodes[i].hidden = true;
        }
    }

    std::vector<VoxInstance> instances;
    const VoxTransform identity = { { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }, { 0, 0, 0 } };
    if (nodes.empty() || shapes.size() == 1) {
        // Origin = center of the only object, the position in the scene doesn't matter. Its rotation does.
        if (!nodes.empty() && !vox_scene_collect(nodes, 0, identity, 0, instances)) {
            return "Damaged file (scene)";
        }
        if (instances.size() != 1) {
            instances.clear();
            instances.push_back({ 0, identity });
        }
    } else if (!vox_scene_collect(nodes, 0, identity, 0, instances)) {
        return "Damaged file (scene)";
    }

    // Position of a voxel = rotation * (voxel - size / 2) + translation, calculated for the centers of the voxels * 2
    int32_t min[3] = { INT32_MAX, INT32_MAX, INT32_MAX };
    int32_t max[3] = { INT32_MIN, INT32_MIN, INT32_MIN };
    std::vector<int32_t> positions;
    std::vector<uint8_t> colors;
    for (const VoxInstance& instance : instances) {
        if (instance.shape < 0 || (size_t) instance.shape >= shapes.size()) {
            return "Unknown object in the scene";
        }

        const VoxShape& shape = shapes[(size_t) instance.shape];
        const VoxTransform& t = instance.transform;

        // The box of the object is part of the model -> empty borders can be used to move the origin
        for (int32_t corner = 0; corner < 2; ++corner) {
            for (int32_t r = 0; r < 3; ++r) {
                int32_t value = 2 * t.translation[r];
                for (int32_t c = 0; c < 3; ++c) {
                    const int32_t local = corner ? shape.size[c] - 1 : 0;
                    value += t.rotation[r][c] * (2 * local + 1 - 2 * (shape.size[c] / 2));
                }
                value = (value - 1) >> 1;
                min[r] = oms_min(min[r], value);
                max[r] = oms_max(max[r], value);
            }
        }

        for (const VoxVoxel& voxel : shape.voxels) {
            const int32_t local[3] = { voxel.x, voxel.y, voxel.z };
            for (int32_t r = 0; r < 3; ++r) {
                int32_t value = 2 * t.translation[r];
                for (int32_t c = 0; c < 3; ++c) {
                    value += t.rotation[r][c] * (2 * local[c] + 1 - 2 * (shape.size[c] / 2));
                }
                positions.push_back((value - 1) >> 1);
            }
            colors.push_back(voxel.color);
        }
    }

    if (colors.empty()) {
        return "No visible voxels in the file";
    }

    uint64_t volume = 1;
    for (int32_t i = 0; i < 3; ++i) {
        grid->size[i] = max[i] - min[i] + 1;
        if (grid->size[i] > VOX_SIZE_MAX) {
            return "The model is too large";
        }
        volume *= (uint64_t) grid->size[i];
    }
    if (volume > VOX_VOLUME_MAX) {
        return "The model is too large";
    }

    grid->colors.assign((size_t) volume, 0);
    for (size_t i = 0; i < colors.size(); ++i) {
        const size_t x = (size_t) (positions[i * 3] - min[0]);
        const size_t y = (size_t) (positions[i * 3 + 1] - min[1]);
        const size_t z = (size_t) (positions[i * 3 + 2] - min[2]);
        grid->colors[x + (size_t) grid->size[0] * (y + (size_t) grid->size[1] * z)] = colors[i];
    }

    return NULL;
}

/**
 * Finds the empty voxels that are connected with the outside, the faces of closed cavities are never visible
 */
static
std::vector<bool> vox_outside(const VoxGrid& grid)
{
    // One empty voxel around the model
    const int32_t w = grid.size[0] + 2;
    const int32_t h = grid.size[1] + 2;
    const int32_t d = grid.size[2] + 2;
    std::vector<bool> outside((size_t) w * (size_t) h * (size_t) d, false);
    std::vector<size_t> stack;

    outside[0] = true;
    stack.push_back(0);
    while (!stack.empty()) {
        const size_t index = stack.back();
        stack.pop_back();
        const int32_t x = (int32_t) (index % (size_t) w);
        const int32_t y = (int32_t) (index / (size_t) w % (size_t) h);
        const int32_t z = (int32_t) (index / ((size_t) w * (size_t) h));

        const int32_t next[6][3] = {
            { x - 1, y, z }, { x + 1, y, z }, { x, y - 1, z }, { x, y + 1, z }, { x, y, z - 1 }, { x, y, z + 1 }
        };
        for (const int32_t* const n : next) {
            if (n[0] < 0 || n[1] < 0 || n[2] < 0 || n[0] >= w || n[1] >= h || n[2] >= d) {
                continue;
            }

            const size_t i = (size_t) n[0] + (size_t) w * ((size_t) n[1] + (size_t) h * (size_t) n[2]);
            if (!outside[i] && !grid.get(n[0] - 1, n[1] - 1, n[2] - 1)) {
                outside[i] = true;
                stack.push_back(i);
            }
        }
    }

    return outside;
}

static
double vox_linear(double srgb)
{
    return srgb <= 0.04045 ? srgb / 12.92 : pow((srgb + 0.055) / 1.055, 2.4);
}

// Linear 0.0 - 1.0 -> sRGB 0 - 255
static
int32_t vox_linear_to_srgb(double linear)
{
    const double srgb = linear <= 0.0031308 ? linear * 12.92 : 1.055 * pow(linear, 1.0 / 2.4) - 0.055;

    return (int32_t) (oms_min(oms_max(srgb, 0.0), 1.0) * 255.0 + 0.5);
}

static
double vox_hue(const uint8_t color[3])
{
    const double r = color[0], g = color[1], b = color[2];
    const double max = oms_max(r, oms_max(g, b));
    const double range = max - oms_min(r, oms_min(g, b));
    if (range <= 0.0) {
        return 0.0;
    }

    const double hue = max == r ? (g - b) / range : max == g ? 2.0 + (b - r) / range : 4.0 + (r - g) / range;

    return hue < 0.0 ? hue * 60.0 + 360.0 : hue * 60.0;
}

static
double vox_hue_distance(double a, double b)
{
    const double distance = fabs(a - b);

    return oms_min(distance, 360.0 - distance);
}

static
void vox_append(std::string& text, const char* format, ...)
{
    char line[512];
    va_list args;
    va_start(args, format);
    const int length = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    text.append(line, (size_t) oms_min(length, (int) sizeof(line) - 1));
}

// Shortest text with up to 6 decimal places
static
void vox_append_number(std::string& text, double value)
{
    char number[64];
    int length = snprintf(number, sizeof(number), "%.6f", value);
    while (number[length - 1] == '0') {
        --length;
    }
    if (number[length - 1] == '.') {
        --length;
    }

    if (length == 2 && number[0] == '-' && number[1] == '0') {
        text += '0';
    } else {
        text.append(number, (size_t) length);
    }
}

static
double vox_luminance(const uint8_t color[3])
{
    return 0.299 * color[0] + 0.587 * color[1] + 0.114 * color[2];
}

/**
 * Finds the flames of a model: connected emissive voxels
 *
 * Small spots directly below another voxel are no flames, e.g. the glowing eyes of a skull. Neither are glowing liquids
 * The voxels of the flames get the flag VOX_LAYER_FLAME, they are only visible without the particles
 */
static
std::vector<VoxFlame> vox_flames(const VoxGrid& grid, double unit, size_t max, std::vector<uint8_t>* layers)
{
    std::vector<VoxFlame> flames;
    std::vector<bool> done(grid.colors.size(), false);
    for (size_t i = 0; i < done.size(); ++i) {
        done[i] = (*layers)[i] & VOX_LAYER_LIQUID;
    }
    std::vector<int32_t> open;
    const int32_t w = grid.size[0];
    const int32_t h = grid.size[1];

    for (size_t start = 0; start < grid.colors.size() && flames.size() < max; ++start) {
        if (done[start] || !grid.emissive[grid.colors[start]] || !grid.colors[start]) {
            continue;
        }

        int32_t min[3] = { w, h, grid.size[2] };
        int32_t top[3] = { 0, 0, -1 };
        int32_t max_xy[2] = {};
        double color[3] = {};
        double count = 0.0;
        std::vector<int32_t> voxels;
        done[start] = true;
        open.assign(1, (int32_t) start);
        while (!open.empty()) {
            const int32_t index = open.back();
            open.pop_back();
            voxels.push_back(index);
            const int32_t p[3] = { index % w, index / w % h, index / (w * h) };
            for (int32_t i = 0; i < 3; ++i) {
                min[i] = oms_min(min[i], p[i]);
                color[i] += vox_linear(grid.palette[grid.colors[(size_t) index]][i] / 255.0);
            }
            max_xy[0] = oms_max(max_xy[0], p[0]);
            max_xy[1] = oms_max(max_xy[1], p[1]);
            if (p[2] > top[2]) {
                memcpy(top, p, sizeof(top));
            }
            count += 1.0;

            for (int32_t i = 0; i < 27; ++i) {
                const int32_t x = p[0] + i % 3 - 1;
                const int32_t y = p[1] + i / 3 % 3 - 1;
                const int32_t z = p[2] + i / 9 - 1;
                const uint8_t next = grid.get(x, y, z);
                const size_t next_index = (size_t) (x + w * (y + h * z));
                if (next && grid.emissive[next] && !done[next_index]) {
                    done[next_index] = true;
                    open.push_back((int32_t) next_index);
                }
            }
        }

        if (top[2] - min[2] < 3 && grid.get(top[0], top[1], top[2] + 1)) {
            continue;
        }

        for (const int32_t index : voxels) {
            (*layers)[(size_t) index] |= VOX_LAYER_FLAME;
        }

        VoxFlame flame = {};
        flame.part = (*layers)[start] & VOX_LAYER_PART;
        flame.center[0] = 0.5 * (min[0] + max_xy[0] + 1 - w) * unit;
        flame.center[1] = 0.5 * (h - min[1] - max_xy[1] - 1) * unit;
        flame.bottom = min[2] * unit;
        flame.width = oms_min(max_xy[0] - min[0], max_xy[1] - min[1]) * unit + unit;
        flame.height = (top[2] - min[2] + 1) * unit;
        const double brightest = oms_max(color[0], oms_max(color[1], color[2]));
        for (int32_t i = 0; i < 3; ++i) {
            flame.color[i] = brightest > 0.0 ? color[i] / brightest : 1.0;
        }
        flames.push_back(flame);
    }

    return flames;
}

/**
 * Reads the moving parts + liquids of a voxtxt file + assigns their voxels
 *
 * @param const VoxGrid&            grid    Voxels
 * @param double                    unit    Size of a voxel [m]
 * @param std::string*              extra   Statements of the voxtxt file, the "voxels" + "liquid" lines are removed
 * @param std::vector<uint8_t>*     layers  Layer per voxel (updated)
 * @param std::vector<VoxPart>*     parts   Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_parts_read(
    const VoxGrid& grid, double unit, std::string* extra, std::vector<uint8_t>* layers, std::vector<VoxPart>* parts
)
{
    std::string text;
    bool is_part = false;
    bool has_voxels = false;
    bool is_changed = false;
    double pivot = 0.0;
    for (size_t start = 0; start < extra->size();) {
        size_t end = extra->find('\n', start);
        end = end == std::string::npos ? extra->size() : end;
        const std::string line = extra->substr(start, end - start);
        start = end + 1;

        char name[64];
        char motion[16];
        char section[64] = "";
        double value;
        int32_t box[6];
        if (sscanf(line.c_str(), " part %63s %15s %*f %lf", name, motion, &pivot) == 3) {
            if (parts->size() >= VOX_PARTS_MAX) {
                return "Too many moving parts";
            }
            is_part = true;
            has_voxels = false;
            parts->push_back({ name, 1.0e9 });
        } else if (is_part && sscanf(line.c_str(), " length %lf", &value) == 1) {
            parts->back().chain_end = value > 0.0 ? (pivot - value) / unit : 1.0e9;
        } else if (is_part && sscanf(line.c_str(), " %15s", motion) == 1 && !strcmp(motion, "end")) {
            is_part = false;
            if (!has_voxels) {
                return "A moving part has no voxels";
            }
        } else if ((is_part && sscanf(line.c_str(), " %15s", motion) == 1 && !strcmp(motion, "voxels"))
            || line.compare(0, 7, "liquid ") == 0
        ) {
            if (sscanf(
                line.c_str(), " %*s %d %d %d %d %d %d %63s",
                &box[0], &box[1], &box[2], &box[3], &box[4], &box[5], section
            ) < 6) {
                return "Expected: voxels|liquid <x> <y> <z> <x> <y> <z> [<section>]";
            }
            is_changed = true;

            size_t index = 0;
            while (section[0] && index < grid.sections.size() && grid.sections[index] != section) {
                ++index;
            }
            if (section[0] && index == grid.sections.size()) {
                return "Unknown section of a moving part or liquid";
            }

            for (int32_t z = oms_max(box[2], 0); z <= oms_min(box[5], grid.size[2] - 1); ++z) {
                for (int32_t y = oms_max(box[1], 0); y <= oms_min(box[4], grid.size[1] - 1); ++y) {
                    for (int32_t x = oms_max(box[0], 0); x <= oms_min(box[3], grid.size[0] - 1); ++x) {
                        const uint8_t color = grid.get(x, y, z);
                        const size_t i = (size_t) x + (size_t) grid.size[0] * ((size_t) y + (size_t) grid.size[1] * (size_t) z);
                        if (color && (!section[0] || grid.color_sections[color] == index + 1)) {
                            (*layers)[i] = (uint8_t) (is_part
                                ? ((*layers)[i] & ~VOX_LAYER_PART) | parts->size()
                                : (*layers)[i] | VOX_LAYER_LIQUID);
                            has_voxels = true;
                        }
                    }
                }
            }
            continue;
        }

        text += line + "\n";
    }

    // Files without parts + liquids stay as they are
    if (is_changed) {
        *extra = text;
    }

    return NULL;
}

/**
 * Creates the model of a vox file
 *
 * @param const VoxGrid&        grid        Voxels
 * @param const VoxSettings&    settings    Settings of the directory
 * @param const char*           name        Model name (a-z, 0-9, _)
 * @param const std::string&    extra       Additional statements of the model
 * @param const VoxPreset*      preset      Different section colors (NULL = none)
 * @param std::string*          text        Output: modeltxt (NULL = only the info is needed)
 * @param VoxModelInfo*         info        Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_model_create(
    const VoxGrid& grid, const VoxSettings& settings, const char* name, const std::string& extra_text,
    const VoxPreset* preset, std::string* text, VoxModelInfo* info
)
{
    struct Quad {
        uint8_t color;

        // VOX_LAYER_*
        uint8_t layer;
        uint8_t axis;
        bool positive;

        // Position along the axis + rectangle [voxels]
        int32_t slice, u0, v0, u1, v1;
    };

    const std::vector<bool> outside = vox_outside(grid);
    const int32_t w = grid.size[0] + 2;
    const int32_t h = grid.size[1] + 2;
    std::vector<Quad> quads;

    // Layer << 8 | color, a chain also contains its segment
    std::vector<uint32_t> mask;
    double areas[256] = {};
    double centers[256][3] = {};
    const double unit = 1.0 / settings.voxels_per_meter;

    std::vector<uint8_t> layers(grid.colors.size(), 0);
    std::vector<VoxPart> parts;
    std::string extra = extra_text;
    const char* const part_error = vox_parts_read(grid, unit, &extra, &layers, &parts);
    if (part_error) {
        return part_error;
    }

    bool is_liquid[256] = {};
    for (int32_t color = 1; color < 256; ++color) {
        const size_t section = grid.color_sections[color];
        is_liquid[color] = section
            && std::find(settings.liquids.begin(), settings.liquids.end(), grid.sections[section - 1]) != settings.liquids.end();
    }
    for (size_t i = 0; i < layers.size(); ++i) {
        layers[i] |= is_liquid[grid.colors[i]] ? VOX_LAYER_LIQUID : 0;
    }

    // Every glow group needs a light, the flames get the remaining emitters
    std::vector<double> hues;
    for (const uint8_t color : grid.colors) {
        const double hue = vox_hue(grid.palette[color]);
        const bool is_new = settings.fire && color && grid.emissive[color] && hues.size() < VOX_GLOW_GROUPS_MAX
            && std::all_of(hues.begin(), hues.end(), [&](double h) { return vox_hue_distance(h, hue) > VOX_GLOW_HUE_DISTANCE; });
        if (is_new) {
            hues.push_back(hue);
        }
    }
    const std::vector<VoxFlame> all_flames = settings.fire
        ? vox_flames(grid, unit, VOX_EMITTERS_MAX - hues.size(), &layers)
        : std::vector<VoxFlame>();
    const auto layer_get = [&](int32_t x, int32_t y, int32_t z) {
        return layers[(size_t) x + (size_t) grid.size[0] * ((size_t) y + (size_t) grid.size[1] * (size_t) z)];
    };

    for (int32_t axis = 0; axis < 3; ++axis) {
        // u + v in ascending order
        const int32_t u = axis == 0 ? 1 : 0;
        const int32_t v = axis == 2 ? 1 : 2;
        const int32_t width = grid.size[u];
        const int32_t height = grid.size[v];

        for (int32_t side = 0; side < 2; ++side) {
            for (int32_t slice = 0; slice < grid.size[axis]; ++slice) {
                mask.assign((size_t) width * (size_t) height, 0);
                for (int32_t b = 0; b < height; ++b) {
                    for (int32_t a = 0; a < width; ++a) {
                        int32_t p[3];
                        p[axis] = slice;
                        p[u] = a;
                        p[v] = b;
                        const uint8_t color = grid.get(p[0], p[1], p[2]);
                        if (!color) {
                            continue;
                        }

                        const uint8_t layer = layer_get(p[0], p[1], p[2]);
                        uint32_t key = (uint32_t) layer << 8 | color;
                        const uint32_t part = layer & VOX_LAYER_PART;
                        if (part && p[2] >= parts[part - 1].chain_end) {
                            key |= (uint32_t) (p[2] / VOX_CHAIN_STEP + 1) << 16;
                        }

                        p[axis] += side ? 1 : -1;
                        const size_t index = (size_t) (p[0] + 1)
                            + (size_t) w * ((size_t) (p[1] + 1) + (size_t) h * (size_t) (p[2] + 1));
                        const uint8_t next = grid.get(p[0], p[1], p[2]);

                        // The neighbor can move away or the flame can be hidden
                        const uint8_t next_layer = next ? layer_get(p[0], p[1], p[2]) : 0;
                        if (outside[index]
                            || (next && grid.surfaces[next].alpha < 1.0 && grid.surfaces[color].alpha >= 1.0)
                            || (next && ((layer ^ next_layer) & VOX_LAYER_PART))
                            || ((next_layer & VOX_LAYER_FLAME) && !(layer & VOX_LAYER_FLAME))
                        ) {
                            mask[(size_t) b * (size_t) width + (size_t) a] = key;
                        }
                    }
                }

                for (int32_t b = 0; b < height; ++b) {
                    for (int32_t a = 0; a < width; ++a) {
                        const uint32_t key = mask[(size_t) b * (size_t) width + (size_t) a];
                        if (!key) {
                            continue;
                        }
                        const uint8_t color = (uint8_t) (key & 0xFF);

                        int32_t a1 = a + 1;
                        while (a1 < width && mask[(size_t) b * (size_t) width + (size_t) a1] == key) {
                            ++a1;
                        }

                        int32_t b1 = b + 1;
                        for (bool same = true; b1 < height; ++b1) {
                            for (int32_t i = a; i < a1 && same; ++i) {
                                same = mask[(size_t) b1 * (size_t) width + (size_t) i] == key;
                            }
                            if (!same) {
                                break;
                            }
                        }

                        for (int32_t i = b; i < b1; ++i) {
                            memset(&mask[(size_t) i * (size_t) width + (size_t) a], 0, (size_t) (a1 - a) * sizeof(mask[0]));
                        }

                        const Quad quad = { color, (uint8_t) (key >> 8), (uint8_t) axis, side != 0, slice + side, a, b, a1, b1 };
                        quads.push_back(quad);

                        const double area = (double) (a1 - a) * (double) (b1 - b) * unit * unit;
                        double center[3];
                        center[axis] = quad.slice;
                        center[u] = 0.5 * (a + a1);
                        center[v] = 0.5 * (b + b1);
                        areas[color] += area;
                        for (int32_t i = 0; i < 3; ++i) {
                            centers[color][i] += area * center[i];
                        }
                    }
                }
            }
        }
    }

    // Groups of similar glow colors, the most common ones first
    std::vector<int32_t> order;
    for (int32_t i = 1; i < 256; ++i) {
        if (areas[i] > 0.0) {
            order.push_back(i);
        }
    }
    std::stable_sort(order.begin(), order.end(), [&](int32_t a, int32_t b) { return areas[a] > areas[b]; });

    // Meshes + sections of the voxtxt file
    std::vector<std::string> sections = grid.sections;
    std::vector<uint32_t> extra_colors;
    std::vector<double> extra_positions;
    int32_t extra_section = 0;
    uint8_t extra_vertex_colors[VOX_SECTIONS_MAX][3] = {};
    bool extra_has_color[VOX_SECTIONS_MAX] = {};
    const bool has_extra_mesh = extra.compare(0, 7, "layout ") == 0 || extra.find("\nlayout ") != std::string::npos;
    for (size_t start = 0; start < extra.size();) {
        size_t end = extra.find('\n', start);
        end = end == std::string::npos ? extra.size() : end;
        const std::string line = extra.substr(start, end - start);
        start = end + 1;

        double p[3];
        char section[64];
        unsigned int color;
        if (line.compare(0, 7, "layout ") == 0 && line != VOX_EXTRA_LAYOUT) {
            return "The meshes of a " VOX_EXTRA_EXTENSION " file need: " VOX_EXTRA_LAYOUT;
        } else if (sscanf(line.c_str(), "v %lf %lf %lf", &p[0], &p[1], &p[2]) == 3) {
            extra_positions.insert(extra_positions.end(), p, p + 3);

            // Color of a section that only consists of these meshes
            double c[3];
            int vertex_section;
            if (sscanf(
                line.c_str(), "v %*f %*f %*f %*f %*f %*f %*f %*f %lf %lf %lf %*f %d", &c[0], &c[1], &c[2], &vertex_section
            ) == 4 && vertex_section > 0 && vertex_section <= VOX_SECTIONS_MAX) {
                extra_section = extra_section ? extra_section : vertex_section;
                uint8_t* const vertex_color = extra_vertex_colors[vertex_section - 1];
                for (int32_t i = 0; i < 3 && !extra_has_color[vertex_section - 1]; ++i) {
                    vertex_color[i] = (uint8_t) (oms_min(oms_max(c[i], 0.0), 1.0) * 255.0 + 0.5);
                }
                extra_has_color[vertex_section - 1] = true;
            }
        } else if (sscanf(line.c_str(), "section %63s %x", section, &color) == 2) {
            sections.push_back(section);
            extra_colors.push_back(color & 0xFFFFFF);
        }
    }
    if (sections.size() > VOX_SECTIONS_MAX) {
        return "Too many color sections (vox + " VOX_EXTRA_EXTENSION ")";
    }

    // The color of a section is its most common one, all other ones are shades of it
    memset(info, 0, sizeof(*info));
    memset(info->section_colors, 0xFF, sizeof(info->section_colors));
    uint8_t section_colors[VOX_SECTIONS_MAX][3] = {};
    double shades[256] = {};
    uint8_t colors[256][3];
    memcpy(colors, grid.palette, sizeof(colors));
    for (size_t i = 0; i < grid.sections.size(); ++i) {
        int32_t base = 0;
        for (const int32_t color : order) {
            base = !base && grid.color_sections[color] == i + 1 ? color : base;
        }
        const bool is_extra = !base && extra_has_color[i];
        for (int32_t color = 1; color < 256 && !base; ++color) {
            base = grid.color_sections[color] == i + 1 ? color : 0;
        }

        memcpy(section_colors[i], is_extra ? extra_vertex_colors[i] : grid.palette[base], 3);

        const double luminance = vox_luminance(section_colors[i]);
        for (int32_t color = 1; color < 256; ++color) {
            if (grid.color_sections[color] == i + 1) {
                shades[color] = luminance > 0.0 ? oms_min(vox_luminance(grid.palette[color]) / luminance, 7.9) : 1.0;
            }
        }
    }

    if (preset) {
        for (const auto& entry : preset->colors) {
            size_t section = 0;
            while (section < sections.size() && sections[section] != entry.first) {
                ++section;
            }
            if (section == sections.size()) {
                return "Unknown section in " VOX_COLORS_FILE;
            }

            info->section_colors[section] = entry.second;
            if (section >= grid.sections.size()) {
                extra_colors[section - grid.sections.size()] = entry.second & 0xFFFFFF;
            }
            for (int32_t color = 1; color < 256; ++color) {
                for (int32_t i = 0; i < 3 && grid.color_sections[color] == section + 1; ++i) {
                    const double value = (double) ((entry.second >> (16 - i * 8)) & 0xFF) * shades[color];
                    colors[color][i] = (uint8_t) oms_min(value + 0.5, 255.0);
                }
            }
        }
    }

    int32_t groups[256] = {};
    std::vector<VoxGlow> glows;
    for (const int32_t color : order) {
        if (!grid.emissive[color]) {
            continue;
        }

        const double hue = vox_hue(grid.palette[color]);
        size_t best = 0;
        for (size_t i = 1; i < glows.size(); ++i) {
            if (vox_hue_distance(glows[i].hue, hue) < vox_hue_distance(glows[best].hue, hue)) {
                best = i;
            }
        }
        if (glows.empty()
            || (vox_hue_distance(glows[best].hue, hue) > VOX_GLOW_HUE_DISTANCE && glows.size() < VOX_GLOW_GROUPS_MAX)
        ) {
            best = glows.size();
            glows.push_back({ {}, hue, 0.0, {} });
        }

        VoxGlow& glow = glows[best];
        for (int32_t i = 0; i < 3; ++i) {
            glow.color[i] += areas[color] * vox_linear(colors[color][i] / 255.0);
            glow.center[i] += centers[color][i];
        }
        glow.area += areas[color];
        groups[color] = (int32_t) best + 1;
    }

    const double half[2] = { 0.5 * grid.size[0], 0.5 * grid.size[1] };
    for (VoxGlow& glow : glows) {
        const double max = oms_max(glow.color[0], oms_max(glow.color[1], glow.color[2]));
        const double x = glow.center[0] / glow.area;
        const double y = glow.center[1] / glow.area;
        const double z = glow.center[2] / glow.area;
        glow.center[0] = (x - half[0]) * unit;
        glow.center[1] = z * unit;
        glow.center[2] = (half[1] - y) * unit;
        for (double& value : glow.color) {
            value = max > 0.0 ? value / max : 1.0;
        }
    }

    // Emitters of the voxtxt file replace the automatic ones
    const bool has_extra_emitter = extra.compare(0, 8, "emitter ") == 0 || extra.find("\nemitter ") != std::string::npos;
    const std::vector<VoxFlame> flames = has_extra_emitter ? std::vector<VoxFlame>() : all_flames;

    // Colors of the icon
    if (!order.empty()) {
        const uint8_t* const first = colors[order[0]];
        const uint8_t* second = first;
        double best = 0.0;
        for (const int32_t color : order) {
            const uint8_t* const c = colors[color];
            const double distance = fabs((double) c[0] - first[0]) + fabs((double) c[1] - first[1]) + fabs((double) c[2] - first[2]);
            if (distance < 60.0) {
                continue;
            }

            // Common or eye-catching
            const double score = areas[color] * (grid.emissive[color] ? 8.0 : 1.0);
            if (score > best) {
                best = score;
                second = c;
            }
        }
        info->color = (uint32_t) first[0] << 16 | (uint32_t) first[1] << 8 | first[2];
        info->color2 = (uint32_t) second[0] << 16 | (uint32_t) second[1] << 8 | second[2];

        // The cloth is what everybody recognizes, not its pole
        if (extra_section > 0 && (size_t) extra_section <= sections.size()) {
            const size_t index = (size_t) extra_section - 1;
            const uint32_t preset_color = info->section_colors[index];
            info->color2 = info->color;
            if (preset_color != 0xFFFFFFFF) {
                info->color = preset_color & 0xFFFFFF;
            } else if (index < grid.sections.size()) {
                info->color = (uint32_t) section_colors[index][0] << 16
                    | (uint32_t) section_colors[index][1] << 8 | section_colors[index][2];
            } else {
                info->color = extra_colors[index - grid.sections.size()];
            }
        }
    }

    // Metal + glass, the materials follow the ones of the glow colors
    std::vector<VoxSurface> surfaces;
    for (const int32_t color : order) {
        const VoxSurface& surface = grid.surfaces[color];
        if (groups[color] || surface == VoxSurface()) {
            continue;
        }

        size_t i = 0;
        while (i < surfaces.size() && !(surfaces[i] == surface)) {
            ++i;
        }
        if (i == surfaces.size()) {
            if (i >= VOX_SURFACES_MAX) {
                return "Too many different metal + glass materials";
            }
            surfaces.push_back(surface);
        }
        groups[color] = (int32_t) (glows.size() + i) + 1;
    }

    info->vertex_count = (int32_t) (quads.size() * 4 + extra_positions.size() / 3);
    info->light_count = settings.light && !has_extra_emitter ? (int32_t) glows.size() : 0;
    info->has_emitter = info->light_count || !flames.empty() || has_extra_emitter;

    for (int32_t i = 0; i < info->light_count; ++i) {
        const double* const color = glows[(size_t) i].color;
        info->light_colors[i] = (uint32_t) vox_linear_to_srgb(color[0]) << 16
            | (uint32_t) vox_linear_to_srgb(color[1]) << 8 | (uint32_t) vox_linear_to_srgb(color[2]);
    }

    // Corners of the quads in model space
    const auto corner = [&](const Quad& quad, int32_t a, int32_t b, double out[3]) {
        double p[3];
        p[quad.axis] = quad.slice;
        p[quad.axis == 0 ? 1 : 0] = a;
        p[quad.axis == 2 ? 1 : 2] = b;
        out[0] = (p[0] - half[0]) * unit;
        out[1] = p[2] * unit;
        out[2] = (half[1] - p[1]) * unit;
    };
    for (int32_t i = 0; i < 3; ++i) {
        info->bounds_min[i] = 1e9;
        info->bounds_max[i] = -1e9;
    }
    for (const Quad& quad : quads) {
        double lo[3];
        double hi[3];
        corner(quad, quad.u0, quad.v0, lo);
        corner(quad, quad.u1, quad.v1, hi);
        for (int32_t i = 0; i < 3; ++i) {
            info->bounds_min[i] = oms_min(info->bounds_min[i], oms_min(lo[i], hi[i]));
            info->bounds_max[i] = oms_max(info->bounds_max[i], oms_max(lo[i], hi[i]));
        }
    }

    for (size_t i = 0; i < extra_positions.size(); ++i) {
        info->bounds_min[i % 3] = oms_min(info->bounds_min[i % 3], extra_positions[i]);
        info->bounds_max[i % 3] = oms_max(info->bounds_max[i % 3], extra_positions[i]);
    }

    if (!text) {
        return NULL;
    }

    text->clear();
    text->reserve(quads.size() * 280 + 2048);
    vox_append(*text, "version 1\n# Created from %s.vox, bottom center = origin, front = +z, units = meters\nmodel %s\n\n", name, name);

    if (!grid.sections.empty()) {
        *text += "# Colors that can be changed for every placed object\n";
        for (size_t i = 0; i < grid.sections.size(); ++i) {
            const uint8_t* const color = section_colors[i];
            vox_append(*text, "section %s 0x%02X%02X%02X\n", grid.sections[i].c_str(), color[0], color[1], color[2]);
        }
        *text += "\n";
    }

    if (info->light_count) {
        *text += "# Glow (on, brightness, color = 12 bytes)\nmemory 12\n\n";
        for (size_t i = 0; i < glows.size(); ++i) {
            const VoxGlow& glow = glows[i];

            // The light moves with the part that contains most of its voxels
            double part_areas[VOX_PARTS_MAX + 1] = {};
            for (const Quad& quad : quads) {
                if (groups[quad.color] == (int32_t) i + 1) {
                    part_areas[quad.layer & VOX_LAYER_PART] += (double) (quad.u1 - quad.u0) * (double) (quad.v1 - quad.v0);
                }
            }
            const size_t part = (size_t) (std::max_element(part_areas, part_areas + VOX_PARTS_MAX + 1) - part_areas);

            // Orange lights flicker
            const bool is_flame = settings.fire || vox_hue_distance(glow.hue, 15.0) < 20.0;
            const double strength = sqrt(glow.area);
            vox_append(
                *text,
                "emitter %s light %s %.3f %.3f %.3f\n    brightness %.2f\n    range %.2f\n    color 0x%06X\n%send\n\n",
                is_flame ? "flame" : "glow", part ? parts[part - 1].name.c_str() : "-", glow.center[0], glow.center[1], glow.center[2],
                oms_min(1.0 + 4.0 * strength, 5.0), oms_min(3.5 + 8.0 * strength, 11.0),
                info->light_colors[i],
                is_flame ? "    flicker 1\n" : ""
            );
        }
    }

    for (size_t i = 0; i < flames.size(); ++i) {
        // The particles replace the voxels of the flame: they start at its bottom and rise above it
        const VoxFlame& flame = flames[i];
        const double life = oms_min(oms_max(0.35 + 0.35 * flame.height, 0.5), 0.9);
        const double size = oms_min(oms_max(0.38 * flame.width, 0.04), 0.4);
        vox_append(
            *text,
            "emitter fire%s particles %s %.3f %.3f %.3f\n    class fire\n    amount %.0f\n    spread %.3f\n    speed %.2f\n"
            "    lifetime %.2f\n    turbulence %.4f\n    size_at_start %.3f\n    size_at_end %.3f\n    illuminates 0\n",
            i ? ("_" + std::to_string(i + 1)).c_str() : "", flame.part ? parts[flame.part - 1].name.c_str() : "-",
            flame.center[0], flame.bottom + 0.15 * flame.height, flame.center[1],
            oms_min(16.0 + 100.0 * flame.width, 120.0), oms_max(0.22 * flame.width, 0.006),
            oms_min(oms_max(flame.height / life, 0.12), 2.0), life, 0.05 * flame.width, size, 0.25 * size
        );

        // Red + yellow fire has the default colors
        const uint8_t color[3] = {
            (uint8_t) vox_linear_to_srgb(flame.color[0]),
            (uint8_t) vox_linear_to_srgb(flame.color[1]),
            (uint8_t) vox_linear_to_srgb(flame.color[2])
        };
        if (vox_hue_distance(vox_hue(color), 30.0) > 35.0) {
            vox_append(
                *text, "    color_at_start 0x%02X%02X%02X\n    color_at_end 0x%02X%02X%02X\n",
                color[0], color[1], color[2], color[0] / 2, color[1] / 2, color[2] / 2
            );
        }
        *text += "end\n\n";
    }

    if (!extra.empty()) {
        *text += extra + "\n";
    }

    // Meshes: one per material, moving part + flame/liquid. The materials of flames + liquids follow the normal ones
    struct Mesh {
        int32_t group;
        uint8_t layer;
        int32_t material;
    };
    const int32_t group_count = (int32_t) (glows.size() + surfaces.size()) + 1;
    std::vector<Mesh> meshes;
    for (const Quad& quad : quads) {
        const int32_t group = groups[quad.color];
        const auto mesh = std::find_if(meshes.begin(), meshes.end(), [&](const Mesh& m) {
            return m.group == group && m.layer == quad.layer;
        });
        if (mesh == meshes.end()) {
            meshes.push_back({ group, quad.layer, group + 1 });
        }
    }
    std::sort(meshes.begin(), meshes.end(), [](const Mesh& m, const Mesh& n) {
        return m.group != n.group ? m.group < n.group : m.layer < n.layer;
    });
    if (meshes.size() > VOX_MESHES_MAX) {
        return "Too many meshes (materials x moving parts)";
    }

    std::vector<std::pair<int32_t, uint8_t>> materials;
    for (int32_t i = 0; i < group_count; ++i) {
        materials.push_back({ i, (uint8_t) 0 });
    }
    for (Mesh& mesh : meshes) {
        const std::pair<int32_t, uint8_t> key(mesh.group, (uint8_t) (mesh.layer & ~VOX_LAYER_PART));
        const auto material = std::find(materials.begin(), materials.end(), key);
        mesh.material = (int32_t) (material - materials.begin()) + 1;
        if (material == materials.end()) {
            materials.push_back(key);
        }
    }

    for (size_t i = 0; i < materials.size(); ++i) {
        const int32_t group = materials[i].first;
        const char* const suffix = (materials[i].second & VOX_LAYER_FLAME)
            ? "_flame"
            : (materials[i].second & VOX_LAYER_LIQUID) ? "_liquid" : "";
        const char* const flags = (materials[i].second & VOX_LAYER_FLAME)
            ? " flame"
            : (materials[i].second & VOX_LAYER_LIQUID) ? " liquid" : "";
        if (!group) {
            vox_append(*text, "mat %d %s_paint%s\n    rough 0.85\n    flags vcolor%s\nend\n\n", (int) i + 1, name, suffix, flags);
        } else if (group <= (int32_t) glows.size()) {
            const VoxGlow& glow = glows[(size_t) group - 1];
            vox_append(
                *text, "mat %d %s_glow_%d%s\n    emit %.3f %.3f %.3f 1.5\n    flags vcolor%s\nend\n\n",
                (int) i + 1, name, (int) group, suffix, glow.color[0], glow.color[1], glow.color[2], flags
            );
        } else {
            const int32_t index = group - (int32_t) glows.size();
            const VoxSurface& surface = surfaces[(size_t) index - 1];
            vox_append(
                *text,
                "mat %d %s_%s_%d%s\n    base 1 1 1 %.2f\n    metal %.2f\n    rough %.2f\n%s    flags vcolor%s\nend\n\n",
                (int) i + 1, name, surface.alpha < 1.0 ? "glass" : "metal", (int) index, suffix,
                surface.alpha, surface.metallic, surface.roughness, surface.alpha < 1.0 ? "    alpha blend\n" : "", flags
            );
        }
    }

    if (!has_extra_mesh) {
        *text += grid.sections.empty() ? "layout pos nrm col\n" : "layout pos nrm col sec\n";
    }
    std::string faces;
    int32_t vertex = (int32_t) (extra_positions.size() / 3);
    for (const Mesh& mesh : meshes) {
        faces.clear();
        for (const Quad& quad : quads) {
            if (groups[quad.color] != mesh.group || quad.layer != mesh.layer) {
                continue;
            }

            // u x v points into the direction of the axis except for y. The conversion of the axes is a rotation
            // -> the order is only reversed by the side, front faces are clockwise
            const bool forward = (quad.axis == 1) == quad.positive;
            const int32_t corners[4][2] = {
                { quad.u0, quad.v0 },
                { forward ? quad.u1 : quad.u0, forward ? quad.v0 : quad.v1 },
                { quad.u1, quad.v1 },
                { forward ? quad.u0 : quad.u1, forward ? quad.v1 : quad.v0 }
            };

            const int32_t sign = quad.positive ? 1 : -1;
            const int32_t normal[3] = {
                quad.axis == 0 ? sign : 0, quad.axis == 2 ? sign : 0, quad.axis == 1 ? -sign : 0
            };
            const uint8_t* const color = colors[quad.color];
            char section[32] = "";
            if (has_extra_mesh && !grid.color_sections[quad.color]) {
                snprintf(section, sizeof(section), "  0 1");
            } else if (!grid.sections.empty()) {
                snprintf(section, sizeof(section), "  %d %.4f", grid.color_sections[quad.color], shades[quad.color]);
            }
            char attributes[128];
            snprintf(
                attributes, sizeof(attributes), "  %d %d %d%s  %.3f %.3f %.3f 1%s\n",
                normal[0], normal[1], normal[2], has_extra_mesh ? "  0 0" : "", color[0] / 255.0, color[1] / 255.0, color[2] / 255.0, section
            );

            for (const int32_t* const c : corners) {
                double position[3];
                corner(quad, c[0], c[1], position);
                *text += "v ";
                vox_append_number(*text, position[0]);
                *text += ' ';
                vox_append_number(*text, position[1]);
                *text += ' ';
                vox_append_number(*text, position[2]);
                *text += attributes;
            }

            vox_append(faces, "f %d %d %d %d\n", vertex, vertex + 1, vertex + 2, vertex + 3);
            vertex += 4;
        }

        std::string suffix = (mesh.layer & VOX_LAYER_FLAME) ? "_flame" : (mesh.layer & VOX_LAYER_LIQUID) ? "_liquid" : "";
        const uint8_t part = mesh.layer & VOX_LAYER_PART;
        const std::string part_name = part ? " " + parts[(size_t) part - 1].name : "";
        suffix += part ? "_" + parts[(size_t) part - 1].name : "";
        if (mesh.group > (int32_t) glows.size()) {
            vox_append(*text, "\nmesh %s_surface_%d", name, mesh.group - (int) glows.size());
        } else if (mesh.group) {
            vox_append(*text, "\nmesh %s_glow_%d", name, mesh.group);
        } else {
            vox_append(*text, "\nmesh %s_paint", name);
        }
        vox_append(*text, "%s %d%s\n", suffix.c_str(), mesh.material, part_name.c_str());
        *text += faces;
        *text += "\n";
    }

    return NULL;
}

// Files
////////////////////////////////////////

static
bool vox_file_read(const std::filesystem::path& path, std::string* content)
{
    std::error_code error;
    const uintmax_t size = std::filesystem::file_size(path, error);
    if (error) {
        return false;
    }

    #if _WIN32
        FILE* const file = _wfopen(path.c_str(), L"rb");
    #else
        FILE* const file = fopen(path.c_str(), "rb");
    #endif
    if (!file) {
        return false;
    }

    content->resize((size_t) size);
    const size_t length = size ? fread(&(*content)[0], 1, (size_t) size, file) : 0;
    fclose(file);

    return length == (size_t) size;
}

static
bool vox_file_write(const std::filesystem::path& path, const std::string& content)
{
    // Unchanged files keep their time -> the libraries that depend on them aren't rebuilt
    std::string previous;
    if (vox_file_read(path, &previous) && previous == content) {
        return true;
    }

    #if _WIN32
        FILE* const file = _wfopen(path.c_str(), L"wb");
    #else
        FILE* const file = fopen(path.c_str(), "wb");
    #endif
    if (!file) {
        return false;
    }

    const size_t length = fwrite(content.data(), 1, content.size(), file);

    return fclose(file) == 0 && length == content.size();
}

static
std::filesystem::path vox_path(const std::string& utf8)
{
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

static
std::string vox_path_text(const std::filesystem::path& path)
{
    const std::u8string text = path.generic_u8string();

    return std::string(text.begin(), text.end());
}

/**
 * Reads the settings of a vox file (vox.cfg in its directory + the ones above it)
 *
 * @param const std::filesystem::path&  file        vox file
 * @param VoxSettings*                  settings    Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_settings_read(const std::filesystem::path& file, VoxSettings* settings)
{
    bool has_scale = false;
    bool has_light = false;
    bool has_fire = false;
    bool has_group = false;
    std::filesystem::path directory = file.parent_path();
    for (int32_t level = 0; level < 8 && !directory.empty(); ++level) {
        std::string content;
        if (vox_file_read(directory / VOX_SETTINGS_FILE, &content)) {
            size_t start = 0;
            while (start < content.size()) {
                size_t end = content.find('\n', start);
                end = end == std::string::npos ? content.size() : end;
                std::string line = content.substr(start, end - start);
                start = end + 1;
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
                    line.pop_back();
                }
                if (line.empty() || line[0] == '#') {
                    continue;
                }

                const size_t space = line.find(' ');
                const std::string key = line.substr(0, space);
                const std::string value = space == std::string::npos ? "" : line.substr(line.find_first_not_of(' ', space));
                if (key == "voxels_per_meter") {
                    const double scale = atof(value.c_str());
                    if (!(scale >= 0.1 && scale <= 10000.0)) {
                        return "Invalid voxels_per_meter in " VOX_SETTINGS_FILE;
                    }
                    settings->voxels_per_meter = has_scale ? settings->voxels_per_meter : scale;
                    has_scale = true;
                } else if (key == "light") {
                    settings->light = has_light ? settings->light : value != "0";
                    has_light = true;
                } else if (key == "fire") {
                    settings->fire = has_fire ? settings->fire : value != "0";
                    has_fire = true;
                } else if (key == "liquid") {
                    settings->liquids.push_back(value);
                } else if (key == "group") {
                    settings->group = has_group ? settings->group : value;
                    has_group = true;
                } else if (key == "name") {
                    if (!level) {
                        settings->name = value;
                    }
                } else {
                    return "Unknown setting in " VOX_SETTINGS_FILE;
                }
            }
        }

        const std::filesystem::path parent = directory.parent_path();
        if (parent == directory) {
            break;
        }
        directory = parent;
    }

    return NULL;
}

// Name of the model in its file: only a-z, 0-9 + _
static
std::string vox_model_name(const std::string& file)
{
    std::string name = file;
    for (char& c : name) {
        c = c >= 'A' && c <= 'Z' ? (char) (c + 32) : c;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            c = '_';
        }
    }

    return name;
}

/**
 * Reads the color variations of a directory
 *
 * @param const std::filesystem::path&  directory   Directory
 * @param std::vector<VoxPreset>*       presets     Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_presets_read(const std::filesystem::path& directory, std::vector<VoxPreset>* presets)
{
    presets->clear();
    std::string content;
    if (!vox_file_read(directory / VOX_COLORS_FILE, &content)) {
        return NULL;
    }

    size_t start = 0;
    while (start < content.size()) {
        size_t end = content.find('\n', start);
        end = end == std::string::npos ? content.size() : end;

        std::vector<std::string> words(1);
        for (size_t i = start; i < end; ++i) {
            const char c = content[i];
            if (c != ' ' && c != '\t' && c != '\r') {
                words.back() += c;
            } else if (!words.back().empty()) {
                words.push_back("");
            }
        }
        if (words.back().empty()) {
            words.pop_back();
        }
        start = end + 1;
        if (words.empty() || words[0][0] == '#') {
            continue;
        }

        if (words.size() < 4 || words.size() % 2) {
            return "Expected: <name> <vox file> <section> <0xRRGGBB> [...] in " VOX_COLORS_FILE;
        }

        VoxPreset preset;
        preset.name = words[0];
        preset.model = words[1];
        for (size_t i = 2; i < words.size(); i += 2) {
            std::string value = words[i + 1];
            uint32_t material = 0;
            if (value.size() > 8 && value[8] == ':') {
                material = value.compare(8, std::string::npos, ":metal") == 0 ? VOX_CATALOG_METAL
                    : value.compare(8, std::string::npos, ":matte") == 0 ? VOX_CATALOG_MATTE : 0;
                if (!material) {
                    return "Unknown material in " VOX_COLORS_FILE " (metal, matte)";
                }
                value.resize(8);
            }
            if (value.size() != 8 || value.compare(0, 2, "0x") != 0
                || value.find_first_not_of("0123456789abcdefABCDEF", 2) != std::string::npos
            ) {
                return "Invalid color in " VOX_COLORS_FILE;
            }
            preset.colors.push_back({ words[i], (uint32_t) strtoul(value.c_str(), NULL, 16) | material });
        }
        presets->push_back(preset);
    }

    return NULL;
}

/**
 * Converts a vox file
 *
 * @param const std::filesystem::path&  path    vox file
 * @param std::string*                  text    Output: modeltxt (NULL = only the info is needed)
 * @param VoxModelInfo*                 info    Output
 * @param const VoxPreset*              preset  Different section colors (NULL = none)
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_file_convert(
    const std::filesystem::path& path, std::string* text, VoxModelInfo* info, const VoxPreset* preset = NULL
)
{
    std::string content;
    if (!vox_file_read(path, &content)) {
        return "Couldn't read the file";
    }

    VoxSettings settings;
    const char* error = vox_settings_read(path, &settings);
    if (error) {
        return error;
    }

    VoxGrid grid;
    memset(grid.palette, 0, sizeof(grid.palette));
    error = vox_parse((const uint8_t *) content.data(), content.size(), &grid);
    if (error) {
        return error;
    }

    const std::string name = vox_model_name(vox_path_text(path.stem()));

    // Optional: model statements that MagicaVoxel can't store (memory, emitters)
    std::string extra;
    std::filesystem::path extra_path = path;
    extra_path.replace_extension(VOX_EXTRA_EXTENSION);
    vox_file_read(extra_path, &extra);
    extra.erase(std::remove(extra.begin(), extra.end(), '\r'), extra.end());

    return vox_model_create(grid, settings, name.c_str(), extra, preset, text, info);
}

/**
 * Command: converts one file or all files of a directory incl. its sub directories
 *
 * @param const char* input     vox file or directory
 * @param const char* output    modeltxt file or directory (same sub directories as the input)
 *
 * @return int32_t EXIT_SUCCESS or EXIT_FAILURE
 */
static
int32_t vox_command_convert(const char* input, const char* output)
{
    const std::filesystem::path source = vox_path(input);
    const std::filesystem::path target = vox_path(output);
    std::vector<std::filesystem::path> files;
    std::error_code error;
    const bool is_directory = std::filesystem::is_directory(source, error);
    if (is_directory) {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(source, error)) {
            if (entry.path().extension() == ".vox") {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
    } else {
        files.push_back(source);
    }

    int32_t failed = 0;
    for (const std::filesystem::path& file : files) {
        std::string text;
        VoxModelInfo info;
        const char* message = vox_file_convert(file, &text, &info);
        if (!message) {
            std::filesystem::path out = target;
            if (is_directory) {
                out = target / file.lexically_relative(source);
                out.replace_extension(".modeltxt");
            }
            if (out.has_parent_path()) {
                std::filesystem::create_directories(out.parent_path(), error);
            }
            message = vox_file_write(out, text) ? NULL : "Couldn't write the model";
        }

        if (message) {
            fprintf(stderr, "%s: %s\n", vox_path_text(file).c_str(), message);
            ++failed;
        }
    }

    printf("%d of %d files converted\n", (int) files.size() - failed, (int) files.size());

    return failed || files.empty() ? EXIT_FAILURE : EXIT_SUCCESS;
}

// Catalog
////////////////////////////////////////

// "pine_snowy" -> "Pine Snowy"
static
std::string vox_title(const std::string& name)
{
    std::string title;
    bool is_start = true;
    for (const char c : name) {
        const char out = c == '_' ? ' ' : c;
        title += is_start && out >= 'a' && out <= 'z' ? (char) (out - 32) : out;
        is_start = out == ' ';
    }

    return title;
}

// "GameAssets/oak-01.vox" -> "OAK_01_VOX", same rules as enum_name_from_path()
static
std::string vox_enum_name(const std::filesystem::path& path)
{
    std::string name = vox_path_text(path.filename());
    for (char& c : name) {
        c = c >= 'a' && c <= 'z' ? (char) (c - 32) : c;
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
            c = '_';
        }
    }

    return name;
}

// First object id of the vox files, the smaller ones belong to the objects that are defined in the code of the editor
#define VOX_CATALOG_ID_FIRST 256

// The object ids are stored as uint16
#define VOX_CATALOG_ID_MAX 65534

struct VoxCatalogObject {
    // Relative to the vox directory, a variation of colors.cfg: file with the same directory + the name of the variation
    std::string file;
    std::string enum_name;

    // Variation of colors.cfg: index of the object with the vox file, otherwise -1
    int32_t base;
    VoxPreset preset;

    // Index in the types
    int32_t type;

    bool exists;
    const char* message;
    VoxModelInfo info;
};

struct VoxCatalogType {
    std::string directory;
    std::string name;
    std::string category;

    // Id of the first variation with a model, 0 = none
    int32_t first;
};

/**
 * Reads the objects of an existing catalog, the ids are hard coded in it
 *
 * @param const std::string&                content Header of the catalog
 * @param std::vector<VoxCatalogObject>*    objects Output: index = id - VOX_CATALOG_ID_FIRST
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_catalog_read(const std::string& content, std::vector<VoxCatalogObject>* objects)
{
    size_t start = 0;
    while (start < content.size()) {
        size_t end = content.find('\n', start);
        end = end == std::string::npos ? content.size() : end;
        std::string line = content.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }

        // End of the id table, the lines of the other tables (EDITOR_OBJECT_PRESETS) also start with an id
        if (!objects->empty() && line == "};") {
            break;
        }

        // "    { 256, AA_ID_..., ... }, // camp/tent/camp_tent_01.vox"
        int id = 0;
        const size_t comment = line.rfind(" // ");
        if (sscanf(line.c_str(), "    { %d,", &id) != 1 || comment == std::string::npos) {
            continue;
        }

        if (id != VOX_CATALOG_ID_FIRST + (int) objects->size()) {
            return "The ids of the catalog have to be consecutive, removed objects must keep their line";
        }

        // Variation: "camp/tent/camp_tent_02 = camp_tent_01"
        VoxCatalogObject object = {};
        object.base = -1;
        object.file = line.substr(comment + 4);
        const size_t equal = object.file.find(" = ");
        if (equal != std::string::npos) {
            object.file = object.file.substr(0, equal) + ".vox";
        }
        object.enum_name = vox_enum_name(vox_path(object.file));
        objects->push_back(object);
    }

    return NULL;
}

/**
 * Command: updates the object catalog (C header) of a directory with vox files + their lines in the table of contents
 *
 * The catalog is the only place that defines the object ids (saved maps contain them): every line contains the hard coded
 * id + the asset of an object. The existing lines are read from the header, an object is identified by its file name:
 *      * new files get the next free id
 *      * files can be moved to a different directory, they keep their id
 *      * the line of a deleted file stays without an asset, it gets the asset + id back if the file is added again
 *      * a variation in colors.cfg is handled like a file with its name -> a file can be replaced by a variation
 * The order of the table of contents (= asset ids) doesn't matter, it may change at any time.
 *
 * Directory layout: <category>/[<group>/]<type>/<name>_<number>.vox, the files of a directory are variations of a type.
 *
 * @param const char* toc       Table of contents (.cfg) of the archive
 * @param const char* directory Directory with the vox files as it is written in the table of contents (./ = relative to it)
 * @param const char* header    Catalog: C header, a second one with the ending "Entries.h" contains one entry per type
 *
 * @return int32_t EXIT_SUCCESS or EXIT_FAILURE
 */
static
int32_t vox_command_catalog(const char* toc, const char* directory, const char* header)
{
    const std::filesystem::path toc_path = vox_path(toc);
    std::string content;
    if (!vox_file_read(toc_path, &content)) {
        fprintf(stderr, "Couldn't read %s\n", toc);

        return EXIT_FAILURE;
    }

    const std::filesystem::path root = toc_path.parent_path() / vox_path(directory);
    std::vector<std::string> files;
    std::error_code error;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root, error)) {
        if (entry.path().extension() == ".vox") {
            files.push_back(vox_path_text(entry.path().lexically_relative(root)));
        }
    }
    if (error) {
        fprintf(stderr, "Couldn't read the directory %s\n", directory);

        return EXIT_FAILURE;
    }
    std::sort(files.begin(), files.end());

    // Table of contents: only the lines of the directory are changed, other vox files are normal assets of the archive
    const std::string prefix = std::string(directory) + "/";
    std::string toc_content;
    std::vector<std::string> names;
    std::vector<std::string> listed;
    size_t start = 0;
    while (start < content.size()) {
        size_t end = content.find('\n', start);
        end = end == std::string::npos ? content.size() : end;
        std::string line = content.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }

        if (line.size() > 4 && line.compare(line.size() - 4, 4, ".vox") == 0) {
            if (line.compare(0, prefix.size(), prefix) == 0) {
                const std::string file = line.substr(prefix.size());
                if (!std::binary_search(files.begin(), files.end(), file)) {
                    continue;
                }
                listed.push_back(file);
            } else {
                names.push_back(vox_enum_name(vox_path(line)));
            }
        }
        toc_content += line + "\n";
    }
    std::sort(listed.begin(), listed.end());
    for (const std::string& file : files) {
        if (!std::binary_search(listed.begin(), listed.end(), file)) {
            toc_content += prefix + file + "\n";
        }
    }

    // Variations with other colors
    std::vector<VoxCatalogObject> variations;
    for (size_t i = 0; i < files.size(); ++i) {
        const std::filesystem::path parent = vox_path(files[i]).parent_path();
        if (i && vox_path(files[i - 1]).parent_path() == parent) {
            continue;
        }

        std::vector<VoxPreset> presets;
        const char* const message = vox_presets_read(root / parent, &presets);
        if (message) {
            fprintf(stderr, "%s: %s\n", vox_path_text(parent).c_str(), message);

            return EXIT_FAILURE;
        }
        for (const VoxPreset& preset : presets) {
            const std::string model = vox_path_text(parent / vox_path(preset.model + ".vox"));
            if (!std::binary_search(files.begin(), files.end(), model)) {
                fprintf(stderr, "%s: %s doesn't exist (" VOX_COLORS_FILE ")\n", preset.name.c_str(), model.c_str());

                return EXIT_FAILURE;
            }

            VoxCatalogObject variation = {};
            variation.file = vox_path_text(parent / vox_path(preset.name + ".vox"));
            variation.preset = preset;
            variations.push_back(variation);
        }
    }

    // Two files with the same name would have the same asset id name + the same object id
    for (const std::string& file : files) {
        names.push_back(vox_enum_name(vox_path(file)));
    }
    for (const VoxCatalogObject& variation : variations) {
        names.push_back(vox_enum_name(vox_path(variation.file)));
    }
    std::sort(names.begin(), names.end());
    const auto duplicate = std::adjacent_find(names.begin(), names.end());
    if (duplicate != names.end()) {
        fprintf(stderr, "Several vox files or color variations have the name %s\n", duplicate->c_str());

        return EXIT_FAILURE;
    }

    std::string previous;
    std::vector<VoxCatalogObject> objects;
    if (vox_file_read(vox_path(header), &previous)) {
        const char* const message = vox_catalog_read(previous, &objects);
        if (message) {
            fprintf(stderr, "%s: %s\n", header, message);

            return EXIT_FAILURE;
        }
    }

    std::unordered_map<std::string, size_t> known;
    for (size_t i = 0; i < objects.size(); ++i) {
        known.emplace(objects[i].enum_name, i);
    }
    int32_t added = 0;
    const auto object_get = [&](const std::string& file) -> VoxCatalogObject& {
        const std::string name = vox_enum_name(vox_path(file));
        const auto inserted = known.emplace(name, objects.size());
        if (inserted.second) {
            objects.push_back({});
            objects.back().enum_name = name;
            objects.back().base = -1;
            ++added;
        }
        VoxCatalogObject& object = objects[inserted.first->second];
        object.file = file;
        object.exists = true;

        return object;
    };
    for (const std::string& file : files) {
        object_get(file);
    }
    for (const VoxCatalogObject& variation : variations) {
        VoxCatalogObject& object = object_get(variation.file);
        object.preset = variation.preset;
        object.base = (int32_t) known.at(vox_enum_name(vox_path(variation.preset.model + ".vox")));
    }
    if (VOX_CATALOG_ID_FIRST + (int64_t) objects.size() > VOX_CATALOG_ID_MAX) {
        fprintf(stderr, "Too many vox files, the last object id is %d\n", VOX_CATALOG_ID_MAX);

        return EXIT_FAILURE;
    }

    // The conversion is by far the slowest part
    vox_parallel((int32_t) objects.size(), [&](int32_t i) {
        VoxCatalogObject& object = objects[(size_t) i];
        if (object.exists) {
            const std::string& file = object.base < 0 ? object.file : objects[(size_t) object.base].file;
            object.message = vox_file_convert(
                root / vox_path(file), NULL, &object.info, object.base < 0 ? NULL : &object.preset
            );
        }
    });

    std::vector<VoxCatalogType> types;
    std::string table;
    std::string presets;
    int32_t preset_count = 0;
    int32_t missing = 0;
    int64_t vertices = 0;
    for (size_t i = 0; i < objects.size(); ++i) {
        VoxCatalogObject& object = objects[i];
        const int32_t id = VOX_CATALOG_ID_FIRST + (int32_t) i;
        if (object.message) {
            fprintf(stderr, "%s: %s\n", object.file.c_str(), object.message);

            return EXIT_FAILURE;
        }
        if (!object.exists) {
            fprintf(stderr, "WARNING: %s doesn't exist anymore, objects with the id %d are invisible\n", object.file.c_str(), id);
            ++missing;
        }
        vertices += object.base < 0 ? object.info.vertex_count : 0;

        const std::filesystem::path relative = vox_path(object.file).parent_path();
        const std::string key = vox_path_text(relative);
        size_t type = 0;
        while (type < types.size() && types[type].directory != key) {
            ++type;
        }
        if (type == types.size()) {
            VoxSettings settings;
            const char* const message = vox_settings_read(root / vox_path(object.file), &settings);
            if (message) {
                fprintf(stderr, "%s: %s\n", object.file.c_str(), message);

                return EXIT_FAILURE;
            }

            std::vector<std::string> parts;
            for (const auto& part : relative) {
                parts.push_back(vox_path_text(part));
            }
            std::string name = settings.name;
            if (name.empty()) {
                name = vox_title(parts.empty() ? "object" : parts.back());
                if (settings.group != "-" && (!settings.group.empty() || parts.size() > 2)) {
                    name += " " + (settings.group.empty() ? vox_title(parts[parts.size() - 2]) : settings.group);
                }
            }

            std::string category = parts.empty() ? "OBJECT" : parts[0];
            for (char& c : category) {
                c = c >= 'a' && c <= 'z' ? (char) (c - 32) : c;
            }
            types.push_back({ key, name, category, 0 });
        }
        object.type = (int32_t) type;

        // The entry of a type needs a model
        if (object.exists && object.base < 0 && !types[type].first) {
            types[type].first = id;
        }

        const VoxModelInfo& info = object.info;
        char line[512];
        snprintf(
            line, sizeof(line),
            "    { %d, %s%s, %d, %d, 0x%06X, 0x%06X, { { %.6ff, %.6ff, %.6ff }, { %.6ff, %.6ff, %.6ff } }%s }, // ",
            id, object.exists ? "AA_ID_" : "",
            !object.exists ? "0" : object.base < 0 ? object.enum_name.c_str() : objects[(size_t) object.base].enum_name.c_str(),
            object.type, info.has_emitter ? 1 : 0, info.color, info.color2,
            info.bounds_min[0], info.bounds_min[1], info.bounds_min[2],
            info.bounds_max[0], info.bounds_max[1], info.bounds_max[2],
            object.base < 0 ? "" : (", " + std::to_string(++preset_count)).c_str()
        );
        table += line;
        if (object.base < 0) {
            table += object.file + "\n";
            continue;
        }

        table += object.file.substr(0, object.file.size() - 4) + " = " + object.preset.model + "\n";
        snprintf(line, sizeof(line), "    { %d, { ", VOX_CATALOG_ID_FIRST + object.base);
        presets += line;
        for (int32_t k = 0; k < info.light_count; ++k) {
            snprintf(line, sizeof(line), "%s0x%06X", k ? ", " : "", info.light_colors[k]);
            presets += line;
        }
        presets += info.light_count ? " }, { " : "}, { ";
        int32_t last = VOX_SECTIONS_MAX - 1;
        while (last > 0 && info.section_colors[last] == 0xFFFFFFFF) {
            --last;
        }
        for (int32_t k = 0; k <= last; ++k) {
            const uint32_t color = info.section_colors[k];
            snprintf(line, sizeof(line), "%s0x%X", k ? ", " : "", color == 0xFFFFFFFF ? 0 : color | VOX_CATALOG_COLOR_SET);
            presets += line;
        }
        presets += " } }, // " + object.file.substr(0, object.file.size() - 4) + "\n";
    }

    const std::string license =
        " *\n"
        " * @copyright Jingga\n"
        " * @license   OMS License 2.0\n"
        " * @link      https://jingga.app\n"
        " */\n";
    const std::string file_name = vox_path_text(vox_path(header).stem());
    std::string guard = "TOS_";
    for (const char c : file_name) {
        guard += c >= 'a' && c <= 'z' ? (char) (c - 32) : c;
    }
    guard += "_H";

    std::string out =
        "/**\n"
        " * Object ids of the vox files, updated by archive_builder -catalog\n"
        " *\n"
        " * The hard coded ids are stored in the maps: never change, sort or remove a line. New files are added at the end,\n"
        " * a file is identified by its name (the directory may change), a removed file keeps its line without an asset.\n"
        " * The variations of colors.cfg have the asset of their vox file + an entry in EDITOR_OBJECT_PRESETS.\n"
        + license + "#pragma once\n#ifndef " + guard + "\n#define " + guard + "\n\n";
    out += "#define EDITOR_OBJECT_ASSET_ID_FIRST " + std::to_string(VOX_CATALOG_ID_FIRST) + "\n";
    out += "#define EDITOR_OBJECT_ASSET_COUNT " + std::to_string(objects.size()) + "\n";
    out += "#define EDITOR_OBJECT_ASSET_TYPE_COUNT " + std::to_string(types.size()) + "\n";
    out += "#define EDITOR_OBJECT_PRESET_COUNT " + std::to_string(preset_count) + "\n\n";
    out += "// id, asset, type, has emitters, colors, bounds [m], index in the presets + 1\n";
    out += "static const EditorObjectAsset EDITOR_OBJECT_ASSETS[EDITOR_OBJECT_ASSET_COUNT] = {\n" + table + "};\n\n";
    out += "// id of the vox file, colors of its lights, colors of its sections (not persistent)\n";
    out += "static const EditorObjectPreset EDITOR_OBJECT_PRESETS[EDITOR_OBJECT_PRESET_COUNT + 1] = {\n" + presets + "};\n\n";
    out += "// name, category (not persistent)\n";
    out += "static const EditorObjectAssetType EDITOR_OBJECT_ASSET_TYPES[EDITOR_OBJECT_ASSET_TYPE_COUNT] = {\n";
    std::string entries = "/**\n * Created by archive_builder -catalog, don't edit it\n" + license
        + "// One inventory entry per type: object id of its first variation, category\n\n";
    for (const VoxCatalogType& type : types) {
        out += "    { \"" + type.name + "\", EDITOR_OBJECT_ASSET_CATEGORY_" + type.category + " },\n";
        if (type.first) {
            entries += "EDITOR_OBJECT_ASSET_ENTRY(" + std::to_string(type.first)
                + ", EDITOR_OBJECT_ASSET_CATEGORY_" + type.category + ")\n";
        }
    }
    out += "};\n\n#endif\n";

    std::filesystem::path entries_path = vox_path(header);
    entries_path.replace_filename(vox_path(file_name + "Entries.h"));
    if (!vox_file_write(vox_path(header), out)
        || !vox_file_write(entries_path, entries)
        || !vox_file_write(toc_path, toc_content)
    ) {
        fprintf(stderr, "Couldn't write %s\n", header);

        return EXIT_FAILURE;
    }

    printf(
        "%d objects of %d types (%d color variations), %d new, %d missing, %.1f vertices per model\n",
        (int) objects.size(), (int) types.size(), preset_count, added, missing,
        files.empty() ? 0.0 : (double) vertices / (double) files.size()
    );

    return EXIT_SUCCESS;
}

#endif
