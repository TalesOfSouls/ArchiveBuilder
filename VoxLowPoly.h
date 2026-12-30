/**
 * Turns the voxels of a MagicaVoxel file into a low poly surface
 *
 *      1. Single voxels that stick out of a flat side or are missing in it are removed/filled, small color noise is merged
 *      2. Edges between two sides are sorted: steps of a slope or a round shape are soft, all other ones are real edges (hard)
 *      3. The soft corners are smoothed, the hard edges remain sharp. Hard edges with steps (e.g. the rim of a barrel) are
 *         smoothed along the edge. A corner can't move farther than VOX_LOWPOLY_MOVE_MAX.
 *      4. Edges are collapsed (quadric error metric) as long as the surface doesn't move too far. The borders between
 *         colors + materials are part of the error, they stay where they are.
 *
 * The voxels of a moving part, a flame and glass are separate surfaces, all of them are closed.
 *
 * @copyright Jingga
 * @license   OMS License 2.0
 * @version   1.0.0
 * @link      https://jingga.app
 */
#ifndef ARCHIVE_BUILDER_VOX_LOW_POLY_H
#define ARCHIVE_BUILDER_VOX_LOW_POLY_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "../cOMS/stdlib/Stdlib.h"
#include "../cOMS/stdlib/ArrayVector.h"
#include "../cOMS/memory/BufferMemory.cpp"
#include "../cOMS/memory/Heap.h"

// Largest step of a slope: height (or depth of steep ones) + depth [voxels], higher steps are intended (e.g. stairs)
#define VOX_LOWPOLY_STEP_HEIGHT 1
#define VOX_LOWPOLY_STEP_DEPTH 6

// Large models consist of larger steps: they are a slope if there are several ones, min. number of bends one after another
#define VOX_LOWPOLY_STEP_HEIGHT_LARGE 2
#define VOX_LOWPOLY_STEP_BENDS 6

// Largest distance a corner is moved by the smoothing (per axis) [step heights]
#define VOX_LOWPOLY_MOVE_MAX 0.6
#define VOX_LOWPOLY_SMOOTH_STEPS 25

// Allowed error of the simplified surface [voxels]: grows with the size of the model
#define VOX_LOWPOLY_ERROR_MIN 0.3
#define VOX_LOWPOLY_ERROR_MAX 0.8
#define VOX_LOWPOLY_ERROR_SIZE 0.015

// Allowed error at real edges + corners, they are only merged if they are (almost) straight
#define VOX_LOWPOLY_ERROR_HARD 0.12
#define VOX_LOWPOLY_ERROR_CORNER 0.02

// The error is the average of an area with at least/most this size [voxel sides]
#define VOX_LOWPOLY_AREA_MIN 1.0
#define VOX_LOWPOLY_AREA_MAX 10.0

// Weight of the color borders
#define VOX_LOWPOLY_BORDER 2.0

// Colors: small areas are always merged if the colors are similar, large ones if the border is long compared to the difference
#define VOX_LOWPOLY_COLOR_AREA 3
#define VOX_LOWPOLY_COLOR_DISTANCE 0.35
#define VOX_LOWPOLY_COLOR_MERGE 0.003

// The voxel isn't part of the low poly surface
#define VOX_LOWPOLY_NONE 0xFFFF

// Flag of a body: glass, it has the same outline as its content
#define VOX_LOWPOLY_GLASS 0x100
#define VOX_LOWPOLY_BODIES_MAX 0x200

// Bodies with the same outline (glass + its content) have the same shape: mask of the body
#define VOX_LOWPOLY_OUTLINE 0xFF
#define VOX_LOWPOLY_BODY 0xFFFF

// VoxModel.h
static void vox_memory_commit(BufferMemory* memory, size_t size);

struct VoxLowPolyTriangle {
    // Voxel units, counter clockwise seen from the outside in the coordinates of MagicaVoxel
    double position[3][3];
    uint8_t color;
    uint8_t layer;
};

struct VoxLowPolyInput {
    int32_t size[3];

    // Color per voxel, 0 = empty
    const uint8_t* colors;
    const uint8_t* layers;

    // Closed surface a voxel belongs to (< VOX_LOWPOLY_BODIES_MAX), VOX_LOWPOLY_NONE = ignored. Changed by the function
    uint16_t* bodies;

    // Colors are only merged if they have the same key (material, section)
    int32_t color_keys[256];
    const uint8_t (*palette)[3];

    // Is the side of a voxel visible, the second voxel can be outside of the grid. colors = voxels without the removed details
    bool (*is_visible)(const void* data, const uint8_t* colors, const int32_t voxel[3], const int32_t next[3]);
    const void* visible_data;

    size_t index(const int32_t p[3]) const
    {
        return (size_t) p[0] + (size_t) size[0] * ((size_t) p[1] + (size_t) size[1] * (size_t) p[2]);
    }

    bool is_inside(const int32_t p[3]) const
    {
        return p[0] >= 0 && p[1] >= 0 && p[2] >= 0 && p[0] < size[0] && p[1] < size[1] && p[2] < size[2];
    }

    // Is the voxel part of a body, mask = VOX_LOWPOLY_BODY or VOX_LOWPOLY_OUTLINE
    bool is_solid(const int32_t p[3], int32_t body, int32_t mask) const
    {
        if (!is_inside(p)) {
            return false;
        }
        const size_t i = index(p);

        return colors[i] && bodies[i] != VOX_LOWPOLY_NONE && (bodies[i] & mask) == body;
    }
};

// Side of a voxel
struct VoxLowPolyFace {
    int32_t voxel[3];

    // axis * 2 + (positive ? 1 : 0)
    int32_t direction;

    int32_t corners[4];

    // Edge i = corner i to i + 1: face on the other side, its edge + the bend (1 = convex, 0 = flat, -1 = concave)
    int32_t next[4];
    int32_t next_edge[4];
    int32_t bend[4];
    bool is_hard[4];

    // Height of the step, 0 = no slope [voxels]
    uint8_t step[4];
};

struct VoxLowPolyMesh {
    VoxLowPolyFace* faces;
    int32_t face_count;
    int32_t vertex_count;

    // 3 values per vertex: corner of the grid + position
    int32_t* origins;
    double* positions;

    // 0 = smooth, 1 = on a real edge, 2 = corner
    uint8_t* kinds;
};

// Direction a corner cycle leaves the face at edge i
static
int32_t vox_lowpoly_edge_direction(int32_t direction, int32_t edge)
{
    const int32_t axis = direction >> 1;
    const int32_t u = (axis + 1) % 3 * 2;
    const int32_t v = (axis + 2) % 3 * 2;
    const int32_t positive[4] = { v, u + 1, v + 1, u };
    const int32_t negative[4] = { u, v + 1, u + 1, v };

    return (direction & 1) ? positive[edge] : negative[edge];
}

static
void vox_lowpoly_step(const int32_t from[3], int32_t direction, int32_t out[3])
{
    out[0] = from[0];
    out[1] = from[1];
    out[2] = from[2];
    out[direction >> 1] += (direction & 1) ? 1 : -1;
}

/**
 * Removes single voxels on a flat side + fills single holes, they would become spikes
 *
 * @param const VoxLowPolyInput&    in          Voxels (the bodies are updated)
 * @param uint8_t*                  new_colors  Copy of the colors (updated)
 * @param uint8_t*                  new_layers  Copy of the layers (updated)
 *
 * @return void
 */
static
void vox_lowpoly_clean(const VoxLowPolyInput& in, uint8_t* new_colors, uint8_t* new_layers)
{
    const uint8_t* const colors = in.colors;
    const auto body = [&](const int32_t p[3]) {
        return in.is_inside(p) && colors[in.index(p)] ? in.bodies[in.index(p)] : (uint16_t) VOX_LOWPOLY_NONE;
    };

    int32_t p[3];
    for (p[2] = 0; p[2] < in.size[2]; ++p[2]) {
        for (p[1] = 0; p[1] < in.size[1]; ++p[1]) {
            for (p[0] = 0; p[0] < in.size[0]; ++p[0]) {
                const size_t index = in.index(p);
                int32_t count = 0;
                int32_t direction = 0;
                size_t neighbor = 0;
                bool is_same = true;
                for (int32_t i = 0; i < 6; ++i) {
                    int32_t next[3];
                    vox_lowpoly_step(p, i, next);
                    if (body(next) == VOX_LOWPOLY_NONE) {
                        is_same = is_same && !(in.is_inside(next) && colors[in.index(next)]);
                        continue;
                    }
                    const size_t n = in.index(next);
                    is_same = is_same && (!count || (in.bodies[n] == in.bodies[neighbor]
                        && new_layers[n] == new_layers[neighbor]
                        && in.color_keys[colors[n]] == in.color_keys[colors[neighbor]]));
                    direction = i;
                    neighbor = n;
                    ++count;
                }
                if (!is_same) {
                    continue;
                }

                if (!colors[index] && count == 5) {
                    new_colors[index] = colors[neighbor];
                    new_layers[index] = new_layers[neighbor];
                    in.bodies[index] = in.bodies[neighbor];
                } else if (colors[index] && count == 1 && in.bodies[index] == in.bodies[neighbor]
                    && new_layers[index] == new_layers[neighbor]
                    && in.color_keys[colors[index]] == in.color_keys[colors[neighbor]]
                ) {
                    // The voxel below has neighbors on all sides
                    int32_t below[3];
                    vox_lowpoly_step(p, direction, below);
                    bool is_flat = true;
                    for (int32_t i = 0; i < 6 && is_flat; ++i) {
                        int32_t next[3];
                        vox_lowpoly_step(below, i, next);
                        is_flat = (i >> 1) == (direction >> 1) || body(next) == in.bodies[neighbor];
                    }
                    if (is_flat) {
                        new_colors[index] = 0;
                    }
                }
            }
        }
    }
}

// Number of sides of a body
static
int32_t vox_lowpoly_face_count(const VoxLowPolyInput& in, int32_t body, int32_t mask)
{
    int32_t count = 0;
    int32_t p[3];
    for (p[2] = 0; p[2] < in.size[2]; ++p[2]) {
        for (p[1] = 0; p[1] < in.size[1]; ++p[1]) {
            for (p[0] = 0; p[0] < in.size[0]; ++p[0]) {
                if (!in.is_solid(p, body, mask)) {
                    continue;
                }
                for (int32_t i = 0; i < 6; ++i) {
                    int32_t next[3];
                    vox_lowpoly_step(p, i, next);
                    count += !in.is_solid(next, body, mask);
                }
            }
        }
    }

    return count;
}

/**
 * Creates the closed surface of a body: sides of the voxels + their neighbors
 *
 * Voxels that only touch at an edge are connected, otherwise thin diagonal shapes would fall apart.
 *
 * @param BufferMemory*             memory      Memory, contains the surface
 * @param const VoxLowPolyInput&    in          Voxels
 * @param int32_t                   body        Body or outline
 * @param int32_t                   mask        VOX_LOWPOLY_BODY or VOX_LOWPOLY_OUTLINE
 * @param int32_t                   face_count  vox_lowpoly_face_count()
 * @param VoxLowPolyMesh*           mesh        Output
 *
 * @return void
 */
static
void vox_lowpoly_surface(
    BufferMemory* memory, const VoxLowPolyInput& in, int32_t body, int32_t mask, int32_t face_count, VoxLowPolyMesh* mesh
)
{
    const auto solid = [&](const int32_t p[3]) {
        return in.is_solid(p, body, mask);
    };

    // Every face has max. 4 own corners: faces, first faces, parents + ids, origins, positions + kinds
    const size_t corner_count = (size_t) face_count * 4;
    const size_t volume = (size_t) in.size[0] * (size_t) in.size[1] * (size_t) in.size[2];
    vox_memory_commit(
        memory,
        (size_t) face_count * sizeof(VoxLowPolyFace) + volume * sizeof(int32_t)
            + corner_count * (2 * sizeof(int32_t) + 3 * sizeof(int32_t) + 3 * sizeof(double) + sizeof(uint8_t))
    );
    mesh->faces = (VoxLowPolyFace *) memory_get(memory, (size_t) face_count * sizeof(VoxLowPolyFace));
    mesh->origins = (int32_t *) memory_get(memory, corner_count * 3 * sizeof(int32_t));
    mesh->positions = (double *) memory_get(memory, corner_count * 3 * sizeof(double));
    mesh->kinds = (uint8_t *) memory_get(memory, corner_count);
    mesh->face_count = 0;
    mesh->vertex_count = 0;
    byte* const head = memory->head;

    // First face of a voxel, only set for voxels with faces
    int32_t* const first_faces = (int32_t *) memory_get(memory, volume * sizeof(int32_t));
    int32_t p[3];
    for (p[2] = 0; p[2] < in.size[2]; ++p[2]) {
        for (p[1] = 0; p[1] < in.size[1]; ++p[1]) {
            for (p[0] = 0; p[0] < in.size[0]; ++p[0]) {
                if (!solid(p)) {
                    continue;
                }
                first_faces[in.index(p)] = mesh->face_count;
                for (int32_t i = 0; i < 6; ++i) {
                    int32_t next[3];
                    vox_lowpoly_step(p, i, next);
                    if (!solid(next)) {
                        VoxLowPolyFace face = {};
                        memcpy(face.voxel, p, sizeof(face.voxel));
                        face.direction = i;
                        mesh->faces[mesh->face_count++] = face;
                    }
                }
            }
        }
    }

    for (int32_t f = 0; f < mesh->face_count; ++f) {
        VoxLowPolyFace& face = mesh->faces[f];
        for (int32_t i = 0; i < 4; ++i) {
            const int32_t away = vox_lowpoly_edge_direction(face.direction, i);
            int32_t side[3];
            int32_t above[3];
            vox_lowpoly_step(face.voxel, away, side);
            vox_lowpoly_step(side, face.direction, above);

            const int32_t* voxel = face.voxel;
            int32_t direction = away;
            int32_t back = face.direction;
            face.bend[i] = 1;
            if (solid(above)) {
                voxel = above;
                direction = away ^ 1;
                back = face.direction ^ 1;
                face.bend[i] = -1;
            } else if (solid(side)) {
                voxel = side;
                direction = face.direction;
                back = away ^ 1;
                face.bend[i] = 0;
            }

            face.next[i] = first_faces[in.index(voxel)];
            while (mesh->faces[face.next[i]].direction != direction) {
                ++face.next[i];
            }
            for (int32_t j = 0; j < 4; ++j) {
                face.next_edge[i] = vox_lowpoly_edge_direction(direction, j) == back ? j : face.next_edge[i];
            }
        }
    }

    // Corners of neighboring faces are the same vertex, a corner of the grid can have several ones
    int32_t* const parents = (int32_t *) memory_get(memory, corner_count * sizeof(int32_t));
    int32_t* const ids = (int32_t *) memory_get(memory, corner_count * sizeof(int32_t));
    for (size_t i = 0; i < corner_count; ++i) {
        parents[i] = (int32_t) i;
        ids[i] = -1;
    }
    const auto find = [&](int32_t i) {
        while (parents[i] != i) {
            parents[i] = parents[parents[i]];
            i = parents[i];
        }
        return i;
    };
    const auto join = [&](int32_t a, int32_t b) {
        a = find(a);
        b = find(b);
        parents[(size_t) oms_max(a, b)] = oms_min(a, b);
    };
    for (size_t f = 0; f < (size_t) mesh->face_count; ++f) {
        const VoxLowPolyFace& face = mesh->faces[f];
        for (int32_t i = 0; i < 4; ++i) {
            join((int32_t) f * 4 + i, face.next[i] * 4 + (face.next_edge[i] + 1) % 4);
            join((int32_t) f * 4 + (i + 1) % 4, face.next[i] * 4 + face.next_edge[i]);
        }
    }

    for (size_t f = 0; f < (size_t) mesh->face_count; ++f) {
        VoxLowPolyFace& face = mesh->faces[f];
        const int32_t axis = face.direction >> 1;
        for (int32_t i = 0; i < 4; ++i) {
            const size_t root = (size_t) find((int32_t) f * 4 + i);
            if (ids[root] < 0) {
                ids[root] = mesh->vertex_count++;

                // Corner i is between the edges i - 1 and i
                int32_t* const corner = mesh->origins + (size_t) ids[root] * 3;
                memcpy(corner, face.voxel, sizeof(face.voxel));
                corner[axis] += face.direction & 1;
                const int32_t a = vox_lowpoly_edge_direction(face.direction, i);
                const int32_t b = vox_lowpoly_edge_direction(face.direction, (i + 3) % 4);
                corner[a >> 1] += a & 1;
                corner[b >> 1] += b & 1;
            }
            face.corners[i] = ids[root];
        }
    }
    for (size_t i = 0; i < (size_t) mesh->vertex_count * 3; ++i) {
        mesh->positions[i] = mesh->origins[i];
    }
    memory_rewind(memory, head);
}

/**
 * Finds the real edges of a surface, the steps of slopes + round shapes aren't edges
 *
 * A step has a side whose ends are bent in different directions, followed by another one like that. The frame of a crate
 * is only a single step.
 *
 * @param BufferMemory*     memory  Memory
 * @param VoxLowPolyMesh*   mesh    Surface (updated)
 *
 * @return void
 */
static
void vox_lowpoly_edges(BufferMemory* memory, VoxLowPolyMesh* mesh)
{
    struct Strip {
        int32_t width;

        // Last face + edge in the direction
        int32_t face;
        int32_t edge;
        int32_t bend;
    };
    const auto walk = [&](int32_t face, int32_t edge) {
        Strip strip = { 1, face, edge, 0 };
        while (strip.width <= VOX_LOWPOLY_STEP_DEPTH) {
            const VoxLowPolyFace& current = mesh->faces[strip.face];
            strip.bend = current.bend[strip.edge];
            if (strip.bend) {
                break;
            }
            strip.face = current.next[strip.edge];
            strip.edge = (current.next_edge[strip.edge] + 2) % 4;
            ++strip.width;
        }
        return strip;
    };

    // Strip from an edge over its face to the next edge
    const auto is_step = [&](const Strip& strip, int32_t bend) {
        return strip.bend && strip.bend != bend;
    };

    // Height of the step per edge of a face
    const size_t core_count = (size_t) mesh->face_count * 4;
    vox_memory_commit(memory, core_count);
    byte* const head = memory->head;
    uint8_t* const cores = (uint8_t *) memory_get(memory, core_count);
    memset(cores, 0, core_count);
    for (size_t f = 0; f < (size_t) mesh->face_count; ++f) {
        const VoxLowPolyFace& face = mesh->faces[f];
        for (int32_t i = 0; i < 4; ++i) {
            if (face.bend[i]) {
                const Strip a = walk((int32_t) f, (i + 2) % 4);
                const Strip b = walk(face.next[i], (face.next_edge[i] + 2) % 4);
                const int32_t height = oms_min(a.width, b.width);
                if (!is_step(a, face.bend[i]) || !is_step(b, face.bend[i]) || height > VOX_LOWPOLY_STEP_HEIGHT_LARGE) {
                    continue;
                }

                int32_t bends = 1;
                for (int32_t side = 0; side < 2 && height > VOX_LOWPOLY_STEP_HEIGHT; ++side) {
                    Strip strip = side ? b : a;
                    int32_t bend = face.bend[i];
                    while (is_step(strip, bend) && bends < VOX_LOWPOLY_STEP_BENDS) {
                        ++bends;
                        bend = strip.bend;
                        const VoxLowPolyFace& last = mesh->faces[strip.face];
                        strip = walk(last.next[strip.edge], (last.next_edge[strip.edge] + 2) % 4);
                    }
                }
                cores[f * 4 + (size_t) i] = height <= VOX_LOWPOLY_STEP_HEIGHT || bends >= VOX_LOWPOLY_STEP_BENDS
                    ? (uint8_t) height
                    : (uint8_t) 0;
            }
        }
    }

    for (size_t f = 0; f < (size_t) mesh->face_count; ++f) {
        VoxLowPolyFace& face = mesh->faces[f];
        for (int32_t i = 0; i < 4; ++i) {
            face.step[i] = cores[f * 4 + (size_t) i];
            bool is_soft = !face.bend[i] || face.step[i];
            for (int32_t side = 0; side < 2 && !is_soft; ++side) {
                // First or last step
                const Strip strip = side
                    ? walk(face.next[i], (face.next_edge[i] + 2) % 4)
                    : walk((int32_t) f, (i + 2) % 4);
                const uint8_t step = cores[(size_t) strip.face * 4 + (size_t) strip.edge];
                is_soft = is_step(strip, face.bend[i]) && strip.width <= step;
                face.step[i] = is_soft ? step : (uint8_t) 0;
            }
            face.is_hard[i] = !is_soft;
        }
    }
    memory_rewind(memory, head);
}

/**
 * Smooths the steps of a surface
 *
 * @param BufferMemory*     memory  Memory
 * @param VoxLowPolyMesh*   mesh    Surface (positions + kinds are updated)
 * @param const bool*       fixed   Vertices that don't move (NULL = none)
 *
 * @return void
 */
static
void vox_lowpoly_smooth(BufferMemory* memory, VoxLowPolyMesh* mesh, const bool* fixed)
{
    const size_t count = (size_t) mesh->vertex_count;
    const size_t edge_count = (size_t) mesh->face_count * 4;
    vox_memory_commit(memory, (count * 2 + 1 + edge_count) * sizeof(int32_t) + count * 4 * sizeof(double));
    byte* const head = memory->head;

    // Number of hard edges, the neighbors of vertex i are neighbors[starts[i]] to neighbors[starts[i + 1] - 1]
    int32_t* const hard = (int32_t *) memory_get(memory, count * sizeof(int32_t));
    int32_t* const starts = (int32_t *) memory_get(memory, (count + 1) * sizeof(int32_t));
    int32_t* const neighbors = (int32_t *) memory_get(memory, edge_count * sizeof(int32_t));
    double* const limits = (double *) memory_get(memory, count * sizeof(double));
    double* const before = (double *) memory_get(memory, count * 3 * sizeof(double));

    memset(hard, 0, count * sizeof(int32_t));
    for (size_t i = 0; i < count; ++i) {
        limits[i] = VOX_LOWPOLY_MOVE_MAX;
    }
    for (int32_t f = 0; f < mesh->face_count; ++f) {
        const VoxLowPolyFace& face = mesh->faces[f];
        for (int32_t i = 0; i < 4; ++i) {
            // Every edge is visited from both sides, only the start is counted
            const int32_t a = face.corners[i];
            limits[a] = oms_max(limits[a], VOX_LOWPOLY_MOVE_MAX * face.step[i]);
            hard[a] += face.is_hard[i];
        }
    }
    for (size_t i = 0; i < count; ++i) {
        mesh->kinds[i] = hard[i] > 2 ? 2 : hard[i] == 2 ? 1 : 0;
    }

    // Corners don't move, vertices on a real edge only move along it
    const auto is_neighbor = [&](const VoxLowPolyFace& face, int32_t i) {
        const int32_t a = face.corners[i];

        return mesh->kinds[a] != 2 && !(fixed && fixed[a]) && (!mesh->kinds[a] || face.is_hard[i]);
    };
    memset(starts, 0, (count + 1) * sizeof(int32_t));
    for (int32_t f = 0; f < mesh->face_count; ++f) {
        for (int32_t i = 0; i < 4; ++i) {
            starts[mesh->faces[f].corners[i] + 1] += is_neighbor(mesh->faces[f], i);
        }
    }
    for (size_t i = 0; i < count; ++i) {
        starts[i + 1] += starts[i];

        // Now the number of inserted neighbors
        hard[i] = 0;
    }
    for (int32_t f = 0; f < mesh->face_count; ++f) {
        const VoxLowPolyFace& face = mesh->faces[f];
        for (int32_t i = 0; i < 4; ++i) {
            if (is_neighbor(face, i)) {
                const int32_t a = face.corners[i];
                neighbors[starts[a] + hard[a]++] = face.corners[(i + 1) % 4];
            }
        }
    }

    // Two steps (forward + a bit more back): the shape doesn't shrink
    for (int32_t step = 0; step < VOX_LOWPOLY_SMOOTH_STEPS * 2; ++step) {
        const double factor = (step & 1) ? -0.52 : 0.5;
        memcpy(before, mesh->positions, count * 3 * sizeof(double));
        for (size_t i = 0; i < count; ++i) {
            const int32_t neighbor_count = starts[i + 1] - starts[i];
            for (size_t k = 0; k < 3 && neighbor_count; ++k) {
                double sum = 0.0;
                for (int32_t n = starts[i]; n < starts[i + 1]; ++n) {
                    sum += before[(size_t) neighbors[n] * 3 + k];
                }
                const double origin = mesh->origins[i * 3 + k];
                const double value = before[i * 3 + k];
                mesh->positions[i * 3 + k] = oms_min(oms_max(
                    value + factor * (sum / (double) neighbor_count - value),
                    origin - limits[i]
                ), origin + limits[i]);
            }
        }
    }
    memory_rewind(memory, head);
}

struct VoxLowPolyRegion {
    // material + section, layer, visible
    int64_t key;
    double color[3];
    int32_t area;

    // Color of the first face + its area before the regions were merged
    uint8_t first_color;
    int32_t first_area;

    // Region it was merged into, otherwise its own index
    int32_t target;

    // Neighbors sorted by their region (VoxLowPolyBorder), -1 = none
    int32_t borders;

    // Next region with the same target
    int32_t next;

    uint8_t layer() const
    {
        return (uint8_t) (key >> 1);
    }

    bool is_visible() const
    {
        return key & 1;
    }
};

struct VoxLowPolyBorder {
    int32_t region;
    int32_t length;
    int32_t next;
};

// Adds the length to the border of a region, the passed element is inserted if the border doesn't exist
static
void vox_lowpoly_border_add(VoxLowPolyRegion* region, VoxLowPolyBorder* borders, int32_t element)
{
    int32_t* link = &region->borders;
    while (*link >= 0 && borders[*link].region < borders[element].region) {
        link = &borders[*link].next;
    }
    if (*link >= 0 && borders[*link].region == borders[element].region) {
        borders[*link].length += borders[element].length;
    } else {
        borders[element].next = *link;
        *link = element;
    }
}

// Removes the border to another region, returns the removed element
static
int32_t vox_lowpoly_border_remove(VoxLowPolyRegion* region, VoxLowPolyBorder* borders, int32_t other)
{
    int32_t* link = &region->borders;
    while (borders[*link].region != other) {
        link = &borders[*link].next;
    }
    const int32_t element = *link;
    *link = borders[element].next;

    return element;
}

/**
 * Merges the colors of a surface
 *
 * @param BufferMemory*             memory  Memory, contains the regions
 * @param const VoxLowPolyInput&    in      Voxels
 * @param const VoxLowPolyMesh&     mesh    Surface
 * @param int32_t*                  regions Output: region per face
 *
 * @return VoxLowPolyRegion* Regions, first_color = most common color
 */
static
VoxLowPolyRegion* vox_lowpoly_regions(
    BufferMemory* memory, const VoxLowPolyInput& in, const VoxLowPolyMesh& mesh, int32_t* regions
)
{
    // Regions, stack, keys, colors, starts + neighbors, last border, borders
    const size_t count = (size_t) mesh.face_count;
    vox_memory_commit(
        memory,
        count * (sizeof(VoxLowPolyRegion) + sizeof(int32_t) + sizeof(int64_t) + sizeof(uint8_t))
            + (count * 2 + 1 + count * 4) * sizeof(int32_t) + count * 4 * sizeof(VoxLowPolyBorder)
    );
    VoxLowPolyRegion* const list = (VoxLowPolyRegion *) memory_get(memory, count * sizeof(VoxLowPolyRegion));
    byte* const head = memory->head;
    int64_t* const keys = (int64_t *) memory_get(memory, count * sizeof(int64_t));
    uint8_t* const face_colors = (uint8_t *) memory_get(memory, count);
    for (size_t f = 0; f < count; ++f) {
        const VoxLowPolyFace& face = mesh.faces[f];
        const size_t index = in.index(face.voxel);
        int32_t next[3];
        vox_lowpoly_step(face.voxel, face.direction, next);
        face_colors[f] = in.colors[index];
        keys[f] = (int64_t) in.color_keys[face_colors[f]] << 9 | (int64_t) in.layers[index] << 1
            | (int64_t) in.is_visible(in.visible_data, in.colors, face.voxel, next);
        regions[f] = -1;
    }

    // Every face is only added once
    ArrayVector<int32_t> stack;
    array_vector_init(&stack, memory, (int32) count);
    int32_t region_count = 0;
    for (size_t f = 0; f < count; ++f) {
        if (regions[f] >= 0) {
            continue;
        }

        const int32_t id = region_count++;
        VoxLowPolyRegion region = {};
        region.key = keys[f];
        region.first_color = face_colors[f];
        region.target = id;
        region.borders = -1;
        region.next = -1;
        for (int32_t i = 0; i < 3; ++i) {
            region.color[i] = in.palette[face_colors[f]][i] / 255.0;
        }
        regions[f] = id;
        array_vector_insert(&stack, (int32_t) f);
        while (stack.count) {
            const int32_t current = stack.elements[--stack.count];
            ++region.area;
            for (const int32_t n : mesh.faces[current].next) {
                // The color of hidden sides doesn't matter
                if (regions[n] < 0 && keys[n] == keys[f] && (face_colors[n] == face_colors[f] || !(keys[f] & 1))) {
                    regions[n] = id;
                    array_vector_insert(&stack, n);
                }
            }
        }
        region.first_area = region.area;
        list[id] = region;
    }

    // Neighbors of a region: neighbors[starts[i]] to neighbors[starts[i + 1] - 1], a neighbor can be in it multiple times
    int32_t* const starts = (int32_t *) memory_get(memory, (count + 1) * sizeof(int32_t));
    int32_t* const last = (int32_t *) memory_get(memory, count * sizeof(int32_t));
    int32_t* const neighbors = (int32_t *) memory_get(memory, count * 4 * sizeof(int32_t));
    memset(starts, 0, (count + 1) * sizeof(int32_t));
    for (size_t f = 0; f < count; ++f) {
        for (const int32_t next : mesh.faces[f].next) {
            starts[regions[f] + 1] += regions[next] != regions[f];
        }
    }
    for (int32_t i = 0; i < region_count; ++i) {
        starts[i + 1] += starts[i];

        // Number of inserted neighbors
        last[i] = 0;
    }
    for (size_t f = 0; f < count; ++f) {
        for (const int32_t next : mesh.faces[f].next) {
            if (regions[next] != regions[f]) {
                neighbors[starts[regions[f]] + last[regions[f]]++] = regions[next];
            }
        }
    }

    // Borders exist in both directions -> they are sorted if the regions are added to their neighbors one after another
    VoxLowPolyBorder* const borders = (VoxLowPolyBorder *) memory_get(memory, count * 4 * sizeof(VoxLowPolyBorder));
    int32_t border_count = 0;
    for (int32_t i = 0; i < region_count; ++i) {
        last[i] = -1;
    }
    for (int32_t i = 0; i < region_count; ++i) {
        for (int32_t k = starts[i]; k < starts[i + 1]; ++k) {
            const int32_t n = neighbors[k];
            if (last[n] >= 0 && borders[last[n]].region == i) {
                ++borders[last[n]].length;
                continue;
            }
            borders[border_count] = { i, 1, -1 };
            if (last[n] >= 0) {
                borders[last[n]].next = border_count;
            } else {
                list[n].borders = border_count;
            }
            last[n] = border_count++;
        }
    }

    for (bool is_changed = true; is_changed;) {
        is_changed = false;
        for (int32_t i = 0; i < region_count; ++i) {
            VoxLowPolyRegion& region = list[i];
            if (region.target != i) {
                continue;
            }

            int32_t best = -1;
            double best_cost = 1.0;
            for (int32_t b = region.borders; b >= 0; b = borders[b].next) {
                const VoxLowPolyRegion& other = list[borders[b].region];
                if (other.key != region.key) {
                    continue;
                }
                double distance = 0.0;
                for (int32_t k = 0; k < 3; ++k) {
                    distance += (region.color[k] - other.color[k]) * (region.color[k] - other.color[k]);
                }
                const double area = (double) region.area * other.area / (region.area + other.area);
                double cost = area * distance / (VOX_LOWPOLY_COLOR_MERGE * borders[b].length);
                if (region.area <= VOX_LOWPOLY_COLOR_AREA && distance < VOX_LOWPOLY_COLOR_DISTANCE * VOX_LOWPOLY_COLOR_DISTANCE) {
                    cost = oms_min(cost, distance);
                }
                if (cost < best_cost) {
                    best = borders[b].region;
                    best_cost = cost;
                }
            }
            if (best < 0) {
                continue;
            }

            VoxLowPolyRegion& other = list[best];
            for (int32_t k = 0; k < 3; ++k) {
                other.color[k] = (other.color[k] * other.area + region.color[k] * region.area) / (other.area + region.area);
            }
            other.area += region.area;
            for (int32_t b = region.borders; b >= 0;) {
                const int32_t next = borders[b].next;
                VoxLowPolyRegion* const neighbor = &list[borders[b].region];
                const int32_t back = vox_lowpoly_border_remove(neighbor, borders, i);
                if (borders[b].region != best) {
                    borders[back].region = best;
                    vox_lowpoly_border_add(neighbor, borders, back);
                    vox_lowpoly_border_add(&other, borders, b);
                }
                b = next;
            }
            region.target = best;
            is_changed = true;
        }
    }
    memory_rewind(memory, head);

    // Most common color of the merged regions, same area: order of the palette
    for (int32_t i = 0; i < region_count; ++i) {
        int32_t target = i;
        while (list[target].target != target) {
            target = list[target].target;
        }
        if (target != i) {
            list[i].next = list[target].next;
            list[target].next = i;
        }
    }
    for (int32_t i = 0; i < region_count; ++i) {
        if (list[i].target != i) {
            continue;
        }
        int32_t areas[256] = {};
        for (int32_t k = i; k >= 0; k = list[k].next) {
            areas[list[k].first_color] += list[k].first_area;
        }
        int32_t area = 0;
        for (int32_t color = 0; color < 256; ++color) {
            if (areas[color] > area) {
                area = areas[color];
                list[i].first_color = (uint8_t) color;
            }
        }
    }
    for (size_t f = 0; f < count; ++f) {
        while (list[regions[f]].target != regions[f]) {
            regions[f] = list[regions[f]].target;
        }
    }

    return list;
}

// Sum of squared distances to planes, weighted by their area
struct VoxLowPolyQuadric {
    // xx xy xz xd yy yz yd zz zd dd
    double m[10];
    double area;

    void add(const double normal[3], double distance, double weight)
    {
        const double p[4] = { normal[0], normal[1], normal[2], distance };
        for (int32_t i = 0, k = 0; i < 4; ++i) {
            for (int32_t j = i; j < 4; ++j) {
                m[k++] += weight * p[i] * p[j];
            }
        }
    }

    void add(const VoxLowPolyQuadric& other)
    {
        for (int32_t i = 0; i < 10; ++i) {
            m[i] += other.m[i];
        }
        area += other.area;
    }

    double error(const double p[3]) const
    {
        const double value = m[0] * p[0] * p[0] + m[4] * p[1] * p[1] + m[7] * p[2] * p[2] + m[9]
            + 2.0 * (m[1] * p[0] * p[1] + m[2] * p[0] * p[2] + m[5] * p[1] * p[2] + m[3] * p[0] + m[6] * p[1] + m[8] * p[2]);
        return oms_max(value, 0.0) / oms_min(oms_max(area, VOX_LOWPOLY_AREA_MIN), VOX_LOWPOLY_AREA_MAX);
    }

    // Best position close to a point
    void solve(const double near_point[3], double out[3]) const
    {
        const double e = 1.0e-3 * (m[0] + m[4] + m[7]) + 1.0e-9;
        const double a = m[0] + e;
        const double b = m[1];
        const double c = m[2];
        const double d = m[4] + e;
        const double f = m[5];
        const double g = m[7] + e;
        const double r[3] = { e * near_point[0] - m[3], e * near_point[1] - m[6], e * near_point[2] - m[8] };
        const double i0 = d * g - f * f;
        const double i1 = c * f - b * g;
        const double i2 = b * f - c * d;
        const double det = a * i0 + b * i1 + c * i2;
        out[0] = (i0 * r[0] + i1 * r[1] + i2 * r[2]) / det;
        out[1] = (i1 * r[0] + (a * g - c * c) * r[1] + (b * c - a * f) * r[2]) / det;
        out[2] = (i2 * r[0] + (b * c - a * f) * r[1] + (a * d - b * b) * r[2]) / det;
    }
};

// Normal * area * 2
static
void vox_lowpoly_normal(const double a[3], const double b[3], const double c[3], double out[3])
{
    const double u[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
    const double v[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
    out[0] = u[1] * v[2] - u[2] * v[1];
    out[1] = u[2] * v[0] - u[0] * v[2];
    out[2] = u[0] * v[1] - u[1] * v[0];
}

struct VoxLowPolyFacet {
    int32_t vertices[3];
    int32_t region;
    bool is_alive;
};

struct VoxLowPolyCollapse {
    double cost;
    int32_t a, b;
    uint32_t version_a, version_b;
};

// The cheapest one is the first element of the heap
static
int32 vox_lowpoly_collapse_compare(const void* a, const void* b)
{
    const VoxLowPolyCollapse* const first = (const VoxLowPolyCollapse *) a;
    const VoxLowPolyCollapse* const second = (const VoxLowPolyCollapse *) b;
    if (first->cost != second->cost) {
        return first->cost < second->cost ? 1 : -1;
    }

    return first->a != second->a ? second->a - first->a : second->b - first->b;
}

/**
 * Collapses edges as long as the surface stays close to the original one
 *
 * @param BufferMemory*     memory      Memory
 * @param VoxLowPolyMesh*   mesh        Surface (positions + kinds are updated)
 * @param VoxLowPolyFacet*  facets      Triangles of a closed surface (updated)
 * @param int32_t           facet_count Number of triangles
 * @param double            tolerance   Allowed error [voxels]
 *
 * @return void
 */
static
void vox_lowpoly_simplify(
    BufferMemory* memory, VoxLowPolyMesh* mesh, VoxLowPolyFacet* facets, int32_t facet_count, double tolerance
)
{
    // The heap has space for twice the number of edges, the outdated elements are removed if it is full
    const size_t count = (size_t) mesh->vertex_count;
    const size_t corner_count = (size_t) facet_count * 3;
    vox_memory_commit(
        memory,
        (count * 2 + corner_count + (size_t) facet_count * 4) * sizeof(int32_t)
            + count * (sizeof(VoxLowPolyQuadric) + sizeof(uint32_t)) + (corner_count + 1) * sizeof(VoxLowPolyCollapse)
    );
    byte* const head = memory->head;
    double* const positions = mesh->positions;
    uint8_t* const kinds = mesh->kinds;

    // Triangles of a vertex: list of corners (triangle * 3 + 0 to 2), -1 = end
    int32_t* const users = (int32_t *) memory_get(memory, count * sizeof(int32_t));
    int32_t* const last_users = (int32_t *) memory_get(memory, count * sizeof(int32_t));
    int32_t* const next_users = (int32_t *) memory_get(memory, corner_count * sizeof(int32_t));
    VoxLowPolyQuadric* const quadrics = (VoxLowPolyQuadric *) memory_get(memory, count * sizeof(VoxLowPolyQuadric));
    uint32_t* const versions = (uint32_t *) memory_get(memory, count * sizeof(uint32_t));
    memset(quadrics, 0, count * sizeof(VoxLowPolyQuadric));
    memset(versions, 0, count * sizeof(uint32_t));
    for (size_t i = 0; i < count; ++i) {
        users[i] = -1;
        last_users[i] = -1;
    }
    const auto user_add = [&](int32_t vertex, int32_t corner) {
        next_users[corner] = -1;
        if (users[vertex] < 0) {
            users[vertex] = corner;
        } else {
            next_users[last_users[vertex]] = corner;
        }
        last_users[vertex] = corner;
    };
    const auto user_remove = [&](int32_t vertex, int32_t corner) {
        int32_t before = -1;
        for (int32_t c = users[vertex]; c != corner; c = next_users[c]) {
            before = c;
        }
        if (before < 0) {
            users[vertex] = next_users[corner];
        } else {
            next_users[before] = next_users[corner];
        }
        if (last_users[vertex] == corner) {
            last_users[vertex] = before;
        }
    };
    const auto position = [&](int32_t i) { return positions + (size_t) i * 3; };

    // Region on the other side of the edge a -> b, the neighbor has the edge b -> a
    const auto region_behind = [&](int32_t a, int32_t b) {
        for (int32_t c = users[a]; c >= 0; c = next_users[c]) {
            const VoxLowPolyFacet& facet = facets[c / 3];
            for (int32_t i = 0; i < 3; ++i) {
                if (facet.vertices[i] == b && facet.vertices[(i + 1) % 3] == a) {
                    return facet.region;
                }
            }
        }
        return -1;
    };

    for (int32_t c = 0; c < (int32_t) corner_count; ++c) {
        user_add(facets[c / 3].vertices[c % 3], c);
    }
    for (int32_t f = 0; f < facet_count; ++f) {
        const VoxLowPolyFacet& facet = facets[f];
        double normal[3];
        vox_lowpoly_normal(position(facet.vertices[0]), position(facet.vertices[1]), position(facet.vertices[2]), normal);
        const double length = sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
        if (length < 1.0e-9) {
            continue;
        }
        for (double& value : normal) {
            value /= length;
        }
        const double* const p = position(facet.vertices[0]);
        for (int32_t i = 0; i < 3; ++i) {
            VoxLowPolyQuadric& quadric = quadrics[facet.vertices[i]];
            quadric.add(normal, -(normal[0] * p[0] + normal[1] * p[1] + normal[2] * p[2]), length / 6.0);
            quadric.area += length / 6.0;

            // Border between colors: plane through the edge, perpendicular to the triangle
            const int32_t a = facet.vertices[i];
            const int32_t b = facet.vertices[(i + 1) % 3];
            if (region_behind(a, b) == facet.region) {
                continue;
            }
            const double* const pa = position(a);
            const double* const pb = position(b);
            const double e[3] = { pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
            double side[3] = {
                e[1] * normal[2] - e[2] * normal[1], e[2] * normal[0] - e[0] * normal[2], e[0] * normal[1] - e[1] * normal[0]
            };
            const double edge = sqrt(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);
            if (edge < 1.0e-9) {
                continue;
            }
            for (double& value : side) {
                value /= edge;
            }
            const double distance = -(side[0] * pa[0] + side[1] * pa[1] + side[2] * pa[2]);
            quadrics[a].add(side, distance, 0.5 * VOX_LOWPOLY_BORDER * edge);
            quadrics[b].add(side, distance, 0.5 * VOX_LOWPOLY_BORDER * edge);
        }
    }

    const double max_costs[3] = {
        tolerance * tolerance,
        VOX_LOWPOLY_ERROR_HARD * VOX_LOWPOLY_ERROR_HARD,
        VOX_LOWPOLY_ERROR_CORNER * VOX_LOWPOLY_ERROR_CORNER
    };
    Heap queue;
    heap_init(&queue, memory, sizeof(VoxLowPolyCollapse), corner_count, vox_lowpoly_collapse_compare);
    const auto target = [&](int32_t a, int32_t b, double out[3]) {
        VoxLowPolyQuadric quadric = quadrics[a];
        quadric.add(quadrics[b]);
        const double* const pa = position(a);
        const double* const pb = position(b);
        const double middle[3] = { 0.5 * (pa[0] + pb[0]), 0.5 * (pa[1] + pb[1]), 0.5 * (pa[2] + pb[2]) };
        quadric.solve(middle, out);

        // Almost flat: the best position can be far away
        double distance = 0.0;
        double length = 0.0;
        for (int32_t i = 0; i < 3; ++i) {
            distance += (out[i] - middle[i]) * (out[i] - middle[i]);
            length += (pa[i] - pb[i]) * (pa[i] - pb[i]);
        }
        if (!(distance <= length + 1.0)) {
            const double error_a = quadric.error(pa);
            const double error_b = quadric.error(pb);
            const double error_middle = quadric.error(middle);
            const double* const best = error_a <= error_b && error_a <= error_middle ? pa : error_b <= error_middle ? pb : middle;
            memcpy(out, best, 3 * sizeof(double));
        }

        // Short edges first if several ones are equal
        return quadric.error(out) + 1.0e-7 * length;
    };
    const auto push = [&](int32_t a, int32_t b) {
        if (a > b) {
            const int32_t temp = a;
            a = b;
            b = temp;
        }
        double out[3];
        const double cost = target(a, b, out);
        if (cost > max_costs[oms_max(kinds[a], kinds[b])]) {
            return;
        }

        if (queue.size >= queue.capacity) {
            const VoxLowPolyCollapse* const elements = (const VoxLowPolyCollapse *) queue.elements;
            const uint64 size = queue.size;
            queue.size = 0;
            for (uint64 i = 0; i < size; ++i) {
                const VoxLowPolyCollapse element = elements[i];
                if (versions[element.a] == element.version_a && versions[element.b] == element.version_b) {
                    heap_push(&queue, &element);
                }
            }
        }
        const VoxLowPolyCollapse collapse = { cost, a, b, versions[a], versions[b] };
        heap_push(&queue, &collapse);
    };
    for (int32_t f = 0; f < facet_count; ++f) {
        const VoxLowPolyFacet& facet = facets[f];
        for (int32_t i = 0; i < 3; ++i) {
            if (facet.vertices[i] < facet.vertices[(i + 1) % 3]) {
                push(facet.vertices[i], facet.vertices[(i + 1) % 3]);
            }
        }
    }

    // Sorted vertices around a vertex
    const auto neighbors = [&](int32_t vertex, ArrayVector<int32_t>* out) {
        array_vector_reset(out);
        for (int32_t c = users[vertex]; c >= 0; c = next_users[c]) {
            for (const int32_t other : facets[c / 3].vertices) {
                int32_t i = out->count;
                while (i > 0 && out->elements[i - 1] > other) {
                    --i;
                }
                if (other == vertex || (i > 0 && out->elements[i - 1] == other)) {
                    continue;
                }
                memmove(out->elements + i + 1, out->elements + i, (size_t) (out->count - i) * sizeof(int32_t));
                out->elements[i] = other;
                ++out->count;
            }
        }
    };
    const auto is_border = [&](int32_t vertex) {
        for (int32_t c = users[vertex]; c >= 0; c = next_users[c]) {
            if (facets[c / 3].region != facets[users[vertex] / 3].region) {
                return true;
            }
        }

        return false;
    };

    ArrayVector<int32_t> around_a;
    ArrayVector<int32_t> around_b;
    array_vector_init(&around_a, memory, facet_count * 2);
    array_vector_init(&around_b, memory, facet_count * 2);
    while (queue.size) {
        VoxLowPolyCollapse collapse;
        heap_pop(&queue, &collapse);
        const int32_t a = collapse.a;
        const int32_t b = collapse.b;
        if (versions[a] != collapse.version_a || versions[b] != collapse.version_b) {
            continue;
        }

        // The surface has to stay closed: only the two triangles of the edge disappear
        neighbors(a, &around_a);
        neighbors(b, &around_b);
        int32_t common = 0;
        for (int32_t i = 0, k = 0; i < around_a.count && k < around_b.count;) {
            const int32_t difference = around_a.elements[i] - around_b.elements[k];
            common += difference == 0;
            i += difference <= 0;
            k += difference >= 0;
        }
        if (common != 2 || around_a.count + around_b.count <= 7) {
            continue;
        }

        // A narrow stripe must not be closed
        if (region_behind(a, b) == region_behind(b, a) && is_border(a) && is_border(b)) {
            continue;
        }

        double out[3];
        target(a, b, out);
        bool is_valid = true;
        for (int32_t side = 0; side < 2 && is_valid; ++side) {
            const int32_t vertex = side ? b : a;
            const int32_t removed = side ? a : b;
            for (int32_t c = users[vertex]; c >= 0; c = next_users[c]) {
                const int32_t* const v = facets[c / 3].vertices;
                if (v[0] == removed || v[1] == removed || v[2] == removed) {
                    continue;
                }
                double before[3];
                double after[3];
                vox_lowpoly_normal(position(v[0]), position(v[1]), position(v[2]), before);
                vox_lowpoly_normal(
                    v[0] == vertex ? out : position(v[0]), v[1] == vertex ? out : position(v[1]),
                    v[2] == vertex ? out : position(v[2]), after
                );
                const double dot = before[0] * after[0] + before[1] * after[1] + before[2] * after[2];
                const double l0 = sqrt(before[0] * before[0] + before[1] * before[1] + before[2] * before[2]);
                const double l1 = sqrt(after[0] * after[0] + after[1] * after[1] + after[2] * after[2]);
                if (l1 < 1.0e-3 || (l0 > 1.0e-6 && dot < 0.3 * l0 * l1)) {
                    is_valid = false;
                    break;
                }
            }
        }
        if (!is_valid) {
            continue;
        }

        memcpy(position(a), out, sizeof(out));
        quadrics[a].add(quadrics[b]);
        kinds[a] = oms_max(kinds[a], kinds[b]);
        for (int32_t c = users[b]; c >= 0;) {
            const int32_t next = next_users[c];
            VoxLowPolyFacet& facet = facets[c / 3];
            if (facet.vertices[0] == a || facet.vertices[1] == a || facet.vertices[2] == a) {
                facet.is_alive = false;
                for (int32_t i = 0; i < 3; ++i) {
                    if (facet.vertices[i] != b) {
                        user_remove(facet.vertices[i], c / 3 * 3 + i);
                    }
                }
            } else {
                facet.vertices[c % 3] = a;
                user_add(a, c);
            }
            c = next;
        }
        users[b] = -1;
        last_users[b] = -1;
        ++versions[a];
        ++versions[b];

        neighbors(a, &around_a);
        for (int32_t i = 0; i < around_a.count; ++i) {
            push(a, around_a.elements[i]);
        }
    }
    memory_rewind(memory, head);
}

/**
 * Creates the low poly surface
 *
 * @param BufferMemory*                     memory      Memory, contains the triangles
 * @param VoxLowPolyInput                   in          Voxels
 * @param ArrayVector<VoxLowPolyTriangle>*  triangles   Output: visible triangles
 *
 * @return void
 */
static
void vox_lowpoly_create(BufferMemory* memory, VoxLowPolyInput in, ArrayVector<VoxLowPolyTriangle>* triangles)
{
    // Voxels without the small details
    const size_t volume = (size_t) in.size[0] * (size_t) in.size[1] * (size_t) in.size[2];
    vox_memory_commit(memory, volume * 2);
    uint8_t* const colors = (uint8_t *) memory_get(memory, volume);
    uint8_t* const layers = (uint8_t *) memory_get(memory, volume);
    memcpy(colors, in.colors, volume);
    memcpy(layers, in.layers, volume);
    vox_lowpoly_clean(in, colors, layers);
    in.colors = colors;
    in.layers = layers;

    // Number of faces, 0 = the body doesn't exist
    int32_t face_counts[VOX_LOWPOLY_BODIES_MAX] = {};
    for (size_t i = 0; i < volume; ++i) {
        if (colors[i] && in.bodies[i] != VOX_LOWPOLY_NONE) {
            face_counts[in.bodies[i]] = 1;
        }
    }
    int32_t face_count = 0;
    for (int32_t body = 0; body < VOX_LOWPOLY_BODIES_MAX; ++body) {
        if (face_counts[body]) {
            face_counts[body] = vox_lowpoly_face_count(in, body, VOX_LOWPOLY_BODY);
            face_count += face_counts[body];
        }
    }
    vox_memory_commit(memory, ((size_t) face_count * 2 + 1) * sizeof(VoxLowPolyTriangle));
    array_vector_init(triangles, memory, face_count * 2 + 1);

    const double size = (double) oms_max(in.size[0], oms_max(in.size[1], in.size[2]));
    const double tolerance = oms_min(oms_max(size * VOX_LOWPOLY_ERROR_SIZE, VOX_LOWPOLY_ERROR_MIN), VOX_LOWPOLY_ERROR_MAX);

    // The second body of an outline is the glass
    for (int32_t outline = 0; outline < VOX_LOWPOLY_GLASS; ++outline) {
        byte* const outline_head = memory->head;

        // Position of the corners that are part of the common surface
        VoxLowPolyMesh shape = {};
        int32_t* shape_vertices = NULL;
        const int32_t w = in.size[0] + 1;
        const int32_t h = in.size[1] + 1;
        const auto corner_index = [&](const int32_t p[3]) {
            return (size_t) p[0] + (size_t) w * ((size_t) p[1] + (size_t) h * (size_t) p[2]);
        };
        if (face_counts[outline] && face_counts[outline | VOX_LOWPOLY_GLASS]) {
            const int32_t shape_faces = vox_lowpoly_face_count(in, outline, VOX_LOWPOLY_OUTLINE);
            vox_lowpoly_surface(memory, in, outline, VOX_LOWPOLY_OUTLINE, shape_faces, &shape);
            vox_lowpoly_edges(memory, &shape);
            vox_lowpoly_smooth(memory, &shape, NULL);

            // First vertex of a corner of the grid, -1 = none
            const size_t corner_count = (size_t) w * (size_t) h * (size_t) (in.size[2] + 1);
            vox_memory_commit(memory, corner_count * sizeof(int32_t));
            shape_vertices = (int32_t *) memory_get(memory, corner_count * sizeof(int32_t));
            memset(shape_vertices, 0xFF, corner_count * sizeof(int32_t));
            for (int32_t i = shape.vertex_count - 1; i >= 0; --i) {
                shape_vertices[corner_index(shape.origins + (size_t) i * 3)] = i;
            }
        }

        for (int32_t glass = 0; glass < 2; ++glass) {
            const int32_t body = outline | (glass ? VOX_LOWPOLY_GLASS : 0);
            if (!face_counts[body]) {
                continue;
            }

            byte* const head = memory->head;
            VoxLowPolyMesh mesh = {};
            vox_lowpoly_surface(memory, in, body, VOX_LOWPOLY_BODY, face_counts[body], &mesh);
            vox_lowpoly_edges(memory, &mesh);

            // Fixed vertices, region per face, triangles
            const int32_t facet_count = mesh.face_count * 2;
            vox_memory_commit(
                memory,
                (size_t) mesh.vertex_count + (size_t) mesh.face_count * sizeof(int32_t)
                    + (size_t) facet_count * sizeof(VoxLowPolyFacet)
            );
            bool* const fixed = shape_vertices ? (bool *) memory_get(memory, (size_t) mesh.vertex_count) : NULL;
            for (int32_t i = 0; i < mesh.vertex_count && fixed; ++i) {
                const int32_t vertex = shape_vertices[corner_index(mesh.origins + (size_t) i * 3)];
                fixed[i] = vertex >= 0;
                if (fixed[i]) {
                    memcpy(mesh.positions + (size_t) i * 3, shape.positions + (size_t) vertex * 3, 3 * sizeof(double));
                }
            }
            vox_lowpoly_smooth(memory, &mesh, fixed);

            int32_t* const regions = (int32_t *) memory_get(memory, (size_t) mesh.face_count * sizeof(int32_t));
            VoxLowPolyFacet* const facets = (VoxLowPolyFacet *) memory_get(memory, (size_t) facet_count * sizeof(VoxLowPolyFacet));
            const VoxLowPolyRegion* const region_list = vox_lowpoly_regions(memory, in, mesh, regions);

            const auto distance = [&](int32_t a, int32_t b) {
                double sum = 0.0;
                for (size_t k = 0; k < 3; ++k) {
                    const double d = mesh.positions[(size_t) a * 3 + k] - mesh.positions[(size_t) b * 3 + k];
                    sum += d * d;
                }

                return sum;
            };
            for (int32_t f = 0; f < mesh.face_count; ++f) {
                const int32_t* const c = mesh.faces[f].corners;
                const int32_t shift = distance(c[0], c[2]) <= distance(c[1], c[3]) + 1.0e-9 ? 0 : 1;
                facets[f * 2] = { { c[shift], c[1 + shift], c[2 + shift] }, regions[f], true };
                facets[f * 2 + 1] = { { c[shift], c[2 + shift], c[(3 + shift) % 4] }, regions[f], true };
            }
            vox_lowpoly_simplify(memory, &mesh, facets, facet_count, tolerance);

            for (int32_t f = 0; f < facet_count; ++f) {
                const VoxLowPolyFacet& facet = facets[f];
                const VoxLowPolyRegion& region = region_list[facet.region];
                if (!facet.is_alive || !region.is_visible()) {
                    continue;
                }
                VoxLowPolyTriangle triangle;
                for (int32_t i = 0; i < 3; ++i) {
                    memcpy(triangle.position[i], mesh.positions + (size_t) facet.vertices[i] * 3, sizeof(triangle.position[i]));
                }
                triangle.color = region.first_color;
                triangle.layer = region.layer();
                double normal[3];
                vox_lowpoly_normal(triangle.position[0], triangle.position[1], triangle.position[2], normal);
                if (normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2] > 1.0e-10) {
                    array_vector_insert(triangles, triangle);
                }
            }
            memory_rewind(memory, head);
        }
        memory_rewind(memory, outline_head);
    }
}

#endif
