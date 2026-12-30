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
#if !_WIN32
    #include <unistd.h>
#endif

#include "../cOMS/stdlib/Stdlib.h"
#include "../cOMS/stdlib/ArrayVector.h"
#include "../cOMS/hash/GeneralHash.h"
#include "../cOMS/memory/BufferMemory.cpp"
#include "../cOMS/sort/Sort.h"
#include "../cOMS/system/FileUtils.cpp"
#include "../cOMS/thread/Atomic.h"
#include "../cOMS/thread/Thread.h"
#include "../cOMS/utils/StringUtils.h"
#include "VoxLowPoly.h"

// Memory of a thread: size at the start + address space for large models
#define VOX_MEMORY_SIZE (16ULL * MEGABYTE)
#define VOX_MEMORY_SIZE_MAX (64ULL * GIGABYTE)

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

// Max. liquids of the settings
#define VOX_LIQUIDS_MAX 64

// Max. ids of the scene graph + max. placed objects of a file
#define VOX_NODES_MAX (1024 * 1024 + 1)
#define VOX_INSTANCES_MAX (1024 * 1024)

// Materials: paint + glow colors + metal/glass, the ones of flames + liquids are added by the meshes
#define VOX_GROUPS_MAX (1 + VOX_GLOW_GROUPS_MAX + VOX_SURFACES_MAX)
#define VOX_MATERIALS_MAX (VOX_GROUPS_MAX + VOX_MESHES_MAX)

// Max. text of a quad/triangle: its vertices, its face [bytes]
#define VOX_TEXT_VERTEX 224
#define VOX_TEXT_FACE 48

// Max. text of everything else (sections, emitters, materials, meshes): max. number of blocks * max. length of a block
#define VOX_TEXT_BLOCKS (128 * 1024)

/**
 * Makes sure that additional memory can be requested, the existing memory stays where it is
 *
 * @param BufferMemory* memory  Memory
 * @param size_t        size    Size of all following requests [bytes]
 *
 * @return void
 */
static
void vox_memory_commit(BufferMemory* memory, size_t size)
{
    // Alignment of the requests
    const size_t required = (size_t) (memory->head - memory->memory) + size + 4096;
    if (required <= memory->size) {
        return;
    }

    // buffer_resize() resets the head
    byte* const head = memory->head;
    if (required > VOX_MEMORY_SIZE_MAX
        || !buffer_resize(memory, oms_min(oms_max(required, memory->size * 2), (size_t) VOX_MEMORY_SIZE_MAX))
    ) {
        fprintf(stderr, "Not enough memory\n");
        exit(EXIT_FAILURE);
    }
    memory->head = head;
}

static
char* vox_text_copy(BufferMemory* memory, const char* text, size_t length)
{
    vox_memory_commit(memory, length + 1);
    char* const copy = (char *) memory_get(memory, length + 1);
    memcpy(copy, text, length);
    copy[length] = '\0';

    return copy;
}

// Text that is known by its name, sorted by the name to find it
struct VoxName {
    const char* text;
    int32_t index;
};

static
int32 vox_name_compare(const void* __restrict a, const void* __restrict b) NO_EXCEPT
{
    const VoxName* const first = (const VoxName *) a;
    const VoxName* const second = (const VoxName *) b;
    const int32 order = str_compare(first->text, second->text);

    return order ? order : first->index - second->index;
}

static
void vox_names_sort(ArrayVector<VoxName>* names)
{
    if (names->count > 1) {
        sort_introsort_small(names->elements, (size_t) names->count, sizeof(VoxName), vox_name_compare);
    }
}

/**
 * Binary search in sorted names
 *
 * @param const ArrayVector<VoxName>*   names   Sorted names
 * @param const char*                   text    Name
 *
 * @return const VoxName* First one with this name, NULL = not found
 */
static
const VoxName* vox_names_find(const ArrayVector<VoxName>* names, const char* text)
{
    int32_t start = 0;
    int32_t end = names->count;
    while (start < end) {
        const int32_t middle = start + (end - start) / 2;
        if (str_compare(names->elements[middle].text, text) < 0) {
            start = middle + 1;
        } else {
            end = middle;
        }
    }

    return start < names->count && str_compare(names->elements[start].text, text) == 0 ? &names->elements[start] : NULL;
}

// Handles one of several files, the memory is reset before every call
typedef void (*VoxWorkFunc)(void* arg, int32_t index, BufferMemory* memory);

struct VoxParallel {
    VoxWorkFunc work;
    void* arg;
    int32_t count;
    atomic<int32> next;
};

static
THREAD_RETURN vox_parallel_thread(void* arg)
{
    VoxParallel* const parallel = (VoxParallel *) arg;
    BufferMemory memory = {};
    buffer_alloc(&memory, VOX_MEMORY_SIZE, VOX_MEMORY_SIZE_MAX);
    for (int32_t i = parallel->next.fetch_add(1); i < parallel->count; i = parallel->next.fetch_add(1)) {
        buffer_reset(&memory);
        parallel->work(parallel->arg, i, &memory);
    }
    buffer_free(&memory);

    return 0;
}

/**
 * Calls work(arg, index, memory) for every index in [0, count), several indices are handled at the same time
 */
static
void vox_parallel(int32_t count, VoxWorkFunc work, void* arg)
{
    VoxParallel parallel = {};
    parallel.work = work;
    parallel.arg = arg;
    parallel.count = count;

    // The calling thread is one of them
    coms_pthread_t threads[VOX_THREADS_MAX] = {};
    const int32_t thread_max = oms_min(oms_min((int32_t) pcthread_get_num_procs(), VOX_THREADS_MAX), count) - 1;
    int32_t thread_count = 0;
    while (thread_count < thread_max
        && coms_pthread_create(&threads[thread_count], NULL, vox_parallel_thread, &parallel) != -1
    ) {
        ++thread_count;
    }
    vox_parallel_thread(&parallel);
    for (int32_t i = 0; i < thread_count; ++i) {
        coms_pthread_join(threads[i], NULL);
    }
}

struct VoxSettings {
    double voxels_per_meter = VOX_DEFAULT_VOXELS_PER_METER;
    bool light = true;
    bool fire = false;

    const char* liquids[VOX_LIQUIDS_MAX];
    int32_t liquid_count = 0;
    const char* name = "";
    const char* group = "";
};

struct VoxVoxel {
    uint8_t x, y, z, color;
};

struct VoxShape {
    int32_t size[3];

    // Part of the file
    const VoxVoxel* voxels;
    int32_t voxel_count;
};

// Position + rotation of an object: rotation[row][column]
struct VoxTransform {
    int32_t rotation[3][3];
    int32_t translation[3];
};

struct VoxNode {
    enum Type { NONE, TRANSFORM, GROUP, SHAPE } type;
    VoxTransform transform;
    bool hidden;
    int32_t layer;

    // Ids (group), id (transform) or index of the object (shape). Part of the file, little endian
    const uint8_t* children;
    int32_t child_count;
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

    // size[0] * size[1] * size[2]
    uint8_t* colors;
    size_t volume;

    // sRGB per color index + is it emissive?
    uint8_t palette[256][3];
    bool emissive[256];
    VoxSurface surfaces[256];

    // Sections in the order of their names
    const char* sections[VOX_SECTIONS_MAX];
    int32_t section_count;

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
    char name[64];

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
struct VoxPresetColor {
    const char* section;
    uint32_t color;
};

struct VoxPreset {
    const char* name;
    const char* model;
    const VoxPresetColor* colors;
    int32_t color_count;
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

// Merged faces of voxels
struct VoxQuad {
    uint8_t color;

    // VOX_LAYER_*
    uint8_t layer;
    uint8_t axis;
    bool positive;

    // Position along the axis + rectangle [voxels]
    int32_t slice, u0, v0, u1, v1;
};

// One mesh per material, moving part + flame/liquid
struct VoxMesh {
    int32_t group;
    uint8_t layer;
    int32_t material;
};

// Entries of a file: count * (key + value), part of the file
struct VoxDict {
    const uint8_t* pos;
    const uint8_t* end;
    int32_t count;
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

    // Not \0 terminated
    const char* text(int32_t* length)
    {
        *length = i32();
        if (*length < 0 || end - pos < *length) {
            failed = true;
            pos = end;
            *length = 0;

            return "";
        }

        const char* const value = (const char *) pos;
        pos += *length;

        return value;
    }

    VoxDict dict()
    {
        const int32_t count = i32();
        VoxDict values = { pos, end, 0 };
        for (int32_t i = 0; i < count && !failed; ++i) {
            int32_t length;
            text(&length);
            text(&length);
            values.count += failed ? 0 : 1;
        }

        return values;
    }
};

/**
 * Value of a key in a dictionary
 *
 * @param const VoxDict&    dict    Dictionary
 * @param const char*       key     Key
 * @param char*             out     Output, "" = the key doesn't exist
 *
 * @return const char* out
 */
static
const char* vox_dict_get(const VoxDict& dict, const char* key, char out[64])
{
    out[0] = '\0';
    const size_t key_length = str_length(key);
    VoxReader reader = { dict.pos, dict.end };
    for (int32_t i = 0; i < dict.count; ++i) {
        int32_t name_length;
        int32_t length;
        const char* const name = reader.text(&name_length);
        const char* const value = reader.text(&length);
        if ((size_t) name_length == key_length && memcmp(name, key, key_length) == 0) {
            length = oms_min(length, 63);
            memcpy(out, value, (size_t) length);
            out[length] = '\0';
            break;
        }
    }

    return out;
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

/**
 * Finds the visible objects of the scene
 *
 * @param const VoxNode*        nodes       Nodes, index = id
 * @param int32_t               node_count  Number of nodes
 * @param int32_t               id          Node
 * @param const VoxTransform&   parent      Transformation of the node
 * @param int32_t               depth       Depth of the node
 * @param VoxInstance*          instances   Output (NULL = only count them)
 * @param int32_t*              count       Number of instances (updated)
 *
 * @return bool false = the scene is damaged
 */
static
bool vox_scene_collect(
    const VoxNode* nodes, int32_t node_count, int32_t id, const VoxTransform& parent, int32_t depth,
    VoxInstance* instances, int32_t* count
)
{
    if (id < 0 || id >= node_count || depth > 64) {
        return false;
    }

    const VoxNode& node = nodes[id];
    if (node.hidden) {
        return true;
    }

    VoxReader children = { node.children, node.children + (size_t) node.child_count * 4 };
    if (node.type == VoxNode::SHAPE) {
        // The other models are the next frames of an animation
        if (node.child_count) {
            if (*count >= VOX_INSTANCES_MAX) {
                return false;
            }
            if (instances) {
                instances[*count] = { children.i32(), parent };
            }
            ++*count;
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

    for (int32_t i = 0; i < node.child_count; ++i) {
        if (!vox_scene_collect(nodes, node_count, children.i32(), transform, depth + 1, instances, count)) {
            return false;
        }
    }

    return true;
}

/**
 * Creates a name that only consists of letters, digits + _
 *
 * @param char*         name        Output (length + 1)
 * @param const char*   text        Text
 * @param size_t        length      Length of the text
 * @param bool          is_upper    A-Z instead of a-z
 *
 * @return char* name
 */
static
char* vox_identifier(char* name, const char* text, size_t length, bool is_upper)
{
    for (size_t i = 0; i < length; ++i) {
        char c = text[i];
        if (is_upper) {
            c = c >= 'a' && c <= 'z' ? (char) (c - 32) : c;
        } else {
            c = c >= 'A' && c <= 'Z' ? (char) (c + 32) : c;
        }

        const bool is_letter = is_upper ? c >= 'A' && c <= 'Z' : c >= 'a' && c <= 'z';
        name[i] = is_letter || (c >= '0' && c <= '9') ? c : '_';
    }
    name[length] = '\0';

    return name;
}

/**
 * Sets the sections of the grid
 *
 * @param const char* const*    names   Names of the palette rows (NOTE chunk, a-z, 0-9, _)
 * @param int32_t               count   Number of names
 * @param VoxGrid*              grid    Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_sections(const char* const* names, int32_t count, VoxGrid* grid)
{
    grid->section_count = 0;
    memset(grid->color_sections, 0, sizeof(grid->color_sections));

    for (int32_t i = 0; i < count; ++i) {
        // MagicaVoxel stores "NOTE" as the first name of a palette without names
        if (!names[i][0] || str_compare(names[i], "note") == 0) {
            continue;
        }

        int32_t section = 0;
        while (section < grid->section_count && str_compare(grid->sections[section], names[i]) != 0) {
            ++section;
        }
        if (section == grid->section_count) {
            if (section >= VOX_SECTIONS_MAX) {
                return "Too many color sections (named rows of the palette)";
            }
            grid->sections[grid->section_count++] = names[i];
        }

        // The first name is the one at the top of the palette, the first color is at its bottom
        const int32_t row = VOX_PALETTE_ROWS - 1 - i;
        for (int32_t color = row * 8 + 1; color <= row * 8 + 8 && color < 256; ++color) {
            grid->color_sections[color] = (uint8_t) (section + 1);
        }
    }

    return NULL;
}

// Position in the scene = rotation * (voxel - size / 2) + translation, calculated for the center of the voxel * 2
static
void vox_scene_position(const VoxTransform& t, const int32_t size[3], const int32_t voxel[3], int32_t out[3])
{
    for (int32_t r = 0; r < 3; ++r) {
        int32_t value = 2 * t.translation[r];
        for (int32_t c = 0; c < 3; ++c) {
            value += t.rotation[r][c] * (2 * voxel[c] + 1 - 2 * (size[c] / 2));
        }
        out[r] = (value - 1) >> 1;
    }
}

// Is it a chunk of the scene graph
static
bool vox_is_node(const char id[4])
{
    return memcmp(id, "nTRN", 4) == 0 || memcmp(id, "nGRP", 4) == 0 || memcmp(id, "nSHP", 4) == 0;
}

/**
 * Parses a vox file + merges all of its objects
 *
 * @param BufferMemory*     memory  Memory
 * @param const uint8_t*    data    File
 * @param size_t            size    [bytes]
 * @param VoxGrid*          grid    Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_parse(BufferMemory* memory, const uint8_t* data, size_t size, VoxGrid* grid)
{
    if (size < 20 || memcmp(data, "VOX ", 4) != 0) {
        return "Not a MagicaVoxel file";
    }

    // Number of objects + nodes
    int32_t shape_max = 0;
    int32_t node_count = 0;
    VoxReader file = { data + 8, data + size };
    while (file.end - file.pos >= 12) {
        const char* const id = (const char *) file.pos;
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
            ++shape_max;
        } else if (vox_is_node(id)) {
            const int32_t node_id = chunk.i32();
            if (chunk.failed || node_id < 0 || node_id >= VOX_NODES_MAX) {
                return "Damaged file (scene)";
            }
            node_count = oms_max(node_count, node_id + 1);
        }
    }

    // The names of the rows can't be longer than the file
    vox_memory_commit(memory, (size_t) shape_max * sizeof(VoxShape) + (size_t) node_count * sizeof(VoxNode) + size * 2);
    VoxShape* const shapes = (VoxShape *) memory_get(memory, (size_t) shape_max * sizeof(VoxShape));
    VoxNode* const nodes = (VoxNode *) memory_get(memory, (size_t) node_count * sizeof(VoxNode));
    memset((void *) nodes, 0, (size_t) node_count * sizeof(VoxNode));
    for (int32_t i = 0; i < node_count; ++i) {
        nodes[i].layer = -1;
    }

    bool layers_hidden[1024] = {};
    const char* row_names[VOX_PALETTE_ROWS];
    int32_t row_name_count = 0;
    int32_t shape_count = 0;
    bool has_palette = false;
    memset(grid->emissive, 0, sizeof(grid->emissive));

    file = { data + 8, data + size };
    while (file.end - file.pos >= 12) {
        const char* const id = (const char *) file.pos;
        file.pos += 4;
        const int32_t content = file.i32();
        file.i32();
        VoxReader chunk = { file.pos, file.pos + content };
        file.pos += content;

        char text[64];
        if (memcmp(id, "SIZE", 4) == 0) {
            VoxShape* const shape = &shapes[shape_count++];
            memset(shape, 0, sizeof(*shape));
            for (int32_t i = 0; i < 3; ++i) {
                shape->size[i] = chunk.i32();
                if (shape->size[i] < 1 || shape->size[i] > 256) {
                    return "Invalid object size";
                }
            }
        } else if (memcmp(id, "XYZI", 4) == 0) {
            const int32_t count = chunk.i32();
            if (!shape_count || count < 0 || (chunk.end - chunk.pos) / 4 < count) {
                return "Damaged file (voxels)";
            }

            VoxShape* const shape = &shapes[shape_count - 1];
            shape->voxels = (const VoxVoxel *) chunk.pos;
            shape->voxel_count = count;
            for (int32_t i = 0; i < count; ++i) {
                const VoxVoxel voxel = shape->voxels[i];
                if (voxel.x >= shape->size[0] || voxel.y >= shape->size[1] || voxel.z >= shape->size[2]) {
                    return "Voxel outside of the object";
                }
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
            row_name_count = 0;
            for (int32_t i = 0; i < count && !chunk.failed; ++i) {
                int32_t length;
                const char* const name = chunk.text(&length);
                if (i < VOX_PALETTE_ROWS) {
                    char* const row_name = (char *) memory_get(memory, (size_t) length + 1, 4);
                    row_names[row_name_count++] = vox_identifier(row_name, name, (size_t) length, false);
                }
            }
            if (chunk.failed) {
                return "Damaged file (names of the palette)";
            }
        } else if (memcmp(id, "MATL", 4) == 0) {
            const int32_t color = chunk.i32();
            const VoxDict dict = chunk.dict();
            char type[64];
            vox_dict_get(dict, "_type", type);
            const bool is_valid = !chunk.failed && color >= 0 && color < 256;
            const bool is_metal = str_compare(type, "_metal") == 0;
            const bool is_glass = str_compare(type, "_glass") == 0;
            if (is_valid && (is_metal || is_glass || str_compare(type, "_blend") == 0)) {
                const auto number = [&](const char* key, double fallback) {
                    vox_dict_get(dict, key, text);

                    return text[0] ? oms_min(oms_max(atof(text), 0.0), 1.0) : fallback;
                };

                // Glass is never completely invisible
                VoxSurface* const surface = &grid->surfaces[color];
                surface->metallic = is_glass ? 0.0 : number("_metal", is_metal ? 1.0 : 0.0);
                const double roughness = number("_rough", 0.1);
                surface->roughness = oms_max(roughness, 0.05);
                const double transparency = number("_trans", is_glass ? 0.5 : 0.0);
                surface->alpha = is_metal ? 1.0 : 1.0 - oms_min(transparency, 0.9);
            }
            if (is_valid && str_compare(type, "_emit") == 0) {
                vox_dict_get(dict, "_emit", text);
                grid->emissive[color] = !text[0] || atof(text) > 0.0;
            }
        } else if (memcmp(id, "LAYR", 4) == 0) {
            const int32_t layer = chunk.i32();
            const VoxDict dict = chunk.dict();
            if (!chunk.failed && layer >= 0 && layer < (int32_t) ARRAY_COUNT(layers_hidden)) {
                layers_hidden[layer] = str_compare(vox_dict_get(dict, "_hidden", text), "1") == 0;
            }
        } else if (vox_is_node(id)) {
            VoxNode node = {};
            const int32_t node_id = chunk.i32();
            const VoxDict attributes = chunk.dict();
            node.hidden = str_compare(vox_dict_get(attributes, "_hidden", text), "1") == 0;
            node.layer = -1;
            if (id[1] == 'T') {
                node.type = VoxNode::TRANSFORM;
                node.children = chunk.pos;
                node.child_count = 1;
                chunk.i32();
                chunk.i32();
                node.layer = chunk.i32();
                const int32_t frames = chunk.i32();
                const VoxDict frame = frames > 0 ? chunk.dict() : VoxDict {};

                vox_dict_get(frame, "_r", text);
                if (!vox_rotation(text[0] ? atoi(text) : 4, node.transform.rotation)) {
                    return "Invalid rotation in the scene";
                }

                vox_dict_get(frame, "_t", text);
                int32_t* const t = node.transform.translation;
                if (text[0] && sscanf(text, "%d %d %d", &t[0], &t[1], &t[2]) != 3) {
                    return "Invalid translation in the scene";
                }
            } else {
                const bool is_shape = id[1] == 'S';
                node.type = is_shape ? VoxNode::SHAPE : VoxNode::GROUP;
                const int32_t count = chunk.i32();
                node.children = chunk.pos;
                for (int32_t i = 0; i < count && !chunk.failed; ++i) {
                    chunk.i32();
                    if (is_shape) {
                        chunk.dict();
                    }
                }

                // Only the first object of a shape is used, the other ones don't follow directly
                node.child_count = count <= 0 ? 0 : is_shape ? 1 : count;
            }

            if (chunk.failed) {
                return "Damaged file (scene)";
            }
            nodes[node_id] = node;
        }
    }

    if (!shape_count) {
        return "No objects in the file";
    }

    if (!has_palette) {
        return "The file has no palette, save it with MagicaVoxel";
    }

    const char* const section_error = vox_sections(row_names, row_name_count, grid);
    if (section_error) {
        return section_error;
    }

    // The layers are at the end of the file
    for (int32_t i = 0; i < node_count; ++i) {
        const int32_t layer = nodes[i].layer;
        if (layer >= 0 && layer < (int32_t) ARRAY_COUNT(layers_hidden) && layers_hidden[layer]) {
            nodes[i].hidden = true;
        }
    }

    // One object: origin = its center, the position in the scene doesn't matter. Its rotation does.
    const VoxTransform identity = { { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }, { 0, 0, 0 } };
    int32_t instance_count = 0;
    if (node_count && !vox_scene_collect(nodes, node_count, 0, identity, 0, NULL, &instance_count)) {
        return "Damaged file (scene)";
    }

    vox_memory_commit(memory, (size_t) (instance_count + 1) * sizeof(VoxInstance));
    VoxInstance* const instances = (VoxInstance *) memory_get(memory, (size_t) (instance_count + 1) * sizeof(VoxInstance));
    if (!node_count || (shape_count == 1 && instance_count != 1)) {
        instances[0] = { 0, identity };
        instance_count = 1;
    } else {
        instance_count = 0;
        vox_scene_collect(nodes, node_count, 0, identity, 0, instances, &instance_count);
    }

    int32_t min[3] = { INT32_MAX, INT32_MAX, INT32_MAX };
    int32_t max[3] = { INT32_MIN, INT32_MIN, INT32_MIN };
    bool has_voxels = false;
    for (int32_t i = 0; i < instance_count; ++i) {
        const VoxInstance& instance = instances[i];
        if (instance.shape < 0 || instance.shape >= shape_count) {
            return "Unknown object in the scene";
        }

        // The box of the object is part of the model -> empty borders can be used to move the origin
        const VoxShape& shape = shapes[instance.shape];
        const int32_t corners[2][3] = { { 0, 0, 0 }, { shape.size[0] - 1, shape.size[1] - 1, shape.size[2] - 1 } };
        for (const int32_t* const corner : corners) {
            int32_t position[3];
            vox_scene_position(instance.transform, shape.size, corner, position);
            for (int32_t r = 0; r < 3; ++r) {
                min[r] = oms_min(min[r], position[r]);
                max[r] = oms_max(max[r], position[r]);
            }
        }
        has_voxels |= shape.voxel_count > 0;
    }

    if (!has_voxels) {
        return "No visible voxels in the file";
    }

    grid->volume = 1;
    for (int32_t i = 0; i < 3; ++i) {
        grid->size[i] = max[i] - min[i] + 1;
        if (grid->size[i] > VOX_SIZE_MAX) {
            return "The model is too large";
        }
        grid->volume *= (size_t) grid->size[i];
    }
    if (grid->volume > VOX_VOLUME_MAX) {
        return "The model is too large";
    }

    vox_memory_commit(memory, grid->volume);
    grid->colors = (uint8_t *) memory_get(memory, grid->volume);
    memset(grid->colors, 0, grid->volume);
    for (int32_t i = 0; i < instance_count; ++i) {
        const VoxShape& shape = shapes[instances[i].shape];
        for (int32_t k = 0; k < shape.voxel_count; ++k) {
            const VoxVoxel voxel = shape.voxels[k];
            const int32_t local[3] = { voxel.x, voxel.y, voxel.z };
            int32_t p[3];
            vox_scene_position(instances[i].transform, shape.size, local, p);
            grid->colors[(size_t) (p[0] - min[0])
                + (size_t) grid->size[0] * ((size_t) (p[1] - min[1]) + (size_t) grid->size[1] * (size_t) (p[2] - min[2]))
            ] = voxel.color;
        }
    }

    return NULL;
}

/**
 * Finds the empty voxels that are connected with the outside, the faces of closed cavities are never visible
 *
 * @param BufferMemory*     memory  Memory (the caller commits 5 bytes per voxel of the output)
 * @param const VoxGrid&    grid    Voxels
 *
 * @return const bool* Size of the grid + 2 per axis (one empty voxel around the model)
 */
static
const bool* vox_outside(BufferMemory* memory, const VoxGrid& grid)
{
    const int32_t w = grid.size[0] + 2;
    const int32_t h = grid.size[1] + 2;
    const int32_t d = grid.size[2] + 2;
    const size_t count = (size_t) w * (size_t) h * (size_t) d;
    bool* const outside = (bool *) memory_get(memory, count);
    memset(outside, 0, count);

    // Every voxel is added once
    ArrayVector<int32_t> stack;
    byte* const head = memory->head;
    array_vector_init(&stack, memory, (int32) count);

    outside[0] = true;
    array_vector_insert(&stack, 0);
    while (stack.count) {
        const int32_t index = stack.elements[--stack.count];
        const int32_t x = index % w;
        const int32_t y = index / w % h;
        const int32_t z = index / (w * h);

        const int32_t next[6][3] = {
            { x - 1, y, z }, { x + 1, y, z }, { x, y - 1, z }, { x, y + 1, z }, { x, y, z - 1 }, { x, y, z + 1 }
        };
        for (const int32_t* const n : next) {
            if (n[0] < 0 || n[1] < 0 || n[2] < 0 || n[0] >= w || n[1] >= h || n[2] >= d) {
                continue;
            }

            const int32_t i = n[0] + w * (n[1] + h * n[2]);
            if (!outside[i] && !grid.get(n[0] - 1, n[1] - 1, n[2] - 1)) {
                outside[i] = true;
                array_vector_insert(&stack, i);
            }
        }
    }
    memory_rewind(memory, head);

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
double vox_luminance(const uint8_t color[3])
{
    return 0.299 * color[0] + 0.587 * color[1] + 0.114 * color[2];
}

// The capacity of the text has to be large enough, it is calculated before the memory is requested
static
void vox_append(ArrayVector<char>* text, const char* format, ...)
{
    const int32_t available = text->capacity - text->count;
    va_list args;
    va_start(args, format);
    const int32_t length = vsnprintf(text->elements + text->count, (size_t) available, format, args);
    va_end(args);
    if (length < 0 || length >= available) {
        fprintf(stderr, "The text of the model is too long\n");
        exit(EXIT_FAILURE);
    }
    text->count += length;
}

// Shortest text with up to 6 decimal places
static
void vox_append_number(ArrayVector<char>* text, double value)
{
    const int32_t start = text->count;
    vox_append(text, "%.6f", value);

    const char* const number = text->elements + start;
    int32_t length = text->count - start;
    while (number[length - 1] == '0') {
        --length;
    }
    if (number[length - 1] == '.') {
        --length;
    }
    text->count = start + length;

    if (length == 2 && number[0] == '-' && number[1] == '0') {
        text->elements[start] = '0';
        --text->count;
    }
    text->elements[text->count] = '\0';
}

/**
 * Ends a line with \0
 *
 * @param char* line    Start of the line
 *
 * @return char* Start of the next line
 */
static
char* vox_line_end(char* line)
{
    char* const end = str_find(line, '\n');
    if (!end) {
        return line + str_length(line);
    }
    *end = '\0';

    return end + 1;
}

// Removes white space at the end of a line
static
void vox_line_trim(char* line)
{
    size_t length = str_length(line);
    while (length && (line[length - 1] == '\r' || line[length - 1] == ' ' || line[length - 1] == '\t')) {
        line[--length] = '\0';
    }
}

/**
 * Finds the flames of a model: connected emissive voxels
 *
 * Small spots directly below another voxel are no flames, e.g. the glowing eyes of a skull. Neither are glowing liquids
 * The voxels of the flames get the flag VOX_LAYER_FLAME, they are only visible without the particles
 *
 * @param BufferMemory*     memory  Memory (the caller commits 9 bytes per voxel)
 * @param const VoxGrid&    grid    Voxels
 * @param double            unit    Size of a voxel [m]
 * @param int32_t           max     Max. number of flames
 * @param uint8_t*          layers  Layer per voxel (updated)
 * @param VoxFlame*         flames  Output
 *
 * @return int32_t Number of flames
 */
static
int32_t vox_flames(BufferMemory* memory, const VoxGrid& grid, double unit, int32_t max, uint8_t* layers, VoxFlame* flames)
{
    byte* const head = memory->head;
    bool* const done = (bool *) memory_get(memory, grid.volume);
    for (size_t i = 0; i < grid.volume; ++i) {
        done[i] = layers[i] & VOX_LAYER_LIQUID;
    }
    ArrayVector<int32_t> open;
    ArrayVector<int32_t> voxels;
    array_vector_init(&open, memory, (int32) grid.volume);
    array_vector_init(&voxels, memory, (int32) grid.volume);
    const int32_t w = grid.size[0];
    const int32_t h = grid.size[1];

    int32_t flame_count = 0;
    for (size_t start = 0; start < grid.volume && flame_count < max; ++start) {
        if (done[start] || !grid.emissive[grid.colors[start]] || !grid.colors[start]) {
            continue;
        }

        int32_t min[3] = { w, h, grid.size[2] };
        int32_t top[3] = { 0, 0, -1 };
        int32_t max_xy[2] = {};
        double color[3] = {};
        done[start] = true;
        array_vector_reset(&open);
        array_vector_reset(&voxels);
        array_vector_insert(&open, (int32_t) start);
        while (open.count) {
            const int32_t index = open.elements[--open.count];
            array_vector_insert(&voxels, index);
            const int32_t p[3] = { index % w, index / w % h, index / (w * h) };
            for (int32_t i = 0; i < 3; ++i) {
                min[i] = oms_min(min[i], p[i]);
                color[i] += vox_linear(grid.palette[grid.colors[index]][i] / 255.0);
            }
            max_xy[0] = oms_max(max_xy[0], p[0]);
            max_xy[1] = oms_max(max_xy[1], p[1]);
            if (p[2] > top[2]) {
                memcpy(top, p, sizeof(top));
            }

            for (int32_t i = 0; i < 27; ++i) {
                const int32_t x = p[0] + i % 3 - 1;
                const int32_t y = p[1] + i / 3 % 3 - 1;
                const int32_t z = p[2] + i / 9 - 1;
                const uint8_t next = grid.get(x, y, z);
                const int32_t next_index = x + w * (y + h * z);
                if (next && grid.emissive[next] && !done[next_index]) {
                    done[next_index] = true;
                    array_vector_insert(&open, next_index);
                }
            }
        }

        if (top[2] - min[2] < 3 && grid.get(top[0], top[1], top[2] + 1)) {
            continue;
        }

        for (int32_t i = 0; i < voxels.count; ++i) {
            layers[voxels.elements[i]] |= VOX_LAYER_FLAME;
        }

        VoxFlame& flame = flames[flame_count++];
        flame.part = layers[start] & VOX_LAYER_PART;
        flame.center[0] = 0.5 * (min[0] + max_xy[0] + 1 - w) * unit;
        flame.center[1] = 0.5 * (h - min[1] - max_xy[1] - 1) * unit;
        flame.bottom = min[2] * unit;
        flame.width = oms_min(max_xy[0] - min[0], max_xy[1] - min[1]) * unit + unit;
        flame.height = (top[2] - min[2] + 1) * unit;
        const double brightest = oms_max(color[0], oms_max(color[1], color[2]));
        for (int32_t i = 0; i < 3; ++i) {
            flame.color[i] = brightest > 0.0 ? color[i] / brightest : 1.0;
        }
    }
    memory_rewind(memory, head);

    return flame_count;
}

/**
 * Reads the moving parts + liquids of a voxtxt file + assigns their voxels
 *
 * @param BufferMemory*     memory  Memory (the caller commits two times the length of the statements)
 * @param const VoxGrid&    grid    Voxels
 * @param double            unit    Size of a voxel [m]
 * @param const char**      extra   Statements of the voxtxt file, the "voxels" + "liquid" lines are removed
 * @param uint8_t*          layers  Layer per voxel (updated)
 * @param VoxPart*          parts   Output (VOX_PARTS_MAX)
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_parts_read(
    BufferMemory* memory, const VoxGrid& grid, double unit, const char** extra, uint8_t* layers, VoxPart* parts
)
{
    // The last line can get a line break
    const size_t extra_length = str_length(*extra);
    ArrayVector<char> text;
    array_vector_init(&text, memory, (int32) extra_length + 2);
    text.elements[0] = '\0';
    char* next = (char *) memory_get(memory, extra_length + 1);
    memcpy(next, *extra, extra_length + 1);

    int32_t part_count = 0;
    bool is_part = false;
    bool has_voxels = false;
    bool is_changed = false;
    double pivot = 0.0;
    while (*next) {
        const char* const line = next;
        next = vox_line_end(next);

        char name[64];
        char motion[16];
        char section[64] = "";
        double value;
        int32_t box[6];
        if (sscanf(line, " part %63s %15s %*f %lf", name, motion, &pivot) == 3) {
            if (part_count >= VOX_PARTS_MAX) {
                return "Too many moving parts";
            }
            is_part = true;
            has_voxels = false;
            str_copy(parts[part_count].name, name);
            parts[part_count++].chain_end = 1.0e9;
        } else if (is_part && sscanf(line, " length %lf", &value) == 1) {
            parts[part_count - 1].chain_end = value > 0.0 ? (pivot - value) / unit : 1.0e9;
        } else if (is_part && sscanf(line, " %15s", motion) == 1 && str_compare(motion, "end") == 0) {
            is_part = false;
            if (!has_voxels) {
                return "A moving part has no voxels";
            }
        } else if ((is_part && sscanf(line, " %15s", motion) == 1 && str_compare(motion, "voxels") == 0)
            || str_starts_with(line, "liquid ")
        ) {
            if (sscanf(
                line, " %*s %d %d %d %d %d %d %63s",
                &box[0], &box[1], &box[2], &box[3], &box[4], &box[5], section
            ) < 6) {
                return "Expected: voxels|liquid <x> <y> <z> <x> <y> <z> [<section>]";
            }
            is_changed = true;

            int32_t index = 0;
            while (section[0] && index < grid.section_count && str_compare(grid.sections[index], section) != 0) {
                ++index;
            }
            if (section[0] && index == grid.section_count) {
                return "Unknown section of a moving part or liquid";
            }

            for (int32_t z = oms_max(box[2], 0); z <= oms_min(box[5], grid.size[2] - 1); ++z) {
                for (int32_t y = oms_max(box[1], 0); y <= oms_min(box[4], grid.size[1] - 1); ++y) {
                    for (int32_t x = oms_max(box[0], 0); x <= oms_min(box[3], grid.size[0] - 1); ++x) {
                        const uint8_t color = grid.get(x, y, z);
                        const size_t i = (size_t) x + (size_t) grid.size[0] * ((size_t) y + (size_t) grid.size[1] * (size_t) z);
                        if (color && (!section[0] || grid.color_sections[color] == index + 1)) {
                            layers[i] = (uint8_t) (is_part
                                ? (layers[i] & ~VOX_LAYER_PART) | part_count
                                : layers[i] | VOX_LAYER_LIQUID);
                            has_voxels = true;
                        }
                    }
                }
            }
            continue;
        }

        vox_append(&text, "%s\n", line);
    }

    // Files without parts + liquids stay as they are
    if (is_changed) {
        *extra = text.elements;
    }

    return NULL;
}

static
int32 vox_mesh_compare(const void* __restrict a, const void* __restrict b) NO_EXCEPT
{
    const VoxMesh* const first = (const VoxMesh *) a;
    const VoxMesh* const second = (const VoxMesh *) b;

    return first->group != second->group ? first->group - second->group : first->layer - second->layer;
}

// Vertex of a mesh, hash 0 = empty
struct VoxVertex {
    uint32_t hash;

    // Position of its line in the text
    int32_t start;
    int32_t index;
};

// Voxels of a model, used by the low poly surface to find the visible sides
struct VoxVisibility {
    const VoxGrid* grid;
    const uint8_t* layers;
    const bool* outside;
};

// Same rules as for the voxels. colors = voxels after the small details were removed
static
bool vox_is_visible(const void* data, const uint8_t* colors, const int32_t voxel[3], const int32_t next[3])
{
    const VoxVisibility* const model = (const VoxVisibility *) data;
    const VoxGrid& grid = *model->grid;
    const int32_t w = grid.size[0];
    const int32_t h = grid.size[1];
    const bool is_inside = next[0] >= 0 && next[1] >= 0 && next[2] >= 0
        && next[0] < w && next[1] < h && next[2] < grid.size[2];
    const int32_t other = next[0] + w * (next[1] + h * next[2]);
    if (!is_inside || !colors[other]) {
        // A removed voxel is outside
        return model->outside[next[0] + 1 + (w + 2) * (next[1] + 1 + (h + 2) * (next[2] + 1))]
            || (is_inside && grid.colors[other]);
    }

    const int32_t index = voxel[0] + w * (voxel[1] + h * voxel[2]);

    return (grid.surfaces[colors[other]].alpha < 1.0 && grid.surfaces[colors[index]].alpha >= 1.0)
        || ((model->layers[index] ^ model->layers[other]) & VOX_LAYER_PART)
        || ((model->layers[other] & VOX_LAYER_FLAME) && !(model->layers[index] & VOX_LAYER_FLAME));
}

/**
 * Creates the model of a vox file
 *
 * @param BufferMemory*         memory      Memory
 * @param const VoxGrid&        grid        Voxels
 * @param const VoxSettings&    settings    Settings of the directory
 * @param const char*           name        Model name (a-z, 0-9, _)
 * @param const char*           extra       Additional statements of the model
 * @param const VoxPreset*      preset      Different section colors (NULL = none)
 * @param ArrayVector<char>*    text        Output: modeltxt (NULL = only the info is needed)
 * @param VoxModelInfo*         info        Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_model_create(
    BufferMemory* memory, const VoxGrid& grid, const VoxSettings& settings, const char* name, const char* extra,
    const VoxPreset* preset, ArrayVector<char>* text, VoxModelInfo* info
)
{
    const int32_t w = grid.size[0] + 2;
    const int32_t h = grid.size[1] + 2;
    const size_t outside_count = (size_t) w * (size_t) h * (size_t) (grid.size[2] + 2);
    const size_t extra_length = str_length(extra);
    const int32_t size_max = oms_max(grid.size[0], oms_max(grid.size[1], grid.size[2]));

    // Every voxel has max. 6 visible sides
    size_t quad_max = 0;
    for (size_t i = 0; i < grid.volume; ++i) {
        quad_max += grid.colors[i] ? 6 : 0;
    }
    if (quad_max > INT32_MAX) {
        return "The model is too large";
    }

    // outside + its stack, layers + flames, mask, statements, bodies, quads
    vox_memory_commit(
        memory,
        outside_count * 5 + grid.volume * (1 + 9 + sizeof(uint16_t)) + (size_t) size_max * (size_t) size_max * sizeof(uint32_t)
            + extra_length * 3 + quad_max * sizeof(VoxQuad)
    );
    const bool* const outside = vox_outside(memory, grid);

    // Layer << 8 | color, a chain also contains its segment
    uint32_t* const mask = (uint32_t *) memory_get(memory, (size_t) size_max * (size_t) size_max * sizeof(uint32_t));
    double areas[256] = {};
    double centers[256][3] = {};
    const double unit = 1.0 / settings.voxels_per_meter;

    uint8_t* const layers = (uint8_t *) memory_get(memory, grid.volume);
    memset(layers, 0, grid.volume);
    VoxPart parts[VOX_PARTS_MAX];
    const char* const part_error = vox_parts_read(memory, grid, unit, &extra, layers, parts);
    if (part_error) {
        return part_error;
    }

    bool is_liquid[256] = {};
    for (int32_t color = 1; color < 256; ++color) {
        const int32_t section = grid.color_sections[color];
        for (int32_t i = 0; i < settings.liquid_count && section; ++i) {
            is_liquid[color] |= str_compare(settings.liquids[i], grid.sections[section - 1]) == 0;
        }
    }
    for (size_t i = 0; i < grid.volume; ++i) {
        layers[i] |= is_liquid[grid.colors[i]] ? VOX_LAYER_LIQUID : 0;
    }

    // Every glow group needs a light, the flames get the remaining emitters
    double hues[VOX_GLOW_GROUPS_MAX];
    int32_t hue_count = 0;
    for (size_t i = 0; i < grid.volume && settings.fire; ++i) {
        const uint8_t color = grid.colors[i];
        if (!color || !grid.emissive[color] || hue_count >= VOX_GLOW_GROUPS_MAX) {
            continue;
        }

        const double hue = vox_hue(grid.palette[color]);
        bool is_new = true;
        for (int32_t k = 0; k < hue_count; ++k) {
            is_new &= vox_hue_distance(hues[k], hue) > VOX_GLOW_HUE_DISTANCE;
        }
        if (is_new) {
            hues[hue_count++] = hue;
        }
    }
    VoxFlame flames[VOX_EMITTERS_MAX];
    int32_t flame_count = settings.fire
        ? vox_flames(memory, grid, unit, VOX_EMITTERS_MAX - hue_count, layers, flames)
        : 0;
    const auto layer_get = [&](int32_t x, int32_t y, int32_t z) {
        return layers[(size_t) x + (size_t) grid.size[0] * ((size_t) y + (size_t) grid.size[1] * (size_t) z)];
    };

    // The unused part of the memory is returned afterwards
    uint16_t* const bodies = (uint16_t *) memory_get(memory, grid.volume * sizeof(uint16_t));

    // Only the voxels of chains remain, they are bent at their edges. Everything else becomes a low poly surface
    ArrayVector<VoxQuad> quads;
    array_vector_init(&quads, memory, (int32) quad_max + 1);
    for (int32_t axis = 0; axis < 3; ++axis) {
        // u + v in ascending order
        const int32_t u = axis == 0 ? 1 : 0;
        const int32_t v = axis == 2 ? 1 : 2;
        const int32_t width = grid.size[u];
        const int32_t height = grid.size[v];

        for (int32_t side = 0; side < 2; ++side) {
            for (int32_t slice = 0; slice < grid.size[axis]; ++slice) {
                memset(mask, 0, (size_t) width * (size_t) height * sizeof(mask[0]));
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

                        const VoxQuad quad = { color, (uint8_t) (key >> 8), (uint8_t) axis, side != 0, slice + side, a, b, a1, b1 };
                        if (key >> 16) {
                            array_vector_insert(&quads, quad);
                        }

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

    memory_rewind(memory, (byte *) ALIGN_UP((uintptr_t) (quads.elements + quads.count), sizeof(size_t)));

    // Groups of similar glow colors, the most common ones first (same area: order of the palette)
    int32_t order[256];
    int32_t order_count = 0;
    for (int32_t i = 1; i < 256; ++i) {
        if (areas[i] <= 0.0) {
            continue;
        }

        int32_t position = order_count++;
        while (position > 0 && areas[order[position - 1]] < areas[i]) {
            order[position] = order[position - 1];
            --position;
        }
        order[position] = i;
    }

    // Meshes + sections of the voxtxt file
    const char* sections[VOX_SECTIONS_MAX];
    memcpy(sections, grid.sections, sizeof(sections));
    int32_t section_count = grid.section_count;
    char extra_sections[VOX_SECTIONS_MAX][64];
    uint32_t extra_colors[VOX_SECTIONS_MAX];
    int32_t extra_vertex_count = 0;
    double extra_min[3] = { 1e9, 1e9, 1e9 };
    double extra_max[3] = { -1e9, -1e9, -1e9 };
    int32_t extra_section = 0;
    uint8_t extra_vertex_colors[VOX_SECTIONS_MAX][3] = {};
    bool extra_has_color[VOX_SECTIONS_MAX] = {};
    const bool has_extra_mesh = str_starts_with(extra, "layout ") || str_contains(extra, "\nlayout ");
    char* next = vox_text_copy(memory, extra, str_length(extra));
    while (*next) {
        const char* const line = next;
        next = vox_line_end(next);

        double p[3];
        char section[64];
        unsigned int color;
        if (str_starts_with(line, "layout ") && str_compare(line, VOX_EXTRA_LAYOUT) != 0) {
            return "The meshes of a " VOX_EXTRA_EXTENSION " file need: " VOX_EXTRA_LAYOUT;
        } else if (sscanf(line, "v %lf %lf %lf", &p[0], &p[1], &p[2]) == 3) {
            ++extra_vertex_count;
            for (int32_t i = 0; i < 3; ++i) {
                extra_min[i] = oms_min(extra_min[i], p[i]);
                extra_max[i] = oms_max(extra_max[i], p[i]);
            }

            // Color of a section that only consists of these meshes
            double c[3];
            int vertex_section;
            if (sscanf(
                line, "v %*f %*f %*f %*f %*f %*f %*f %*f %lf %lf %lf %*f %d", &c[0], &c[1], &c[2], &vertex_section
            ) == 4 && vertex_section > 0 && vertex_section <= VOX_SECTIONS_MAX) {
                extra_section = extra_section ? extra_section : vertex_section;
                uint8_t* const vertex_color = extra_vertex_colors[vertex_section - 1];
                for (int32_t i = 0; i < 3 && !extra_has_color[vertex_section - 1]; ++i) {
                    vertex_color[i] = (uint8_t) (oms_min(oms_max(c[i], 0.0), 1.0) * 255.0 + 0.5);
                }
                extra_has_color[vertex_section - 1] = true;
            }
        } else if (sscanf(line, "section %63s %x", section, &color) == 2) {
            if (section_count >= VOX_SECTIONS_MAX) {
                return "Too many color sections (vox + " VOX_EXTRA_EXTENSION ")";
            }
            const int32_t index = section_count - grid.section_count;
            str_copy(extra_sections[index], section);
            extra_colors[index] = color & 0xFFFFFF;
            sections[section_count++] = extra_sections[index];
        }
    }

    // The color of a section is its most common one, all other ones are shades of it
    memset(info, 0, sizeof(*info));
    memset(info->section_colors, 0xFF, sizeof(info->section_colors));
    uint8_t section_colors[VOX_SECTIONS_MAX][3] = {};
    double shades[256] = {};
    uint8_t colors[256][3];
    memcpy(colors, grid.palette, sizeof(colors));
    for (int32_t i = 0; i < grid.section_count; ++i) {
        int32_t base = 0;
        for (int32_t k = 0; k < order_count; ++k) {
            const int32_t color = order[k];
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
        for (int32_t k = 0; k < preset->color_count; ++k) {
            const VoxPresetColor& entry = preset->colors[k];
            int32_t section = 0;
            while (section < section_count && str_compare(sections[section], entry.section) != 0) {
                ++section;
            }
            if (section == section_count) {
                return "Unknown section in " VOX_COLORS_FILE;
            }

            info->section_colors[section] = entry.color;
            if (section >= grid.section_count) {
                extra_colors[section - grid.section_count] = entry.color & 0xFFFFFF;
            }
            for (int32_t color = 1; color < 256; ++color) {
                for (int32_t i = 0; i < 3 && grid.color_sections[color] == section + 1; ++i) {
                    const double value = (double) ((entry.color >> (16 - i * 8)) & 0xFF) * shades[color];
                    colors[color][i] = (uint8_t) oms_min(value + 0.5, 255.0);
                }
            }
        }
    }

    int32_t groups[256] = {};
    VoxGlow glows[VOX_GLOW_GROUPS_MAX];
    int32_t glow_count = 0;
    for (int32_t k = 0; k < order_count; ++k) {
        const int32_t color = order[k];
        if (!grid.emissive[color]) {
            continue;
        }

        const double hue = vox_hue(grid.palette[color]);
        int32_t best = 0;
        for (int32_t i = 1; i < glow_count; ++i) {
            if (vox_hue_distance(glows[i].hue, hue) < vox_hue_distance(glows[best].hue, hue)) {
                best = i;
            }
        }
        if (!glow_count
            || (vox_hue_distance(glows[best].hue, hue) > VOX_GLOW_HUE_DISTANCE && glow_count < VOX_GLOW_GROUPS_MAX)
        ) {
            best = glow_count++;
            glows[best] = { {}, hue, 0.0, {} };
        }

        VoxGlow& glow = glows[best];
        for (int32_t i = 0; i < 3; ++i) {
            glow.color[i] += areas[color] * vox_linear(colors[color][i] / 255.0);
            glow.center[i] += centers[color][i];
        }
        glow.area += areas[color];
        groups[color] = best + 1;
    }

    const double half[2] = { 0.5 * grid.size[0], 0.5 * grid.size[1] };
    for (int32_t i = 0; i < glow_count; ++i) {
        VoxGlow& glow = glows[i];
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
    const bool has_extra_emitter = str_starts_with(extra, "emitter ") || str_contains(extra, "\nemitter ");
    flame_count = has_extra_emitter ? 0 : flame_count;

    // Colors of the icon
    if (order_count) {
        const uint8_t* const first = colors[order[0]];
        const uint8_t* second = first;
        double best = 0.0;
        for (int32_t k = 0; k < order_count; ++k) {
            const int32_t color = order[k];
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
        if (extra_section > 0 && extra_section <= section_count) {
            const int32_t index = extra_section - 1;
            const uint32_t preset_color = info->section_colors[index];
            info->color2 = info->color;
            if (preset_color != 0xFFFFFFFF) {
                info->color = preset_color & 0xFFFFFF;
            } else if (index < grid.section_count) {
                info->color = (uint32_t) section_colors[index][0] << 16
                    | (uint32_t) section_colors[index][1] << 8 | section_colors[index][2];
            } else {
                info->color = extra_colors[index - grid.section_count];
            }
        }
    }

    // Metal + glass, the materials follow the ones of the glow colors
    VoxSurface surfaces[VOX_SURFACES_MAX];
    int32_t surface_count = 0;
    for (int32_t k = 0; k < order_count; ++k) {
        const int32_t color = order[k];
        const VoxSurface& surface = grid.surfaces[color];
        if (groups[color] || surface == VoxSurface()) {
            continue;
        }

        int32_t i = 0;
        while (i < surface_count && !(surfaces[i] == surface)) {
            ++i;
        }
        if (i == surface_count) {
            if (i >= VOX_SURFACES_MAX) {
                return "Too many different metal + glass materials";
            }
            surfaces[surface_count++] = surface;
        }
        groups[color] = glow_count + i + 1;
    }

    const VoxVisibility visibility = { &grid, layers, outside };
    VoxLowPolyInput surface_input = {};
    memcpy(surface_input.size, grid.size, sizeof(surface_input.size));
    surface_input.palette = grid.palette;
    surface_input.colors = grid.colors;
    surface_input.layers = layers;
    surface_input.bodies = bodies;
    surface_input.is_visible = vox_is_visible;
    surface_input.visible_data = &visibility;
    for (int32_t color = 0; color < 256; ++color) {
        surface_input.color_keys[color] = groups[color] << 8 | grid.color_sections[color];
    }
    for (size_t i = 0; i < grid.volume; ++i) {
        const int32_t z = (int32_t) (i / ((size_t) grid.size[0] * (size_t) grid.size[1]));
        const uint8_t part = layers[i] & VOX_LAYER_PART;
        const bool is_chain = part && z >= parts[part - 1].chain_end;
        bodies[i] = grid.colors[i] && !is_chain
            ? (uint16_t) ((layers[i] & (VOX_LAYER_PART | VOX_LAYER_FLAME))
                | (grid.surfaces[grid.colors[i]].alpha < 1.0 ? VOX_LOWPOLY_GLASS : 0))
            : (uint16_t) VOX_LOWPOLY_NONE;
    }
    ArrayVector<VoxLowPolyTriangle> triangles;
    vox_lowpoly_create(memory, surface_input, &triangles);

    info->vertex_count = quads.count * 4 + triangles.count * 3 + extra_vertex_count;
    info->light_count = settings.light && !has_extra_emitter ? glow_count : 0;
    info->has_emitter = info->light_count || flame_count || has_extra_emitter;

    for (int32_t i = 0; i < info->light_count; ++i) {
        const double* const color = glows[i].color;
        info->light_colors[i] = (uint32_t) vox_linear_to_srgb(color[0]) << 16
            | (uint32_t) vox_linear_to_srgb(color[1]) << 8 | (uint32_t) vox_linear_to_srgb(color[2]);
    }

    // Corners of the quads in model space
    const auto corner = [&](const VoxQuad& quad, int32_t a, int32_t b, double out[3]) {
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
    const auto model_position = [&](const double p[3], double out[3]) {
        out[0] = (p[0] - half[0]) * unit;
        out[1] = p[2] * unit;
        out[2] = (half[1] - p[1]) * unit;
    };
    for (int32_t t = 0; t < triangles.count; ++t) {
        const VoxLowPolyTriangle& triangle = triangles.elements[t];
        for (const auto& p : triangle.position) {
            double position[3];
            model_position(p, position);
            for (int32_t i = 0; i < 3; ++i) {
                info->bounds_min[i] = oms_min(info->bounds_min[i], position[i]);
                info->bounds_max[i] = oms_max(info->bounds_max[i], position[i]);
            }
        }
    }
    for (int32_t q = 0; q < quads.count; ++q) {
        const VoxQuad& quad = quads.elements[q];
        double lo[3];
        double hi[3];
        corner(quad, quad.u0, quad.v0, lo);
        corner(quad, quad.u1, quad.v1, hi);
        for (int32_t i = 0; i < 3; ++i) {
            info->bounds_min[i] = oms_min(info->bounds_min[i], oms_min(lo[i], hi[i]));
            info->bounds_max[i] = oms_max(info->bounds_max[i], oms_max(lo[i], hi[i]));
        }
    }

    for (int32_t i = 0; i < 3; ++i) {
        info->bounds_min[i] = oms_min(info->bounds_min[i], extra_min[i]);
        info->bounds_max[i] = oms_max(info->bounds_max[i], extra_max[i]);
    }

    if (!text) {
        return NULL;
    }

    const size_t face_length = ((size_t) quads.count + (size_t) triangles.count) * VOX_TEXT_FACE + 1;
    const size_t text_length = VOX_TEXT_BLOCKS + str_length(extra) + face_length
        + ((size_t) quads.count * 4 + (size_t) triangles.count * 3) * VOX_TEXT_VERTEX;
    if (text_length > INT32_MAX) {
        return "The model is too large";
    }

    // Hash table of the vertices, max. half of it is used
    uint32_t vertex_slots = 16;
    while (vertex_slots < (uint32_t) triangles.count * 6) {
        vertex_slots *= 2;
    }
    vox_memory_commit(memory, text_length + face_length + vertex_slots * sizeof(VoxVertex));
    VoxVertex* const vertices = (VoxVertex *) memory_get(memory, vertex_slots * sizeof(VoxVertex));
    array_vector_init(text, memory, (int32) text_length);
    ArrayVector<char> faces;
    array_vector_init(&faces, memory, (int32) face_length);
    vox_append(text, "version 1\n# Created from %s.vox, bottom center = origin, front = +z, units = meters\nmodel %s\n\n", name, name);

    if (grid.section_count) {
        vox_append(text, "# Colors that can be changed for every placed object\n");
        for (int32_t i = 0; i < grid.section_count; ++i) {
            const uint8_t* const color = section_colors[i];
            vox_append(text, "section %s 0x%02X%02X%02X\n", grid.sections[i], color[0], color[1], color[2]);
        }
        vox_append(text, "\n");
    }

    if (info->light_count) {
        vox_append(text, "# Glow (on, brightness, color = 12 bytes)\nmemory 12\n\n");
        for (int32_t i = 0; i < glow_count; ++i) {
            const VoxGlow& glow = glows[i];

            // The light moves with the part that contains most of its voxels
            double part_areas[VOX_PARTS_MAX + 1] = {};
            for (int32_t q = 0; q < quads.count; ++q) {
                const VoxQuad& quad = quads.elements[q];
                if (groups[quad.color] == i + 1) {
                    part_areas[quad.layer & VOX_LAYER_PART] += (double) (quad.u1 - quad.u0) * (double) (quad.v1 - quad.v0);
                }
            }
            for (int32_t t = 0; t < triangles.count; ++t) {
                const VoxLowPolyTriangle& triangle = triangles.elements[t];
                if (groups[triangle.color] == i + 1) {
                    double normal[3];
                    vox_lowpoly_normal(triangle.position[0], triangle.position[1], triangle.position[2], normal);
                    part_areas[triangle.layer & VOX_LAYER_PART] += 0.5
                        * sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
                }
            }
            int32_t part = 0;
            for (int32_t k = 1; k <= VOX_PARTS_MAX; ++k) {
                part = part_areas[k] > part_areas[part] ? k : part;
            }

            // Orange lights flicker
            const bool is_flame = settings.fire || vox_hue_distance(glow.hue, 15.0) < 20.0;
            const double strength = sqrt(glow.area);
            vox_append(
                text,
                "emitter %s light %s %.3f %.3f %.3f\n    brightness %.2f\n    range %.2f\n    color 0x%06X\n%send\n\n",
                is_flame ? "flame" : "glow", part ? parts[part - 1].name : "-", glow.center[0], glow.center[1], glow.center[2],
                oms_min(1.0 + 4.0 * strength, 5.0), oms_min(3.5 + 8.0 * strength, 11.0),
                info->light_colors[i],
                is_flame ? "    flicker 1\n" : ""
            );
        }
    }

    for (int32_t i = 0; i < flame_count; ++i) {
        // The particles replace the voxels of the flame: they start at its bottom and rise above it
        const VoxFlame& flame = flames[i];
        const double life = oms_min(oms_max(0.35 + 0.35 * flame.height, 0.5), 0.9);
        const double size = oms_min(oms_max(0.38 * flame.width, 0.04), 0.4);
        char number[16] = "";
        if (i) {
            snprintf(number, sizeof(number), "_%d", i + 1);
        }
        vox_append(
            text,
            "emitter fire%s particles %s %.3f %.3f %.3f\n    class fire\n    amount %.0f\n    spread %.3f\n    speed %.2f\n"
            "    lifetime %.2f\n    turbulence %.4f\n    size_at_start %.3f\n    size_at_end %.3f\n    illuminates 0\n",
            number, flame.part ? parts[flame.part - 1].name : "-",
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
                text, "    color_at_start 0x%02X%02X%02X\n    color_at_end 0x%02X%02X%02X\n",
                color[0], color[1], color[2], color[0] / 2, color[1] / 2, color[2] / 2
            );
        }
        vox_append(text, "end\n\n");
    }

    if (*extra) {
        vox_append(text, "%s\n", extra);
    }

    // Meshes: one per material, moving part + flame/liquid. The materials of flames + liquids follow the normal ones
    VoxMesh meshes[VOX_MESHES_MAX];
    int32_t mesh_count = 0;
    const auto mesh_add = [&](uint8_t color, uint8_t layer) {
        int32_t i = 0;
        while (i < mesh_count && (meshes[i].group != groups[color] || meshes[i].layer != layer)) {
            ++i;
        }
        if (i == VOX_MESHES_MAX) {
            return false;
        }
        if (i == mesh_count) {
            meshes[mesh_count++] = { groups[color], layer, 0 };
        }

        return true;
    };
    bool has_space = true;
    for (int32_t i = 0; i < quads.count && has_space; ++i) {
        has_space = mesh_add(quads.elements[i].color, quads.elements[i].layer);
    }
    for (int32_t i = 0; i < triangles.count && has_space; ++i) {
        has_space = mesh_add(triangles.elements[i].color, triangles.elements[i].layer);
    }
    if (!has_space) {
        return "Too many meshes (materials x moving parts)";
    }
    insertionsort_small(meshes, (size_t) mesh_count, sizeof(VoxMesh), vox_mesh_compare);

    // Group + VOX_LAYER_FLAME/VOX_LAYER_LIQUID
    struct Material {
        int32_t group;
        uint8_t flags;
    };
    Material materials[VOX_MATERIALS_MAX];
    int32_t material_count = 0;
    for (int32_t i = 0; i <= glow_count + surface_count; ++i) {
        materials[material_count++] = { i, 0 };
    }
    for (int32_t i = 0; i < mesh_count; ++i) {
        const Material material = { meshes[i].group, (uint8_t) (meshes[i].layer & ~VOX_LAYER_PART) };
        int32_t index = 0;
        while (index < material_count
            && (materials[index].group != material.group || materials[index].flags != material.flags)
        ) {
            ++index;
        }
        if (index == material_count) {
            materials[material_count++] = material;
        }
        meshes[i].material = index + 1;
    }

    for (int32_t i = 0; i < material_count; ++i) {
        const int32_t group = materials[i].group;
        const char* const suffix = (materials[i].flags & VOX_LAYER_FLAME)
            ? "_flame"
            : (materials[i].flags & VOX_LAYER_LIQUID) ? "_liquid" : "";
        const char* const flags = (materials[i].flags & VOX_LAYER_FLAME)
            ? " flame"
            : (materials[i].flags & VOX_LAYER_LIQUID) ? " liquid" : "";
        if (!group) {
            vox_append(text, "mat %d %s_paint%s\n    rough 0.85\n    flags vcolor%s\nend\n\n", i + 1, name, suffix, flags);
        } else if (group <= glow_count) {
            const VoxGlow& glow = glows[group - 1];
            vox_append(
                text, "mat %d %s_glow_%d%s\n    emit %.3f %.3f %.3f 1.5\n    flags vcolor%s\nend\n\n",
                i + 1, name, (int) group, suffix, glow.color[0], glow.color[1], glow.color[2], flags
            );
        } else {
            const int32_t index = group - glow_count;
            const VoxSurface& surface = surfaces[index - 1];
            vox_append(
                text,
                "mat %d %s_%s_%d%s\n    base 1 1 1 %.2f\n    metal %.2f\n    rough %.2f\n%s    flags vcolor%s\nend\n\n",
                i + 1, name, surface.alpha < 1.0 ? "glass" : "metal", (int) index, suffix,
                surface.alpha, surface.metallic, surface.roughness, surface.alpha < 1.0 ? "    alpha blend\n" : "", flags
            );
        }
    }

    if (!has_extra_mesh) {
        vox_append(text, grid.section_count ? "layout pos nrm col sec\n" : "layout pos nrm col\n");
    }
    int32_t vertex = extra_vertex_count;

    // Attributes behind the normal
    const auto color_attributes = [&](uint8_t index, char* out, size_t out_size) {
        const uint8_t* const color = colors[index];
        char section[32] = "";
        if (has_extra_mesh && !grid.color_sections[index]) {
            snprintf(section, sizeof(section), "  0 1");
        } else if (grid.section_count) {
            snprintf(section, sizeof(section), "  %d %.4f", grid.color_sections[index], shades[index]);
        }
        snprintf(
            out, out_size, "%s  %.3f %.3f %.3f 1%s\n",
            has_extra_mesh ? "  0 0" : "", color[0] / 255.0, color[1] / 255.0, color[2] / 255.0, section
        );
    };

    for (int32_t m = 0; m < mesh_count; ++m) {
        const VoxMesh& mesh = meshes[m];
        array_vector_reset(&faces);
        faces.elements[0] = '\0';
        memset(vertices, 0, vertex_slots * sizeof(VoxVertex));
        for (int32_t t = 0; t < triangles.count; ++t) {
            const VoxLowPolyTriangle& triangle = triangles.elements[t];
            if (groups[triangle.color] != mesh.group || triangle.layer != mesh.layer) {
                continue;
            }

            double normal[3];
            vox_lowpoly_normal(triangle.position[0], triangle.position[1], triangle.position[2], normal);
            const double length = sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
            char attributes[128];
            color_attributes(triangle.color, attributes, sizeof(attributes));

            // Front faces are clockwise
            int32_t indices[3];
            for (int32_t i = 0; i < 3; ++i) {
                double position[3];
                model_position(triangle.position[2 - i], position);

                // Neighboring triangles of a flat side share their vertices
                const int32_t start = text->count;
                vox_append(text, "v");
                for (const double value : position) {
                    vox_append(text, " ");
                    vox_append_number(text, value);
                }
                vox_append(text, " ");
                for (const double value : { normal[0], normal[2], -normal[1] }) {
                    vox_append(text, " ");
                    vox_append_number(text, value / length);
                }
                vox_append(text, "%s", attributes);

                // The lines end with \n -> a line can't be the start of another one
                const int32_t line_length = text->count - start;
                const uint32_t hash = hash_fnv1a_32_nonzero(text->elements + start, line_length);
                uint32_t slot = hash & (vertex_slots - 1);
                while (vertices[slot].hash && (vertices[slot].hash != hash
                    || memcmp(text->elements + vertices[slot].start, text->elements + start, (size_t) line_length) != 0)
                ) {
                    slot = (slot + 1) & (vertex_slots - 1);
                }
                if (vertices[slot].hash) {
                    text->count = start;
                    text->elements[start] = '\0';
                } else {
                    vertices[slot] = { hash, start, vertex++ };
                }
                indices[i] = vertices[slot].index;
            }
            vox_append(&faces, "f %d %d %d\n", indices[0], indices[1], indices[2]);
        }
        for (int32_t q = 0; q < quads.count; ++q) {
            const VoxQuad& quad = quads.elements[q];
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
            char color[96];
            color_attributes(quad.color, color, sizeof(color));
            char attributes[128];
            snprintf(attributes, sizeof(attributes), "  %d %d %d%s", normal[0], normal[1], normal[2], color);

            for (const int32_t* const c : corners) {
                double position[3];
                corner(quad, c[0], c[1], position);
                vox_append(text, "v ");
                vox_append_number(text, position[0]);
                vox_append(text, " ");
                vox_append_number(text, position[1]);
                vox_append(text, " ");
                vox_append_number(text, position[2]);
                vox_append(text, "%s", attributes);
            }

            vox_append(&faces, "f %d %d %d %d\n", vertex, vertex + 1, vertex + 2, vertex + 3);
            vertex += 4;
        }

        const char* const suffix = (mesh.layer & VOX_LAYER_FLAME) ? "_flame" : (mesh.layer & VOX_LAYER_LIQUID) ? "_liquid" : "";
        const uint8_t part = mesh.layer & VOX_LAYER_PART;
        const char* const part_name = part ? parts[part - 1].name : "";
        if (mesh.group > glow_count) {
            vox_append(text, "\nmesh %s_surface_%d", name, mesh.group - glow_count);
        } else if (mesh.group) {
            vox_append(text, "\nmesh %s_glow_%d", name, mesh.group);
        } else {
            vox_append(text, "\nmesh %s_paint", name);
        }
        vox_append(
            text, "%s%s%s %d%s%s\n%s\n",
            suffix, part ? "_" : "", part_name, mesh.material, part ? " " : "", part_name, faces.elements
        );
    }

    return NULL;
}

// Files
////////////////////////////////////////

// Paths are utf8 with / as separator, PATH_MAX_LENGTH

// Path of the command line. The file functions resolve "./" relative to the program on Linux -> working directory
static
void vox_path(char out[PATH_MAX_LENGTH], const char* path)
{
    #if _WIN32
        snprintf(out, PATH_MAX_LENGTH, "%s", path);
        for (char* c = out; *c; ++c) {
            *c = *c == '\\' ? '/' : *c;
        }
    #else
        char directory[PATH_MAX_LENGTH / 2];
        if (*path == '.' && getcwd(directory, sizeof(directory))) {
            snprintf(out, PATH_MAX_LENGTH, "%s/%.2000s", directory, path);
        } else {
            snprintf(out, PATH_MAX_LENGTH, "%s", path);
        }
    #endif
}

static
const char* vox_path_name(const char* path)
{
    const char* const separator = str_right(path, '/');

    return separator ? separator + 1 : path;
}

// Start of the ending incl. the dot, end of the path = no ending
static
const char* vox_path_ending(const char* path)
{
    const char* const name = vox_path_name(path);
    const char* const dot = str_right(name, '.');

    return dot && dot != name ? dot : path + str_length(path);
}

// Length of the parent directory without the separator at the end, 0 = no parent directory
static
int32_t vox_path_parent(const char* path)
{
    int32_t length = (int32_t) (vox_path_name(path) - path);
    while (length > 1 && path[length - 1] == '/') {
        --length;
    }

    return length;
}

/**
 * Reads a file
 *
 * @param BufferMemory* memory  Memory
 * @param const char*   path    Path
 * @param FileBody*     file    Output, \0 terminated
 *
 * @return bool false = the file doesn't exist or can't be read
 */
static
bool vox_file_read(BufferMemory* memory, const char* path, FileBody* file)
{
    if (!file_exists(path)) {
        return false;
    }

    const size_t size = file_size(path);
    vox_memory_commit(memory, size + 1);
    file->size = size;
    file->content = memory_get(memory, size + 1);
    file->content[0] = '\0';
    if (size) {
        file_read(path, file);
    }

    return file->content && file->size == size;
}

static
bool vox_file_write(BufferMemory* memory, const char* path, const ArrayVector<char>& text)
{
    // Unchanged files keep their time -> the libraries that depend on them aren't rebuilt
    FileBody file = {};
    byte* const head = memory->head;
    const bool is_same = vox_file_read(memory, path, &file) && file.size == (size_t) text.count
        && memcmp(file.content, text.elements, file.size) == 0;
    memory_rewind(memory, head);
    if (is_same) {
        return true;
    }

    file.size = (size_t) text.count;
    file.content = (byte *) text.elements;

    return file_write(path, &file);
}

// Files of a directory
struct VoxFileList {
    BufferMemory* memory;
    ArrayVector<VoxName> files;

    // Length of the directory, the paths are relative to it
    int32_t root_length;

    // First run: only count the files + their length
    bool is_counting;
    int32_t count;
    size_t length;
};

// Handler of iterate_directory(), argument: VoxFileList*
static
void vox_file_found(const char* path, va_list args)
{
    VoxFileList* const list = va_arg(args, VoxFileList*);
    path += list->root_length;
    while (*path == '/') {
        ++path;
    }

    // ".vox" is a name without an ending
    if (str_compare(vox_path_ending(path), ".vox") != 0) {
        return;
    }

    const size_t length = str_length(path) + 1;
    if (list->is_counting) {
        ++list->count;
        list->length += ALIGN_UP(length, sizeof(size_t));
    } else if (list->files.count < list->files.capacity) {
        char* const copy = (char *) memory_get(list->memory, length);
        memcpy(copy, path, length);
        array_vector_insert(&list->files, VoxName { copy, 0 });
    }
}

/**
 * Finds the vox files of a directory incl. its sub directories
 *
 * @param BufferMemory*         memory      Memory
 * @param const char*           directory   Directory
 * @param ArrayVector<VoxName>* files       Output: sorted paths relative to the directory, index = position
 *
 * @return bool false = the directory doesn't exist
 */
static
bool vox_files_find(BufferMemory* memory, const char* directory, ArrayVector<VoxName>* files)
{
    *files = {};
    if (!directory_exists(directory)) {
        return false;
    }

    VoxFileList list = {};
    list.memory = memory;
    list.root_length = (int32_t) str_length(directory);
    list.is_counting = true;
    iterate_directory(directory, ".vox", vox_file_found, &list);

    vox_memory_commit(memory, (size_t) (list.count + 1) * sizeof(VoxName) + list.length);
    array_vector_init(&list.files, memory, list.count + 1);
    list.files.capacity = list.count;
    list.is_counting = false;
    iterate_directory(directory, ".vox", vox_file_found, &list);

    *files = list.files;
    vox_names_sort(files);
    for (int32_t i = 0; i < files->count; ++i) {
        files->elements[i].index = i;
    }

    return true;
}

/**
 * Reads the settings of a vox file (vox.cfg in its directory + the ones above it)
 *
 * @param BufferMemory* memory      Memory, contains the texts of the settings
 * @param const char*   file        vox file
 * @param VoxSettings*  settings    Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_settings_read(BufferMemory* memory, const char* file, VoxSettings* settings)
{
    bool has_scale = false;
    bool has_light = false;
    bool has_fire = false;
    bool has_group = false;
    char directory[PATH_MAX_LENGTH];
    snprintf(directory, sizeof(directory), "%s", file);
    for (int32_t level = 0; level < 8; ++level) {
        const int32_t length = vox_path_parent(directory);
        if (!length || length == (int32_t) str_length(directory)) {
            break;
        }
        directory[length] = '\0';

        char path[PATH_MAX_LENGTH + sizeof(VOX_SETTINGS_FILE)];
        snprintf(path, sizeof(path), "%s/" VOX_SETTINGS_FILE, directory);
        FileBody content = {};
        if (str_length(path) >= PATH_MAX_LENGTH || !vox_file_read(memory, path, &content)) {
            continue;
        }

        char* next = (char *) content.content;
        while (*next) {
            char* const line = next;
            next = vox_line_end(next);
            vox_line_trim(line);
            if (!*line || *line == '#') {
                continue;
            }

            const char* const key = line;
            char* value = str_find(line, ' ');
            if (value) {
                *value++ = '\0';
                while (*value == ' ') {
                    ++value;
                }
            } else {
                value = line + str_length(line);
            }

            if (str_compare(key, "voxels_per_meter") == 0) {
                const double scale = atof(value);
                if (!(scale >= 0.1 && scale <= 10000.0)) {
                    return "Invalid voxels_per_meter in " VOX_SETTINGS_FILE;
                }
                settings->voxels_per_meter = has_scale ? settings->voxels_per_meter : scale;
                has_scale = true;
            } else if (str_compare(key, "light") == 0) {
                settings->light = has_light ? settings->light : str_compare(value, "0") != 0;
                has_light = true;
            } else if (str_compare(key, "fire") == 0) {
                settings->fire = has_fire ? settings->fire : str_compare(value, "0") != 0;
                has_fire = true;
            } else if (str_compare(key, "liquid") == 0) {
                if (settings->liquid_count >= VOX_LIQUIDS_MAX) {
                    return "Too many liquids in " VOX_SETTINGS_FILE;
                }
                settings->liquids[settings->liquid_count++] = value;
            } else if (str_compare(key, "group") == 0) {
                settings->group = has_group ? settings->group : value;
                has_group = true;
            } else if (str_compare(key, "name") == 0) {
                if (!level) {
                    settings->name = value;
                }
            } else {
                return "Unknown setting in " VOX_SETTINGS_FILE;
            }
        }
    }

    return NULL;
}

/**
 * Ends the next word of a line with \0
 *
 * @param char**    pos     Position in the line, end of the word afterwards
 *
 * @return char* Word, NULL = end of the line
 */
static
char* vox_word_next(char** pos)
{
    char* word = *pos;
    while (*word == ' ' || *word == '\t' || *word == '\r') {
        ++word;
    }
    if (!*word) {
        return NULL;
    }

    char* end = word;
    while (*end && *end != ' ' && *end != '\t' && *end != '\r') {
        ++end;
    }
    *pos = *end ? end + 1 : end;
    *end = '\0';

    return word;
}

/**
 * Reads the color variations of a directory
 *
 * @param BufferMemory*             memory  Memory
 * @param const char*               path    colors.cfg, it can be missing
 * @param ArrayVector<VoxPreset>*   presets Output
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_presets_read(BufferMemory* memory, const char* path, ArrayVector<VoxPreset>* presets)
{
    *presets = {};
    FileBody content = {};
    if (!vox_file_read(memory, path, &content)) {
        return NULL;
    }

    // A variation needs a line, a color at least 4 characters
    char* next = (char *) content.content;
    const int32_t line_max = (int32_t) str_count(next, "\n") + 1;
    const int32_t color_max = (int32_t) content.size / 4 + 1;
    vox_memory_commit(memory, (size_t) line_max * sizeof(VoxPreset) + (size_t) color_max * sizeof(VoxPresetColor));
    array_vector_init(presets, memory, line_max);
    ArrayVector<VoxPresetColor> colors;
    array_vector_init(&colors, memory, color_max);

    while (*next) {
        char* line = next;
        next = vox_line_end(next);

        VoxPreset preset = {};
        preset.name = vox_word_next(&line);
        if (!preset.name || preset.name[0] == '#') {
            continue;
        }

        preset.model = vox_word_next(&line);
        preset.colors = colors.elements + colors.count;
        for (const char* section = vox_word_next(&line); section; section = vox_word_next(&line)) {
            char* const value = vox_word_next(&line);
            if (!value) {
                preset.color_count = 0;
                break;
            }

            uint32_t material = 0;
            if (str_length(value) > 8 && value[8] == ':') {
                material = str_compare(value + 8, ":metal") == 0 ? VOX_CATALOG_METAL
                    : str_compare(value + 8, ":matte") == 0 ? VOX_CATALOG_MATTE : 0;
                if (!material) {
                    return "Unknown material in " VOX_COLORS_FILE " (metal, matte)";
                }
                value[8] = '\0';
            }

            bool is_color = str_length(value) == 8 && value[0] == '0' && value[1] == 'x';
            for (int32_t i = 2; i < 8 && is_color; ++i) {
                const char c = value[i];
                is_color = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            }
            if (!is_color) {
                return "Invalid color in " VOX_COLORS_FILE;
            }
            array_vector_insert(&colors, VoxPresetColor { section, (uint32_t) strtoul(value, NULL, 16) | material });
            ++preset.color_count;
        }
        if (!preset.color_count) {
            return "Expected: <name> <vox file> <section> <0xRRGGBB> [...] in " VOX_COLORS_FILE;
        }
        array_vector_insert(presets, preset);
    }

    return NULL;
}

/**
 * Converts a vox file
 *
 * @param BufferMemory*         memory      Memory, contains the text
 * @param const char*           path        vox file
 * @param ArrayVector<char>*    text        Output: modeltxt (NULL = only the info is needed)
 * @param VoxModelInfo*         info        Output
 * @param const VoxPreset*      preset      Different section colors (NULL = none)
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_file_convert(
    BufferMemory* memory, const char* path, ArrayVector<char>* text, VoxModelInfo* info, const VoxPreset* preset = NULL
)
{
    FileBody content = {};
    if (!vox_file_read(memory, path, &content)) {
        return "Couldn't read the file";
    }

    VoxSettings settings;
    const char* error = vox_settings_read(memory, path, &settings);
    if (error) {
        return error;
    }

    VoxGrid grid;
    memset(grid.palette, 0, sizeof(grid.palette));
    error = vox_parse(memory, content.content, content.size, &grid);
    if (error) {
        return error;
    }

    // Name of the model in its file: only a-z, 0-9 + _
    const char* const file_name = vox_path_name(path);
    const char* const ending = vox_path_ending(path);
    char name[PATH_MAX_LENGTH];
    vox_identifier(name, file_name, (size_t) (ending - file_name), false);

    // Optional: model statements that MagicaVoxel can't store (memory, emitters)
    char extra_path[PATH_MAX_LENGTH];
    const int32_t extra_length = snprintf(extra_path, sizeof(extra_path), "%.*s" VOX_EXTRA_EXTENSION, (int) (ending - path), path);
    FileBody extra_file = {};
    const char* extra = "";
    if (extra_length < (int32_t) sizeof(extra_path) && vox_file_read(memory, extra_path, &extra_file)) {
        extra = (const char *) extra_file.content;
        char* out = (char *) extra_file.content;
        for (const char* in = extra; *in; ++in) {
            if (*in != '\r') {
                *out++ = *in;
            }
        }
        *out = '\0';
    }

    return vox_model_create(memory, grid, settings, name, extra, preset, text, info);
}

// Catalog
////////////////////////////////////////

// "pine_snowy" -> "Pine Snowy", returns the length
static
int32_t vox_title(char* out, const char* name, int32_t length)
{
    bool is_start = true;
    for (int32_t i = 0; i < length; ++i) {
        const char c = name[i] == '_' ? ' ' : name[i];
        out[i] = is_start && c >= 'a' && c <= 'z' ? (char) (c - 32) : c;
        is_start = c == ' ';
    }
    out[length] = '\0';

    return length;
}

// "GameAssets/oak-01.vox" -> "OAK_01_VOX", same rules as enum_name_from_path()
static
const char* vox_enum_name(BufferMemory* memory, const char* path)
{
    const char* name = vox_path_name(path);
    #if _WIN32
        const char* const separator = str_right(name, '\\');
        name = separator ? separator + 1 : name;
    #endif
    const size_t length = str_length(name);
    vox_memory_commit(memory, length + 1);

    return vox_identifier((char *) memory_get(memory, length + 1), name, length, true);
}

// First object id of the vox files, the smaller ones belong to the objects that are defined in the code of the editor
#define VOX_CATALOG_ID_FIRST 256

// The object ids are stored as uint16
#define VOX_CATALOG_ID_MAX 65534

// Max. text of an object/type without its names
#define VOX_CATALOG_LINE_MAX 1024

struct VoxCatalogObject {
    // Relative to the vox directory, a variation of colors.cfg: file with the same directory + the name of the variation
    const char* file;
    const char* enum_name;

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
    const char* directory;
    const char* name;
    const char* category;

    // Id of the first variation with a model, 0 = none
    int32_t first;
};

/**
 * Reads the objects of an existing catalog, the ids are hard coded in it
 *
 * @param BufferMemory*                     memory  Memory
 * @param char*                             content Header of the catalog, its lines are changed
 * @param ArrayVector<VoxCatalogObject>*    objects Output: index = id - VOX_CATALOG_ID_FIRST
 *
 * @return const char* NULL or the error message
 */
static
const char* vox_catalog_read(BufferMemory* memory, char* content, ArrayVector<VoxCatalogObject>* objects)
{
    while (*content) {
        char* const line = content;
        content = vox_line_end(content);
        vox_line_trim(line);

        // End of the id table, the lines of the other tables (EDITOR_OBJECT_PRESETS) also start with an id
        if (objects->count && str_compare(line, "};") == 0) {
            break;
        }

        // "    { 256, AA_ID_..., ... }, // camp/tent/camp_tent_01.vox"
        int id = 0;
        char* comment = NULL;
        for (char* found = str_find(line, " // "); found; found = str_find(found + 1, " // ")) {
            comment = found + 4;
        }
        if (sscanf(line, "    { %d,", &id) != 1 || !comment) {
            continue;
        }

        if (id != VOX_CATALOG_ID_FIRST + objects->count) {
            return "The ids of the catalog have to be consecutive, removed objects must keep their line";
        }

        // Variation: "camp/tent/camp_tent_02 = camp_tent_01"
        VoxCatalogObject object = {};
        object.base = -1;
        object.file = comment;
        const char* const equal = str_find(comment, " = ");
        if (equal) {
            const size_t length = (size_t) (equal - comment);
            vox_memory_commit(memory, length + sizeof(".vox"));
            char* const file = (char *) memory_get(memory, length + sizeof(".vox"));
            memcpy(file, comment, length);
            memcpy(file + length, ".vox", sizeof(".vox"));
            object.file = file;
        }
        object.enum_name = vox_enum_name(memory, object.file);
        array_vector_insert(objects, object);
    }

    return NULL;
}

struct VoxCatalogWork {
    const char* root;
    VoxCatalogObject* objects;
};

static
void vox_catalog_work(void* arg, int32_t index, BufferMemory* memory)
{
    const VoxCatalogWork* const work = (const VoxCatalogWork *) arg;
    VoxCatalogObject* const object = &work->objects[index];
    if (!object->exists) {
        return;
    }

    char path[PATH_MAX_LENGTH];
    const char* const file = object->base < 0 ? object->file : work->objects[object->base].file;
    if (snprintf(path, sizeof(path), "%s/%s", work->root, file) >= (int) sizeof(path)) {
        object->message = "The path is too long";
        return;
    }
    object->message = vox_file_convert(memory, path, NULL, &object->info, object->base < 0 ? NULL : &object->preset);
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
 * @param BufferMemory* memory  Memory
 * @param const char* toc       Table of contents (.cfg) of the archive
 * @param const char* directory Directory with the vox files as it is written in the table of contents (./ = relative to it)
 * @param const char* header    Catalog: C header, a second one with the ending "Entries.h" contains one entry per type
 *
 * @return int32_t EXIT_SUCCESS or EXIT_FAILURE
 */
static
int32_t vox_command_catalog(BufferMemory* memory, const char* toc, const char* directory, const char* header)
{
    char toc_path[PATH_MAX_LENGTH];
    vox_path(toc_path, toc);
    FileBody content = {};
    if (!vox_file_read(memory, toc_path, &content)) {
        fprintf(stderr, "Couldn't read %s\n", toc);

        return EXIT_FAILURE;
    }

    char root[PATH_MAX_LENGTH];
    const int32_t toc_parent = vox_path_parent(toc_path);
    if (path_is_absolute(directory) || !toc_parent) {
        vox_path(root, directory);
    } else if (snprintf(root, sizeof(root), "%.*s/%s", (int) toc_parent, toc_path, directory) >= (int) sizeof(root)) {
        fprintf(stderr, "The path is too long: %s\n", directory);

        return EXIT_FAILURE;
    }
    ArrayVector<VoxName> files;
    if (!vox_files_find(memory, root, &files)) {
        fprintf(stderr, "Couldn't read the directory %s\n", directory);

        return EXIT_FAILURE;
    }

    // Table of contents: only the lines of the directory are changed, other vox files are normal assets of the archive
    const int32_t directory_length = (int32_t) str_length(directory);
    const int32_t toc_lines = (int32_t) str_count((const char *) content.content, "\n") + 1;
    size_t files_length = 0;
    for (int32_t i = 0; i < files.count; ++i) {
        files_length += str_length(files.elements[i].text) + (size_t) directory_length + 2;
    }
    vox_memory_commit(memory, content.size + files_length + 8 + 2 * (size_t) toc_lines * sizeof(VoxName));
    ArrayVector<char> toc_content;
    array_vector_init(&toc_content, memory, (int32) (content.size + files_length) + 8);
    toc_content.elements[0] = '\0';

    // Vox files that belong to the directory + the other ones
    ArrayVector<VoxName> listed;
    ArrayVector<VoxName> others;
    array_vector_init(&listed, memory, toc_lines);
    array_vector_init(&others, memory, toc_lines);
    char* next = (char *) content.content;
    while (*next) {
        char* const line = next;
        next = vox_line_end(next);
        vox_line_trim(line);

        if (str_length(line) > 4 && str_ends_with(line, ".vox")) {
            if (str_compare(line, directory, (size_t) directory_length) == 0 && line[directory_length] == '/') {
                const char* const file = line + directory_length + 1;
                if (!vox_names_find(&files, file)) {
                    continue;
                }
                array_vector_insert(&listed, VoxName { file, listed.count });
            } else {
                array_vector_insert(&others, VoxName { line, others.count });
            }
        }
        vox_append(&toc_content, "%s\n", line);
    }
    vox_names_sort(&listed);
    for (int32_t i = 0; i < files.count; ++i) {
        if (!vox_names_find(&listed, files.elements[i].text)) {
            vox_append(&toc_content, "%s/%s\n", directory, files.elements[i].text);
        }
    }

    // Variations with other colors, one list per directory. index = first file of the directory
    struct PresetList {
        int32_t parent_length;
        int32_t file;
        ArrayVector<VoxPreset> presets;
    };
    vox_memory_commit(memory, (size_t) (files.count + 1) * sizeof(PresetList));
    ArrayVector<PresetList> lists;
    array_vector_init(&lists, memory, files.count + 1);
    int32_t variation_max = 0;
    for (int32_t i = 0; i < files.count; ++i) {
        const char* const file = files.elements[i].text;
        PresetList list = { vox_path_parent(file), i, {} };
        if (lists.count) {
            const PresetList& last = lists.elements[lists.count - 1];
            if (last.parent_length == list.parent_length
                && memcmp(files.elements[last.file].text, file, (size_t) list.parent_length) == 0
            ) {
                continue;
            }
        }

        char path[PATH_MAX_LENGTH];
        const int32_t length = snprintf(
            path, sizeof(path), "%s/%.*s%s" VOX_COLORS_FILE,
            root, (int) list.parent_length, file, list.parent_length ? "/" : ""
        );
        const char* const message = length >= (int32_t) sizeof(path)
            ? "The path is too long"
            : vox_presets_read(memory, path, &list.presets);
        if (message) {
            fprintf(stderr, "%.*s: %s\n", (int) list.parent_length, file, message);

            return EXIT_FAILURE;
        }
        variation_max += list.presets.count;
        array_vector_insert(&lists, list);
    }

    struct Variation {
        const char* file;
        const VoxPreset* preset;

        // Index of the vox file
        int32_t model;
    };
    vox_memory_commit(memory, (size_t) (variation_max + 1) * sizeof(Variation));
    ArrayVector<Variation> variations;
    array_vector_init(&variations, memory, variation_max + 1);
    for (int32_t i = 0; i < lists.count; ++i) {
        const PresetList& list = lists.elements[i];
        for (int32_t k = 0; k < list.presets.count; ++k) {
            const VoxPreset& preset = list.presets.elements[k];
            const char* const parent = files.elements[list.file].text;
            const char* const separator = list.parent_length ? "/" : "";
            char path[PATH_MAX_LENGTH];
            snprintf(path, sizeof(path), "%.*s%s%s.vox", (int) list.parent_length, parent, separator, preset.model);
            const VoxName* const model = vox_names_find(&files, path);
            if (!model) {
                fprintf(stderr, "%s: %s doesn't exist (" VOX_COLORS_FILE ")\n", preset.name, path);

                return EXIT_FAILURE;
            }

            snprintf(path, sizeof(path), "%.*s%s%s.vox", (int) list.parent_length, parent, separator, preset.name);
            array_vector_insert(
                &variations, Variation { vox_text_copy(memory, path, str_length(path)), &preset, model->index }
            );
        }
    }

    // Two files with the same name would have the same asset id name + the same object id
    const int32_t name_count = files.count + variations.count + others.count;
    vox_memory_commit(memory, (size_t) (name_count + 1) * sizeof(VoxName));
    ArrayVector<VoxName> names;
    array_vector_init(&names, memory, name_count + 1);
    for (int32_t i = 0; i < files.count; ++i) {
        array_vector_insert(&names, VoxName { vox_enum_name(memory, files.elements[i].text), i });
    }
    for (int32_t i = 0; i < variations.count; ++i) {
        array_vector_insert(&names, VoxName { vox_enum_name(memory, variations.elements[i].file), files.count + i });
    }
    for (int32_t i = 0; i < others.count; ++i) {
        array_vector_insert(&names, VoxName { vox_enum_name(memory, others.elements[i].text), files.count + variations.count + i });
    }
    vox_names_sort(&names);
    for (int32_t i = 1; i < names.count; ++i) {
        if (str_compare(names.elements[i - 1].text, names.elements[i].text) == 0) {
            fprintf(stderr, "Several vox files or color variations have the name %s\n", names.elements[i].text);

            return EXIT_FAILURE;
        }
    }

    // Existing objects + the new ones
    char header_path[PATH_MAX_LENGTH];
    vox_path(header_path, header);
    FileBody previous = {};
    const bool has_header = vox_file_read(memory, header_path, &previous);
    const int32_t object_max = files.count + variations.count
        + (has_header ? (int32_t) str_count((const char *) previous.content, "\n") + 1 : 0);
    vox_memory_commit(memory, (size_t) (object_max + 1) * (sizeof(VoxCatalogObject) + sizeof(VoxName) + sizeof(VoxCatalogType)));
    ArrayVector<VoxCatalogObject> objects;
    array_vector_init(&objects, memory, object_max + 1);
    ArrayVector<VoxName> known;
    array_vector_init(&known, memory, object_max + 1);
    ArrayVector<VoxCatalogType> types;
    array_vector_init(&types, memory, object_max + 1);
    if (has_header) {
        const char* const message = vox_catalog_read(memory, (char *) previous.content, &objects);
        if (message) {
            fprintf(stderr, "%s: %s\n", header, message);

            return EXIT_FAILURE;
        }
    }
    for (int32_t i = 0; i < objects.count; ++i) {
        array_vector_insert(&known, VoxName { objects.elements[i].enum_name, i });
    }
    vox_names_sort(&known);

    // The names of the files + variations are unique -> a new one can't be the same as another new one
    int32_t added = 0;
    const auto object_get = [&](const char* file) {
        const char* const name = vox_enum_name(memory, file);
        const VoxName* const existing = vox_names_find(&known, name);
        const int32_t index = existing ? existing->index : objects.count;
        if (!existing) {
            VoxCatalogObject object = {};
            object.enum_name = name;
            object.base = -1;
            array_vector_insert(&objects, object);
            ++added;
        }
        objects.elements[index].file = file;
        objects.elements[index].exists = true;

        return index;
    };

    // The index of a file is replaced by the one of its object
    for (int32_t i = 0; i < files.count; ++i) {
        files.elements[i].index = object_get(files.elements[i].text);
    }
    for (int32_t i = 0; i < variations.count; ++i) {
        const Variation& variation = variations.elements[i];
        VoxCatalogObject* const object = &objects.elements[object_get(variation.file)];
        object->preset = *variation.preset;
        object->base = files.elements[variation.model].index;
    }
    if (VOX_CATALOG_ID_FIRST + (int64_t) objects.count > VOX_CATALOG_ID_MAX) {
        fprintf(stderr, "Too many vox files, the last object id is %d\n", VOX_CATALOG_ID_MAX);

        return EXIT_FAILURE;
    }

    // The conversion is by far the slowest part
    VoxCatalogWork work = { root, objects.elements };
    vox_parallel(objects.count, vox_catalog_work, &work);

    size_t text_length = VOX_CATALOG_LINE_MAX;
    for (int32_t i = 0; i < objects.count; ++i) {
        const VoxCatalogObject& object = objects.elements[i];
        text_length += VOX_CATALOG_LINE_MAX + 2 * str_length(object.file) + 2 * str_length(object.enum_name)
            + (object.base < 0 ? 0 : str_length(object.preset.model));
    }
    vox_memory_commit(memory, text_length * 2);
    ArrayVector<char> table;
    ArrayVector<char> presets;
    array_vector_init(&table, memory, (int32) text_length);
    array_vector_init(&presets, memory, (int32) text_length);
    table.elements[0] = '\0';
    presets.elements[0] = '\0';
    int32_t preset_count = 0;
    int32_t missing = 0;
    int64_t vertices = 0;
    for (int32_t i = 0; i < objects.count; ++i) {
        VoxCatalogObject& object = objects.elements[i];
        const int32_t id = VOX_CATALOG_ID_FIRST + i;
        if (object.message) {
            fprintf(stderr, "%s: %s\n", object.file, object.message);

            return EXIT_FAILURE;
        }
        if (!object.exists) {
            fprintf(stderr, "WARNING: %s doesn't exist anymore, objects with the id %d are invisible\n", object.file, id);
            ++missing;
        }
        vertices += object.base < 0 ? object.info.vertex_count : 0;

        const int32_t parent_length = vox_path_parent(object.file);
        int32_t type = 0;
        while (type < types.count
            && ((int32_t) str_length(types.elements[type].directory) != parent_length
                || memcmp(types.elements[type].directory, object.file, (size_t) parent_length) != 0)
        ) {
            ++type;
        }
        if (type == types.count) {
            const char* const key = vox_text_copy(memory, object.file, (size_t) parent_length);
            char path[PATH_MAX_LENGTH];
            VoxSettings settings;
            const char* const message = snprintf(path, sizeof(path), "%s/%s", root, object.file) >= (int) sizeof(path)
                ? "The path is too long"
                : vox_settings_read(memory, path, &settings);
            if (message) {
                fprintf(stderr, "%s: %s\n", object.file, message);

                return EXIT_FAILURE;
            }

            // Name: directory + the one above it, the first directory is the category
            const char* name = settings.name;
            if (!*name) {
                const char* const last = vox_path_name(key);
                char title[PATH_MAX_LENGTH * 2];
                int32_t length = *key
                    ? vox_title(title, last, (int32_t) str_length(last))
                    : vox_title(title, "object", sizeof("object") - 1);
                const int32_t group_end = vox_path_parent(key);
                int32_t group_start = group_end;
                while (group_start && key[group_start - 1] != '/') {
                    --group_start;
                }
                if (*settings.group && str_compare(settings.group, "-") != 0) {
                    length += snprintf(title + length, sizeof(title) - (size_t) length, " %s", settings.group);
                    length = oms_min(length, (int32_t) sizeof(title) - 1);
                } else if (!*settings.group && group_start) {
                    // More than two directories
                    title[length++] = ' ';
                    length += vox_title(title + length, key + group_start, group_end - group_start);
                }
                name = vox_text_copy(memory, title, (size_t) length);
            }

            const char* const category_end = str_find(key, '/');
            char* const category = *key
                ? vox_text_copy(memory, key, category_end ? (size_t) (category_end - key) : str_length(key))
                : vox_text_copy(memory, "OBJECT", sizeof("OBJECT") - 1);
            str_toupper(category);
            array_vector_insert(&types, VoxCatalogType { key, name, category, 0 });
        }
        object.type = type;

        // The entry of a type needs a model
        if (object.exists && object.base < 0 && !types.elements[type].first) {
            types.elements[type].first = id;
        }

        const VoxModelInfo& info = object.info;
        char preset_index[16] = "";
        if (object.base >= 0) {
            snprintf(preset_index, sizeof(preset_index), ", %d", ++preset_count);
        }
        vox_append(
            &table,
            "    { %d, %s%s, %d, %d, 0x%06X, 0x%06X, { { %.6ff, %.6ff, %.6ff }, { %.6ff, %.6ff, %.6ff } }%s }, // ",
            id, object.exists ? "AA_ID_" : "",
            !object.exists ? "0" : object.base < 0 ? object.enum_name : objects.elements[object.base].enum_name,
            object.type, info.has_emitter ? 1 : 0, info.color, info.color2,
            info.bounds_min[0], info.bounds_min[1], info.bounds_min[2],
            info.bounds_max[0], info.bounds_max[1], info.bounds_max[2],
            preset_index
        );
        if (object.base < 0) {
            vox_append(&table, "%s\n", object.file);
            continue;
        }

        const int file_length = (int) str_length(object.file) - 4;
        vox_append(&table, "%.*s = %s\n", file_length, object.file, object.preset.model);
        vox_append(&presets, "    { %d, { ", VOX_CATALOG_ID_FIRST + object.base);
        for (int32_t k = 0; k < info.light_count; ++k) {
            vox_append(&presets, "%s0x%06X", k ? ", " : "", info.light_colors[k]);
        }
        vox_append(&presets, info.light_count ? " }, { " : "}, { ");
        int32_t last = VOX_SECTIONS_MAX - 1;
        while (last > 0 && info.section_colors[last] == 0xFFFFFFFF) {
            --last;
        }
        for (int32_t k = 0; k <= last; ++k) {
            const uint32_t color = info.section_colors[k];
            vox_append(&presets, "%s0x%X", k ? ", " : "", color == 0xFFFFFFFF ? 0 : color | VOX_CATALOG_COLOR_SET);
        }
        vox_append(&presets, " } }, // %.*s\n", file_length, object.file);
    }

    const char* const license =
        " *\n"
        " * @copyright Jingga\n"
        " * @license   OMS License 2.0\n"
        " * @link      https://jingga.app\n"
        " */\n";
    const char* const header_name = vox_path_name(header_path);
    const int32_t header_name_length = (int32_t) (vox_path_ending(header_path) - header_name);
    char guard[PATH_MAX_LENGTH];
    snprintf(guard, sizeof(guard), "%.*s", (int) header_name_length, header_name);
    str_toupper(guard);

    size_t types_length = 4096 + 4 * str_length(guard);
    for (int32_t i = 0; i < types.count; ++i) {
        types_length += VOX_CATALOG_LINE_MAX + str_length(types.elements[i].name) + str_length(types.elements[i].category);
    }
    const size_t out_length = types_length + (size_t) table.count + (size_t) presets.count;
    vox_memory_commit(memory, out_length + types_length);
    ArrayVector<char> out;
    ArrayVector<char> entries;
    array_vector_init(&out, memory, (int32) out_length);
    array_vector_init(&entries, memory, (int32) types_length);
    vox_append(
        &out,
        "/**\n"
        " * Object ids of the vox files, updated by archive_builder -catalog\n"
        " *\n"
        " * The hard coded ids are stored in the maps: never change, sort or remove a line. New files are added at the end,\n"
        " * a file is identified by its name (the directory may change), a removed file keeps its line without an asset.\n"
        " * The variations of colors.cfg have the asset of their vox file + an entry in EDITOR_OBJECT_PRESETS.\n"
        "%s#pragma once\n#ifndef TOS_%s_H\n#define TOS_%s_H\n\n",
        license, guard, guard
    );
    vox_append(&out, "#define EDITOR_OBJECT_ASSET_ID_FIRST %d\n", VOX_CATALOG_ID_FIRST);
    vox_append(&out, "#define EDITOR_OBJECT_ASSET_COUNT %d\n", objects.count);
    vox_append(&out, "#define EDITOR_OBJECT_ASSET_TYPE_COUNT %d\n", types.count);
    vox_append(&out, "#define EDITOR_OBJECT_PRESET_COUNT %d\n\n", preset_count);
    vox_append(&out, "// id, asset, type, has emitters, colors, bounds [m], index in the presets + 1\n");
    vox_append(&out, "static const EditorObjectAsset EDITOR_OBJECT_ASSETS[EDITOR_OBJECT_ASSET_COUNT] = {\n%s};\n\n", table.elements);
    vox_append(&out, "// id of the vox file, colors of its lights, colors of its sections (not persistent)\n");
    vox_append(
        &out, "static const EditorObjectPreset EDITOR_OBJECT_PRESETS[EDITOR_OBJECT_PRESET_COUNT + 1] = {\n%s};\n\n",
        presets.elements
    );
    vox_append(&out, "// name, category (not persistent)\n");
    vox_append(&out, "static const EditorObjectAssetType EDITOR_OBJECT_ASSET_TYPES[EDITOR_OBJECT_ASSET_TYPE_COUNT] = {\n");
    vox_append(
        &entries,
        "/**\n * Created by archive_builder -catalog, don't edit it\n%s"
        "// One inventory entry per type: object id of its first variation, category\n\n",
        license
    );
    for (int32_t i = 0; i < types.count; ++i) {
        const VoxCatalogType& type = types.elements[i];
        vox_append(&out, "    { \"%s\", EDITOR_OBJECT_ASSET_CATEGORY_%s },\n", type.name, type.category);
        if (type.first) {
            vox_append(
                &entries, "EDITOR_OBJECT_ASSET_ENTRY(%d, EDITOR_OBJECT_ASSET_CATEGORY_%s)\n", type.first, type.category
            );
        }
    }
    vox_append(&out, "};\n\n#endif\n");

    char entries_path[PATH_MAX_LENGTH];
    const int32_t entries_length = snprintf(
        entries_path, sizeof(entries_path), "%.*sEntries.h", (int) (vox_path_ending(header_path) - header_path), header_path
    );
    if (entries_length >= (int32_t) sizeof(entries_path)
        || !vox_file_write(memory, header_path, out)
        || !vox_file_write(memory, entries_path, entries)
        || !vox_file_write(memory, toc_path, toc_content)
    ) {
        fprintf(stderr, "Couldn't write %s\n", header);

        return EXIT_FAILURE;
    }

    printf(
        "%d objects of %d types (%d color variations), %d new, %d missing, %.1f vertices per model\n",
        objects.count, types.count, preset_count, added, missing,
        files.count ? (double) vertices / (double) files.count : 0.0
    );

    return EXIT_SUCCESS;
}

#endif
