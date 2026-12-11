#pragma once

#include <lib3mf_types.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct
{
    double xyz[3];
} PaintPoint;

typedef struct
{
    double uv[3][2];
    uint8_t slot;
} PaintLeaf;

typedef struct
{
    uint8_t flat_slot;
    size_t leaf_count;
    PaintLeaf *leaves;
} PaintTree;

typedef struct
{
    PaintPoint *vertices;
    size_t vertex_count;
    sLib3MFTriangle *triangles;
    size_t triangle_count;
    uint16_t *paint_ids;
    PaintTree *trees;
    size_t tree_count;
    uint8_t rgb[256][3];
    unsigned palette_size;
    uint8_t base_slot;
} PaintedMesh;

bool load_painted_mesh(const char *path, PaintedMesh *mesh);
void free_painted_mesh(PaintedMesh *mesh);
uint8_t sample_paint(const PaintTree *tree, double u, double v);
