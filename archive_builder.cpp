#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OPENGL 1

#ifdef DEBUG
    #undef DEBUG
#endif

#define DEBUG 0

#include "../cOMS/system/FileUtils.cpp"
#include "../cOMS/system/Console.h"
#include "../cOMS/ui/UITheme.cpp"
#include "../cOMS/utils/StringUtils.h"
#include "../cOMS/asset/AssetArchive.h"
#include "../cOMS/asset/AssetArchive.cpp"
#include "../cOMS/audio/Audio.cpp"
#include "../cOMS/audio/Qoa.h"
#include "../cOMS/audio/SoundSetParser.h"
#include "../cOMS/video/Ivf.h"
#include "../cOMS/image/Image.cpp"
#include "../cOMS/image/Qoi.h"
#include "../cOMS/object/Mesh.cpp"
#include "../cOMS/object/ModelParser.h"
#include "../cOMS/object/TextureAtlas.cpp"
#include "../cOMS/localization/Language.cpp"
// Shader optimization without the gpu api headers (d3d12/opengl) -> builds on every platform
#include "../cOMS/gpuapi/ShaderOptimize.h"

#define STB_IMAGE_IMPLEMENTATION
#include "third_party/stb/stb_image.h"

#include "VoxModel.h"

// Archive mode (command line -d / -r, default debug)
//      debug       debug archives: text assets keep their debug blocks
//      release     release archives: the debug blocks are removed
static bool _archive_release = false;

// Max. assets of an archive + max. length of an id name incl. \0
#define ARCHIVE_ASSETS_MAX 10000
#define ARCHIVE_ID_NAME_LENGTH 64

// Debug blocks in text assets (shaders):
//      // @debug_begin
//      ... code that only exists in debug archives (e.g. debug colors) ...
//      // @debug_end
// The markers must be on their own lines, blocks can't be nested

enum AssetDebugMarker : byte {
    ASSET_DEBUG_MARKER_NONE,
    ASSET_DEBUG_MARKER_BEGIN,
    ASSET_DEBUG_MARKER_END,
};

/**
 * Checks if a line is a debug block marker ("// @debug_begin" or "// @debug_end", whitespace allowed)
 *
 * @param const char* line Line start
 * @param const char* end Line end (exclusive)
 *
 * @return AssetDebugMarker
 */
static
AssetDebugMarker asset_debug_marker(const char* line, const char* end)
{
    while (line < end && (*line == ' ' || *line == '\t')) {
        ++line;
    }

    if (end - line < 2 || line[0] != '/' || line[1] != '/') {
        return ASSET_DEBUG_MARKER_NONE;
    }

    line += 2;
    while (line < end && (*line == ' ' || *line == '\t')) {
        ++line;
    }

    // Trailing whitespace (incl. \r of windows line endings)
    while (end > line && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
        --end;
    }

    const size_t length = (size_t) (end - line);
    if (length == sizeof("@debug_begin") - 1 && memcmp(line, "@debug_begin", length) == 0) {
        return ASSET_DEBUG_MARKER_BEGIN;
    }

    if (length == sizeof("@debug_end") - 1 && memcmp(line, "@debug_end", length) == 0) {
        return ASSET_DEBUG_MARKER_END;
    }

    return ASSET_DEBUG_MARKER_NONE;
}

/**
 * Handles the debug blocks of a text asset
 *      debug archive:   the text is copied unchanged (the markers are comments)
 *      release archive: the lines of the debug blocks incl. the markers become empty lines
 *                       (the line numbers stay the same -> compile errors point to the right line)
 *
 * @param const char* input Text (null terminated)
 * @param char* output Output (at least strlen(input) + 1 bytes)
 * @param bool release Remove the debug blocks
 * @param const char* path File path (error messages)
 *
 * @return int32 Output length, -1 = invalid markers (error printed)
 */
static
int32 asset_debug_blocks(const char* input, char* output, bool release, const char* path)
{
    const char* pos = input;
    char* out = output;

    int32 line_number = 0;
    int32 begin_line = 0;
    bool in_block = false;

    while (*pos) {
        const char* line_end = pos;
        while (*line_end && *line_end != '\n') {
            ++line_end;
        }

        ++line_number;

        const AssetDebugMarker marker = asset_debug_marker(pos, line_end);
        if (marker == ASSET_DEBUG_MARKER_BEGIN) {
            if (in_block) {
                eprintf_fast("%s:%d: @debug_begin inside of the debug block of line %d (blocks can't be nested)\n", path, line_number, begin_line);

                return -1;
            }

            in_block = true;
            begin_line = line_number;
        } else if (marker == ASSET_DEBUG_MARKER_END) {
            if (!in_block) {
                eprintf_fast("%s:%d: @debug_end without @debug_begin\n", path, line_number);

                return -1;
            }

            in_block = false;
        }

        // Removed lines keep their line break
        if (!release || (!in_block && marker == ASSET_DEBUG_MARKER_NONE)) {
            memcpy(out, pos, (size_t) (line_end - pos));
            out += line_end - pos;
        }

        if (*line_end == '\n') {
            *out++ = '\n';
            pos = line_end + 1;
        } else {
            pos = line_end;
        }
    }

    if (in_block) {
        eprintf_fast("%s:%d: @debug_begin without @debug_end\n", path, begin_line);

        return -1;
    }

    *out = '\0';

    return (int32) (out - output);
}

void enum_name_from_path(const char* path, char* enum_name) {
    // Extract the last directory and file name
    const char* last_dir = str_right(path, '/');
    if (!last_dir) {
        last_dir = str_right(path, '\\');
    }

    if (!last_dir) {
        // Skip if no '/' is found
        return;
    }

    const char* file_name = last_dir + 1;
    str_copy(enum_name, file_name);

    // Remove file extension
    char* dot = str_right(enum_name, '.');
    if (dot != NULL) {
        *dot = '_';
    }

    // If the file contains multiple . as file extension we ignore the last one
    // The reason for this is that we sometimes need platform/api specific file names
    // but in our enum we need the same name between all enums (e.g. compiled vulkan shaders)
    char* dot2 = str_right(enum_name, '.');
    if (dot2 != NULL && enum_name < dot2) {
        *dot2 = '_';
        *dot = '\0';
    }

    // Transform to enum format
    for (int32 c = 0; enum_name[c] != '\0'; ++c) {
        if (isalnum(enum_name[c])) {
            enum_name[c] = (char) toupper(file_name[c]);
        } else {
            enum_name[c] = '_';
        }
    }
};

void build_enum(RingMemory* memory_volatile, const char* enum_char, int32 asset_count, char* output_path, int32 toc_id)
{
    char* last_dir = str_right(output_path, '/');
    if (!last_dir) {
        last_dir = str_right(output_path, '\\');
    }

    ++last_dir;

    char output_name[64];
    char namespace_name[64];

    str_copy(output_name, last_dir);
    output_name[0] = (char) toupper(*output_name);

    last_dir = output_name;
    while(*last_dir) {
        if (*last_dir == '.') {
            *last_dir = '\0';
            break;
        }

        ++last_dir;
    }

    str_copy(namespace_name, output_name);
    str_toupper(namespace_name);

    byte* enum_file_data = memory_get(memory_volatile, 1 * MEGABYTE, sizeof(size_t));

    sprintf_fast((char *) enum_file_data,
        "/**\n"
        " * Jingga\n"
        " *\n"
        " * @copyright Jingga\n"
        " * @license    License 2.0\n"
        " * @version   1.0.0\n"
        " * @link      https://jingga.app\n"
        " */\n"
        "#ifndef TOS_ASSET_ARCHIVE_IDS_%s\n"
        "#define TOS_ASSET_ARCHIVE_IDS_%s\n"
        "\n"
        "enum AssetArchiveIds%s : int32 {\n",
        namespace_name,
        namespace_name,
        output_name
    );

    char* enum_file_data_temp = (char *) enum_file_data + str_length((char *) enum_file_data);
    for (int32 i = 0; i < asset_count; ++i) {
        // Add the entry to the enum file content
        enum_file_data_temp += sprintf_fast(
            enum_file_data_temp,
            "    AA_ID_%s = %d | (%d << 24),\n",
            &enum_char[ARCHIVE_ID_NAME_LENGTH * i], i, toc_id
        );
    }

    sprintf_fast(enum_file_data_temp,
        "};\n\n"
        "#endif\n"
    );

    FileBody enum_file = {};
    enum_file.content = enum_file_data;
    enum_file.size = str_length((char *) enum_file_data);

    char* dot = str_right(output_path, '.');
    if (dot != NULL) {
        ++dot;
        *dot++ = 'h';
        *dot = '\0';
    }

    file_write(output_path, &enum_file);
}

// Absolute paths of the assets in the archive (PATH_MAX_LENGTH per asset)
static char* _asset_paths = NULL;

// Archive data of a model
struct ModelData {
    // lz4 compressed if it is smaller than uncompressed
    byte* data;
    uint32 size;
    uint32 uncompressed;

    // NULL = ok
    const char* error;
};

// Vox files of the table of contents + other models
static BufferMemory _vox_memory;

// The vox files of the table of contents, converted in advance by several threads. Names = sorted absolute paths
static ArrayVector<VoxName> _vox_model_names;
static ModelData* _vox_models = NULL;

/**
 * Creates the archive data of a model
 *
 * @param BufferMemory* memory  Memory, contains the data
 * @param const char*   text    Model (*.modeltxt), NULL = couldn't be read
 * @param ModelData*    out     Archive data
 *
 * @return void
 */
void model_data_create(BufferMemory* memory, const char* text, ModelData* out)
{
    ModelFile model;
    ModelError error = {};
    bool ok = text && model_measure(text, &model, &error);
    if (ok) {
        const size_t model_size = (size_t) model_memory_size(&model);
        vox_memory_commit(memory, model_size + MODEL_MEMORY_ALIGNMENT);
        byte* const model_memory = memory_get(memory, model_size, MODEL_MEMORY_ALIGNMENT);
        memset(model_memory, 0, model_size);
        ok = model_parse(text, &model, model_memory, &error);
    }

    if (!ok) {
        char* const message = (char *) memory_get(memory, 512);
        snprintf(message, 512, "%d %s", (int) error.line, error.message ? error.message : "Couldn't read the file");
        out->error = message;
        return;
    }

    const size_t size = (size_t) model_data_size(&model);
    const size_t bound = lz4_encode_bound(size);
    vox_memory_commit(memory, size + bound + LZ4_FAST_HASH_SIZE * sizeof(uint32));
    byte* const binary = memory_get(memory, size);
    memset(binary, 0, size);
    out->uncompressed = (uint32) model_to_data(&model, binary);

    byte* const compressed = memory_get(memory, bound);
    uint32* const table = (uint32 *) memory_get(memory, LZ4_FAST_HASH_SIZE * sizeof(uint32));
    memset(table, 0, LZ4_FAST_HASH_SIZE * sizeof(uint32));
    const uint32 compressed_size = lz4_encode_fast(binary, (uint32) size, compressed, (uint32) bound, table);

    // The runtime detects compressed models by their size
    const bool is_compressed = compressed_size && compressed_size < size;
    out->data = is_compressed ? compressed : binary;
    out->size = is_compressed ? compressed_size : (uint32) size;
}

/**
 * Converts a MagicaVoxel file into the archive data of a model
 *
 * @param BufferMemory* memory  Memory, contains the data
 * @param const char*   path    Absolute path
 * @param ModelData*    out     Archive data
 *
 * @return void
 */
void vox_model_data(BufferMemory* memory, const char* path, ModelData* out)
{
    char vox_file[PATH_MAX_LENGTH];
    vox_path(vox_file, path);
    ArrayVector<char> text;
    VoxModelInfo info;
    const char* const error = vox_file_convert(memory, vox_file, &text, &info);
    if (error) {
        const size_t length = str_length(error);
        vox_memory_commit(memory, length + 2);
        char* const message = (char *) memory_get(memory, length + 2);
        message[0] = ' ';
        memcpy(message + 1, error, length + 1);
        out->error = message;
        return;
    }

    model_data_create(memory, text.elements, out);
}

// The memory is reset before the next file -> the archive data is copied
static
void vox_model_work(void*, int32_t index, BufferMemory* memory)
{
    const char* const path = _vox_model_names.elements[index].text;
    ModelData* const out = &_vox_models[index];
    if (!file_exists(path)) {
        return;
    }

    ModelData model = {};
    vox_model_data(memory, path, &model);
    const size_t size = model.error ? str_length(model.error) + 1 : model.size;
    byte* const data = (byte *) malloc(size);
    if (!data) {
        fprintf(stderr, "Not enough memory\n");
        exit(EXIT_FAILURE);
    }
    memcpy(data, model.error ? (const byte *) model.error : model.data, size);
    *out = model;
    out->data = data;
    out->error = model.error ? (const char *) data : NULL;
}

/**
 * Converts all vox files of the table of contents
 *
 * @param const char* toc       Table of contents
 * @param const char* rel_path  Directory of the table of contents
 *
 * @return void
 */
void vox_models_prepare(const char* toc, const char* rel_path)
{
    // Max. number of files + length of their paths
    const int32 line_max = (int32) str_count(toc, "\n") + 1;
    vox_memory_commit(
        &_vox_memory,
        (size_t) line_max * (sizeof(VoxName) + sizeof(ModelData) + str_length(rel_path) + 16) + str_length(toc)
    );
    array_vector_init(&_vox_model_names, &_vox_memory, line_max);
    _vox_models = (ModelData *) memory_get(&_vox_memory, (size_t) line_max * sizeof(ModelData));
    memset(_vox_models, 0, (size_t) line_max * sizeof(ModelData));

    const char* pos = toc;
    while (*pos) {
        const char* const start = pos;
        const char* const end = str_find(start, '\n');
        size_t length = end ? (size_t) (end - start) : str_length(start);
        pos = end ? end + 1 : start + length;
        if (length && start[length - 1] == '\r') {
            --length;
        }
        if (length <= 4 || memcmp(start + length - 4, ".vox", 4) != 0) {
            continue;
        }

        // Same path as in build_asset()
        const bool is_relative = start[0] == '.';
        const size_t rel_length = is_relative ? str_length(rel_path) : 0;
        length -= is_relative ? 1 : 0;
        char* const path = (char *) memory_get(&_vox_memory, rel_length + length + 1);
        memcpy(path, rel_path, rel_length);
        memcpy(path + rel_length, start + (is_relative ? 1 : 0), length);
        path[rel_length + length] = '\0';
        array_vector_insert(&_vox_model_names, VoxName { path, _vox_model_names.count });
    }
    vox_names_sort(&_vox_model_names);

    vox_parallel(_vox_model_names.count, vox_model_work, NULL);
}

/**
 * Finds an asset of the archive
 *
 * @param const AssetArchiveHeader* header  Archive header
 * @param const char*               path    Absolute path as it was passed to build_asset()
 *
 * @return int32 Index of the asset, -1 = not part of the archive
 */
static
int32 asset_find(const AssetArchiveHeader* header, const char* path)
{
    for (uint32 i = 0; i < header->asset_count; ++i) {
        if (str_compare(&_asset_paths[(size_t) PATH_MAX_LENGTH * i], path) == 0) {
            return (int32) i;
        }
    }

    return -1;
}

void build_asset(
    RingMemory* memory_volatile,
    const char* rel_path,
    const char* input_path,
    byte** archive_body, const byte* body_start,
    char* enum_char,
    AssetArchiveHeader* header,
    int32 archive_id
) {
    char abs_input_path[PATH_MAX_LENGTH] = {};
    if (*input_path == '.') {
        memcpy(abs_input_path, rel_path, sizeof(abs_input_path));
        str_copy(abs_input_path + str_length(abs_input_path), input_path + 1);
    } else {
        str_copy(abs_input_path, input_path);
    }

    if (!file_exists(abs_input_path)) {
        printf_fast("\x1b[31mCouldn't find %s\x1b[0m\n", abs_input_path);
        return;
    }

    if (header->asset_count >= ARCHIVE_ASSETS_MAX) {
        printf_fast("\x1b[31mToo many assets, max. %d\x1b[0m\n", ARCHIVE_ASSETS_MAX);
        exit(EXIT_FAILURE);
    }

    const char* const file_name = str_right(abs_input_path, '/');
    if (file_name && str_length(file_name + 1) >= ARCHIVE_ID_NAME_LENGTH) {
        printf_fast("\x1b[31m%s: The file name is too long\x1b[0m\n", abs_input_path);
        exit(EXIT_FAILURE);
    }

    enum_name_from_path(abs_input_path, &enum_char[ARCHIVE_ID_NAME_LENGTH * header->asset_count]);

    str_copy(&_asset_paths[(size_t) PATH_MAX_LENGTH * header->asset_count], abs_input_path);

    // Get the file extension of the asset (we handle file types differently)
    const char* extension = str_right(abs_input_path, '.');

    byte* element_start = *archive_body;

    AssetArchiveElement* element = &header->asset_element[header->asset_count];
    element->type = ASSET_TYPE_GENERAL;
    element->start = (uint32) ((uintptr_t) *archive_body - (uintptr_t) body_start);

    ++header->asset_count;

    if (str_compare(extension, ".wav", sizeof("wav") - 1) == 0) {
        element->type = ASSET_TYPE_AUDIO;

        // Read file
        Audio audio;
        audio.data = memory_get(memory_volatile, file_size(abs_input_path) + sizeof(Audio), 4);
        audio_from_file(&audio, abs_input_path, memory_volatile);

        // Create output data
        element->uncompressed = audio_data_size(&audio);

        *archive_body += audio_header_to_data(&audio, *archive_body);
        *archive_body += qoa_encode(&audio, *archive_body);

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);
    } else if (str_compare(extension, ".ivf") == 0) {
        element->type = ASSET_TYPE_VIDEO;

        // Already compressed -> read directly into the archive
        FileBody file = {};
        file.content = *archive_body;
        file_read(abs_input_path, &file);

        IvfHeader video;
        if (file.size < IVF_HEADER_SIZE || !ivf_header_from_data(file.content, &video)) {
            printf_fast("\x1b[31m%s: No valid IVF file\x1b[0m\n", abs_input_path);
            exit(EXIT_FAILURE);
        }

        element->uncompressed = (uint32) file.size;
        element->length = (uint32) file.size;
        *archive_body += file.size;

        // Sound of the video: same name with the extension .wav
        char sound_path[PATH_MAX_LENGTH] = {};
        const size_t name_length = (size_t) (extension - abs_input_path);
        memcpy(sound_path, abs_input_path, name_length);
        memcpy(&sound_path[name_length], ".wav", sizeof(".wav"));

        if (file_exists(sound_path)) {
            element->dependency_count = 1;
            element->dependency_start = header->asset_dependency_count++;
            header->asset_dependencies[element->dependency_start] = ASSET_ID_FROM_ARCHIVE_AND_ASSET(
                header->asset_count,
                archive_id
            );

            build_asset(
                memory_volatile,
                rel_path,
                sound_path,
                archive_body, body_start,
                enum_char,
                header,
                archive_id
            );
        } else {
            printf_fast("%s: video without sound (no .wav file with the same name)\n", abs_input_path);
        }
    } else if (str_compare(extension, ".soundtxt", sizeof(".soundtxt") - 1) == 0) {
        element->type = ASSET_TYPE_SOUND_SET;

        // Read file (null terminated)
        FileBody file = {};
        file_read(abs_input_path, &file, memory_volatile);

        SoundSetSource source;
        SoundSetError error = {};
        if (!file.content || !sound_set_parse((const char *) file.content, &source, &error)) {
            printf_fast("\x1b[31m%s:%d %s\x1b[0m\n", abs_input_path, error.line, error.message ? error.message : "Couldn't read the file");
            exit(EXIT_FAILURE);
        }

        // The sounds are added behind the set, their ids are only known afterwards -> the set is written at the end
        byte* const set_start = *archive_body;
        *archive_body += SOUND_SET_HEADER_SIZE + source.set.count * SOUND_SET_ENTRY_SIZE;

        element->uncompressed = (uint32) (source.set.count * sizeof(SoundSetEntry));
        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);

        char sound_path[PATH_MAX_LENGTH] = {};
        build_base_path(abs_input_path, sound_path);
        const size_t base_length = str_length(sound_path);

        for (int32 i = 0; i < source.set.count; ++i) {
            if (base_length + 1 + source.path_lengths[i] >= sizeof(sound_path)) {
                printf_fast("\x1b[31m%s: The path of sound %d is too long\x1b[0m\n", abs_input_path, i + 1);
                exit(EXIT_FAILURE);
            }

            sound_path[base_length] = '/';
            memcpy(&sound_path[base_length + 1], source.paths[i], source.path_lengths[i]);
            sound_path[base_length + 1 + source.path_lengths[i]] = '\0';

            if (!file_exists(sound_path)) {
                printf_fast("\x1b[31m%s: Couldn't find %s\x1b[0m\n", abs_input_path, sound_path);
                exit(EXIT_FAILURE);
            }

            // Several sets can use the same sound
            int32 sound_index = asset_find(header, sound_path);
            if (sound_index < 0) {
                sound_index = (int32) header->asset_count;
                build_asset(
                    memory_volatile,
                    rel_path,
                    sound_path,
                    archive_body, body_start,
                    enum_char,
                    header,
                    archive_id
                );
            }

            source.sounds[i].asset_id = ASSET_ID_FROM_ARCHIVE_AND_ASSET(sound_index, archive_id);
        }

        sound_set_to_data(&source.set, set_start);
    } else if (str_compare(extension, ".objtxt", sizeof("objtxt") - 1) == 0) {
        element->type = ASSET_TYPE_OBJ;

        // Read file
        Mesh mesh;
        mesh.data = memory_get(memory_volatile, file_size(abs_input_path) * 2 + sizeof(Mesh), 4);
        mesh_from_file_txt(&mesh, abs_input_path, memory_volatile);

        // Create output data
        element->uncompressed = mesh_to_data(&mesh, *archive_body);
        *archive_body += element->uncompressed;

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);
    } else if (str_compare(extension, ".modeltxt", sizeof(".modeltxt") - 1) == 0
        || str_compare(extension, ".vox", sizeof(".vox")) == 0
    ) {
        element->type = ASSET_TYPE_MODEL;

        ModelData converted = {};
        const ModelData* model = &converted;
        byte* const head = _vox_memory.head;
        if (str_compare(extension, ".vox", sizeof(".vox")) == 0) {
            const VoxName* const prepared = vox_names_find(&_vox_model_names, abs_input_path);
            if (prepared) {
                model = &_vox_models[prepared - _vox_model_names.elements];
            } else {
                vox_model_data(&_vox_memory, abs_input_path, &converted);
            }
        } else {
            // Null terminated
            FileBody file = {};
            file_read(abs_input_path, &file, memory_volatile);
            model_data_create(&_vox_memory, (const char *) file.content, &converted);
        }

        if (model->error) {
            printf_fast("\x1b[31m%s:%s\x1b[0m\n", abs_input_path, model->error);
            exit(EXIT_FAILURE);
        }

        // Create output data
        element->uncompressed = model->uncompressed;
        memcpy(*archive_body, model->data, model->size);
        *archive_body += model->size;
        memory_rewind(&_vox_memory, head);

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);
    } else if (str_compare(extension, ".langtxt", sizeof("langtxt") - 1) == 0) {
        element->type = ASSET_TYPE_LANGUAGE;

        // Read file
        Language lang;
        lang.data = memory_get(memory_volatile, file_size(abs_input_path) + 1024, 4);
        language_from_file_txt(&lang, abs_input_path, memory_volatile);

        // Create output data
        element->uncompressed = language_to_data(&lang, *archive_body);
        *archive_body += element->uncompressed;

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);
    } else if (str_compare(extension, ".atlastxt", sizeof("atlastxt") - 1) == 0) {
        element->type = ASSET_TYPE_TEXTURE_ATLAS;

        // Read file
        TextureAtlas atlas = {};
        atlas_from_file_txt(&atlas, abs_input_path, memory_volatile);

        // Create output data
        element->uncompressed = atlas_to_data(&atlas, *archive_body);
        *archive_body += element->uncompressed;

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);

        // @question Consider to pull out
        bool is_external = str_is_num(atlas.texture_name);
        int32 texture_id;

        int32 dependency_index = element->dependency_count++;
        element->dependency_start = header->asset_dependency_count++;

        if (is_external) {
            texture_id = (int32) str_to_int(atlas.texture_name);
        } else {
            char dependency_input_path[PATH_MAX_LENGTH];
            int32 i = 0;

            if (atlas.texture_name[0] != '.') {
                memcpy(dependency_input_path, "./", sizeof("./"));
                i = 2;
            }

            for (const char* pos = atlas.texture_name; *pos; ++pos) {
                dependency_input_path[i++] = (char) *pos;
            }

            dependency_input_path[i] = '\0';

            texture_id = ASSET_ID_FROM_ARCHIVE_AND_ASSET(header->asset_count, archive_id);
            char new_rel_path[PATH_MAX_LENGTH] = {};
            build_base_path(abs_input_path, new_rel_path);
            build_asset(
                memory_volatile,
                new_rel_path,
                dependency_input_path,
                archive_body, body_start,
                enum_char,
                header,
                archive_id
            );
        }
        header->asset_dependencies[element->dependency_start + dependency_index] = texture_id;
    } else if (str_compare(extension, ".fonttxt", sizeof("fonttxt") - 1) == 0) {
        element->type = ASSET_TYPE_FONT;

        // Read file
        Font font = {};
        font.glyphs = (Glyph *) memory_get(memory_volatile, file_size(abs_input_path) + sizeof(Glyph), 4);
        font_from_file_txt(&font, abs_input_path, memory_volatile);

        // Create output data
        element->uncompressed = font_to_data(&font, *archive_body);
        *archive_body += element->uncompressed;

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);

        // @question Consider to pull out
        bool is_external = str_is_num(font.texture_name);
        int32 texture_id;

        int32 dependency_index = element->dependency_count++;
        element->dependency_start = header->asset_dependency_count++;

        if (is_external) {
            texture_id = (int32) str_to_int(font.texture_name);
        } else {
            char dependency_input_path[PATH_MAX_LENGTH];
            int32 i = 0;

            if (font.texture_name[0] != '.') {
                memcpy(dependency_input_path, "./", sizeof("./"));
                i = 2;
            }

            for (const char* pos = font.texture_name; *pos; ++pos) {
                dependency_input_path[i++] = (char) *pos;
            }

            dependency_input_path[i] = '\0';

            texture_id = ASSET_ID_FROM_ARCHIVE_AND_ASSET(header->asset_count, archive_id);
            char new_rel_path[PATH_MAX_LENGTH] = {};
            build_base_path(abs_input_path, new_rel_path);
            build_asset(
                memory_volatile,
                new_rel_path,
                dependency_input_path,
                archive_body, body_start,
                enum_char,
                header,
                archive_id
            );
        }
        header->asset_dependencies[element->dependency_start + dependency_index] = texture_id;
    } else if (str_compare(extension, ".themetxt", sizeof("themetxt") - 1) == 0) {
        element->type = ASSET_TYPE_THEME;

        // Read file
        // WARNING: theme_from_file_txt needs data + data_size (same capacity as the theme_builder)
        UITheme theme = {};
        theme.data_size = 5 * MEGABYTE;
        theme.data = memory_get(memory_volatile, theme.data_size, alignof(size_t));
        theme_from_file_txt(&theme, abs_input_path, memory_volatile);

        // Create output data
        element->uncompressed = theme_to_data(&theme, *archive_body);
        *archive_body += element->uncompressed;

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);
    } else if (str_compare(extension, ".png", sizeof("png") - 1) == 0
        || str_compare(extension, ".bmp", sizeof("bmp") - 1) == 0
        || str_compare(extension, ".tga", sizeof("tga") - 1) == 0
    ) {
        element->type = ASSET_TYPE_IMAGE;

        Image image = {};

        // png, bmp + tga are loaded by stb_image -> every image has the same layout (rgba, first row = top)
        // @todo Once we have implemented our own png use image_from_file (it needs pre-allocated pixels)
        int32 width;
        int32 height;
        byte* const pixels = stbi_load(abs_input_path, &width, &height, 0, 4);
        if (!pixels) {
            printf_fast("\x1b[31m%s: %s\x1b[0m\n", abs_input_path, stbi_failure_reason());
            exit(EXIT_FAILURE);
        }

        image.width = width;
        image.height = height;
        image.pixel_count = width * height;
        image.pixels = pixels;
        image.image_settings |= 4;

        element->uncompressed = image_data_size(&image);

        *archive_body += image_header_to_data(&image, *archive_body);
        *archive_body += qoi_encode(&image, *archive_body);

        stbi_image_free(pixels);

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);
    } else if (str_compare(extension, ".fs", sizeof("fs") - 1) == 0
        || str_compare(extension, ".vs", sizeof("vs") - 1) == 0
        || str_compare(extension, ".cs", sizeof(".cs")) == 0
        || str_compare(extension, ".hlsl", sizeof("hlsl") - 1) == 0
    ) {
        element->type = ASSET_TYPE_GENERAL;

        FileBody file = {};
        file_read(abs_input_path, &file, memory_volatile);

        // Debug blocks (removed in release archives)
        char* source = (char *) memory_get(memory_volatile, file.size + 1, 4);
        if (asset_debug_blocks((const char *) file.content, source, _archive_release, abs_input_path) < 0) {
            exit(EXIT_FAILURE);
        }

        char* optimized = (char *) memory_get(memory_volatile, file.size + 1, 4);

        // Same optimization for glsl + hlsl (comments + whitespace)
        const int32 opt_size = shader_program_optimize(source, optimized);

        element->uncompressed = opt_size;
        *archive_body += lz4_encode((byte *) optimized, opt_size, *archive_body);

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);
    } else {
        element->type = ASSET_TYPE_GENERAL;

        FileBody file = {};
        file_read(abs_input_path, &file, memory_volatile);

        element->uncompressed = (uint32) file.size;
        *archive_body += lz4_encode(file.content, file.size, *archive_body);

        element->length = (uint32) ((uintptr_t) *archive_body - (uintptr_t) element_start);
    }
}

int32 build_asset_archive(
    RingMemory* memory_volatile,
    char* argv[],
    const char* rel_path,
    char* enum_char,
    FileBody* toc,
    int32 archive_id
)
{
    BufferMemory memory_output = {};
    memory_output.memory = (byte *) malloc(sizeof(byte) * GIGABYTE * 4);
    memory_output.head = memory_output.memory;
    memory_output.size = sizeof(byte) * GIGABYTE * 4;
    memory_output.end = memory_output.memory + memory_output.size;

    AssetArchiveHeader header = {};
    header.version = ASSET_ARCHIVE_VERSION;
    // Zeroed: most assets don't set their dependencies
    header.asset_element = (AssetArchiveElement *) calloc(ARCHIVE_ASSETS_MAX, sizeof(AssetArchiveElement));
    header.asset_dependencies = (uint32 *) calloc(ARCHIVE_ASSETS_MAX, sizeof(uint32));
    _asset_paths = (char *) malloc((size_t) PATH_MAX_LENGTH * ARCHIVE_ASSETS_MAX);

    // We don't know how large our header actually needs to be
    // We just pick a generous offset.
    // Don't worry we will not store empty space in our archive file
    FileBody output_body = {};
    output_body.content = memory_get(&memory_output, 4 * GIGABYTE, sizeof(size_t));

    // We need some space in the beginning for the header
    byte* body_start = output_body.content + 100 * MEGABYTE;
    byte* archive_body = body_start;

    vox_models_prepare((const char *) toc->content, rel_path);

    // Create archive file data by loading the assets from the table of contents (toc)
    // and then loading this asset data into our archive file
    // While "copying" the asset data over to the asset archive we do some transformation & compression
    // as needed and used in our game engine
    byte* pos = toc->content;
    while (*pos != '\0') {
        // Get the file path for the asset (stored in the toc)
        char* file_path = (char *) pos;
        str_move_to((const char **) &pos, '\n');
        if (*pos == '\n') {
            if (*(pos - 1) == '\r') {
                *(pos - 1) = '\0';
            }

            *pos++ = '\0';
        }

        // Make path absolute based on input file
        char input_path[PATH_MAX_LENGTH];
        if (*file_path == '.') {
            memcpy(input_path, rel_path, sizeof(input_path));
            str_copy(input_path + str_length(input_path), file_path + 1);
        } else {
            str_copy(input_path, file_path);
        }

        // Already added by a sound set
        if (asset_find(&header, input_path) >= 0) {
            continue;
        }

        build_asset(
            memory_volatile,
            rel_path,
            input_path,
            &archive_body, body_start,
            enum_char,
            &header,
            archive_id
        );
    }

    byte* output = output_body.content;

    output = write_le(output, header.version);
    output = write_le(output, header.asset_count);
    output = write_le(output, header.asset_dependency_count);

    const int32 header_offset = (int32) (sizeof(header.version)
        + sizeof(header.asset_count)
        + sizeof(header.asset_dependency_count)
        + header.asset_count * sizeof(AssetArchiveElement)
        + header.asset_dependency_count * sizeof(int32))
        - header.asset_element[0].start;

    for (uint32 i = 0; i < header.asset_count; ++i) {
        header.asset_element[i].start += header_offset;
    }

    memcpy(output, header.asset_element, header.asset_count * sizeof(AssetArchiveElement));
    SWAP_ENDIAN_LITTLE_SIMD(
        (int32 *) output,
        (int32 *) output,
        header.asset_count * sizeof(AssetArchiveElement) / 4, // everything is 4 bytes -> easy to swap
        1
    );
    output += header.asset_count * sizeof(AssetArchiveElement);

    // Now write dependency array
    if (header.asset_dependency_count > 0) {
        ASSERT_TRUE(output % alignof(uint32));
        memcpy(output, header.asset_dependencies, header.asset_dependency_count * sizeof(uint32));
        SWAP_ENDIAN_LITTLE_SIMD(
            (int32 *) output,
            (int32 *) output,
            header.asset_dependency_count, // everything is 4 bytes -> easy to swap
            1
        );
        output += header.asset_dependency_count * sizeof(uint32);
    }

    memcpy(output, body_start, archive_body - body_start);
    output += archive_body - body_start;

    output_body.size = output - output_body.content;

    // We now write the data to the file
    char argv_path[PATH_MAX_LENGTH];
    relative_to_absolute(argv[2], argv_path);
    file_write(argv_path, &output_body);

    return header.asset_count;
}

int32 main(int32 argc, char* argv[])
{
    buffer_alloc(&_vox_memory, VOX_MEMORY_SIZE, VOX_MEMORY_SIZE_MAX);

    if (argc == 5 && str_compare(argv[1], "-catalog") == 0) {
        return vox_command_catalog(&_vox_memory, argv[2], argv[3], argv[4]);
    }

    if (argc < 3) {
        eprintf_fast("Usage: %s <input> <output> [-d|-r]\n", argv[0]);
        eprintf_fast("    -d  debug archive (default): debug blocks of text assets are kept\n");
        eprintf_fast("    -r  release archive: debug blocks (// @debug_begin ... // @debug_end) are removed\n");
        eprintf_fast("       %s -catalog <toc.cfg> <vox directory in the toc> <header.h>\n", argv[0]);
        eprintf_fast("    Adds new vox files to the table of contents + creates the table of the objects\n");
        return EXIT_FAILURE;
    }

    for (int32 i = 3; i < argc; ++i) {
        if (str_compare(argv[i], "-r") == 0) {
            _archive_release = true;
        } else if (str_compare(argv[i], "-d") == 0) {
            _archive_release = false;
        } else {
            eprintf_fast("Unknown option %s (-d = debug archive, -r = release archive)\n", argv[i]);
            return EXIT_FAILURE;
        }
    }

    printf_fast("Generating %s archive %s\n", _archive_release ? "release" : "debug", argv[2]);

    char rel_path[PATH_MAX_LENGTH];
    build_base_path(argv[1], rel_path);

    // Table of contents used to create the archive file
    FileBody toc = {};
    toc.content = (byte *) malloc(sizeof(byte) * MEGABYTE * 4);

    char argv_path[PATH_MAX_LENGTH];
    relative_to_absolute(argv[1], argv_path);
    file_read(argv_path, &toc);

    // parsing the asset file id
    int32 toc_id = (int32) str_to_int((char *) toc.content);
    while (*toc.content != '\n') {
        ++toc.content;
        --toc.size;
    }

    ++toc.content;
    --toc.size;

    RingMemory memory_volatile = {};
    memory_volatile.memory = (byte *) malloc(sizeof(byte) * GIGABYTE * 1);
    memory_volatile.head = memory_volatile.memory;
    memory_volatile.size = sizeof(byte) * GIGABYTE * 1;
    memory_volatile.end = memory_volatile.memory + memory_volatile.size;

    // This holds all the enum names
    char* enum_char = (char *) malloc(sizeof(char) * ARCHIVE_ID_NAME_LENGTH * ARCHIVE_ASSETS_MAX);

    // Careful, argv and toc both get modified.
    int32 asset_count = build_asset_archive(&memory_volatile, argv, rel_path, enum_char, &toc, toc_id);
    build_enum(&memory_volatile, enum_char, asset_count, argv[2], toc_id);

    printf_fast("\x1b[32mCreated archive %s\x1b[0m\n", argv[2]);
}
