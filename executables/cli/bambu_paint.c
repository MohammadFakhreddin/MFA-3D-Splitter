#include "bambu_paint.h"
#include "color_slices.h"

#include <ctype.h>
#include <expat.h>
#include <lib3mf.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zip.h>

enum
{
    MAX_PAINT = 4096,
    PAINT_BUCKETS = 2 * MAX_PAINT
};

typedef struct
{
    double uv[2];
} Point2;

typedef struct
{
    const char *code;
    size_t position;
    const PaintedMesh *mesh;
    PaintTree *tree;
} Decoder;

static int hex_digit(char ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F')
        return ch - 'A' + 10;
    return -1;
}

static int next_digit(Decoder *decoder)
{
    return decoder->position ? hex_digit(decoder->code[--decoder->position]) : -1;
}

static Point2 midpoint(Point2 a, Point2 b) { return (Point2){{(a.uv[0] + b.uv[0]) * 0.5, (a.uv[1] + b.uv[1]) * 0.5}}; }

static bool decode_branch(Decoder *decoder, const Point2 vertices[3], unsigned depth)
{
    int token = next_digit(decoder);
    if (token < 0 || depth > 64)
        return false;
    int splits = token & 3;
    int rotation = token >> 2;
    if (splits == 0)
    {
        unsigned slot = (unsigned)rotation;
        if (slot == 3)
        {
            int digit;
            do
            {
                digit = next_digit(decoder);
                if (digit < 0 || (slot += (unsigned)digit) >= decoder->mesh->palette_size)
                    return false;
            }
            while (digit == 15);
        }
        if (slot >= decoder->mesh->palette_size)
            return false;
        PaintLeaf *leaf = &decoder->tree->leaves[decoder->tree->leaf_count++];
        for (int i = 0; i < 3; ++i)
            memcpy(leaf->uv[i], vertices[i].uv, sizeof(vertices[i].uv));
        leaf->slot = slot ? (uint8_t)slot : decoder->mesh->base_slot;
        return true;
    }

    if (rotation == 3 || (splits == 3 && rotation != 0))
        return false;
    Point2 a = vertices[rotation], b = vertices[(rotation + 1) % 3], c = vertices[(rotation + 2) % 3];
    Point2 ab = midpoint(a, b), bc = midpoint(b, c), ca = midpoint(c, a);
    if (splits == 1)
    {
        const Point2 children[2][3] = {{a, b, bc}, {bc, c, a}};
        return decode_branch(decoder, children[1], depth + 1) && decode_branch(decoder, children[0], depth + 1);
    }
    if (splits == 2)
    {
        const Point2 children[3][3] = {{a, ab, ca}, {ab, b, ca}, {b, c, ca}};
        for (int i = 2; i >= 0; --i)
            if (!decode_branch(decoder, children[i], depth + 1))
                return false;
        return true;
    }
    const Point2 children[4][3] = {{a, ab, ca}, {ab, b, bc}, {bc, c, ca}, {ab, bc, ca}};
    for (int i = 3; i >= 0; --i)
        if (!decode_branch(decoder, children[i], depth + 1))
            return false;
    return true;
}

static bool decode_paint(const char *code, const PaintedMesh *mesh, PaintTree *tree)
{
    if (!code[0])
    {
        tree->flat_slot = mesh->base_slot;
        return true;
    }
    size_t length = strlen(code);
    if (length > 512 || !(tree->leaves = malloc(length * sizeof(*tree->leaves))))
        return false;
    Decoder decoder = {code, length, mesh, tree};
    const Point2 root[3] = {{{0, 0}}, {{1, 0}}, {{0, 1}}};
    if (!decode_branch(&decoder, root, 0) || decoder.position != 0)
        return false;
    uint8_t slot = tree->leaves[0].slot;
    for (size_t i = 1; i < tree->leaf_count; ++i)
        if (tree->leaves[i].slot != slot)
            return true;
    free(tree->leaves);
    tree->leaves = NULL;
    tree->leaf_count = 0;
    tree->flat_slot = slot;
    return true;
}

uint8_t sample_paint(const PaintTree *tree, double u, double v)
{
    if (tree->flat_slot)
        return tree->flat_slot;
    for (size_t i = 0; i < tree->leaf_count; ++i)
    {
        const PaintLeaf *leaf = &tree->leaves[i];
        bool inside = true;
        for (int edge = 0; edge < 3; ++edge)
        {
            const double *a = leaf->uv[edge], *b = leaf->uv[(edge + 1) % 3];
            if ((b[0] - a[0]) * (v - a[1]) - (b[1] - a[1]) * (u - a[0]) < -1e-9)
                inside = false;
        }
        if (inside)
            return leaf->slot;
    }
    return 0;
}

static const char *attribute(const char **attributes, const char *name)
{
    for (; *attributes; attributes += 2)
        if (strcmp(attributes[0], name) == 0)
            return attributes[1];
    return "";
}

static bool id_matches(const char *text, uint32_t id)
{
    char *end;
    if (!isdigit((unsigned char)*text))
        return false;
    return strtoul(text, &end, 10) == id && *end == '\0';
}

static const char *local_name(const char *name)
{
    const char *separator = strrchr(name, '|');
    return separator ? separator + 1 : name;
}

static void XMLCALL reject_doctype(void *context, const char *name, const char *system, const char *public_id,
                                   int internal)
{
    (void)name;
    (void)system;
    (void)public_id;
    (void)internal;
    XML_StopParser(context, XML_FALSE);
}

static bool read_xml(zip_t *archive, const char *path, void *state, XML_StartElementHandler start,
                     XML_EndElementHandler end)
{
    zip_file_t *file = zip_fopen(archive, path, ZIP_FL_ENC_GUESS);
    if (!file)
        return false;
    XML_Parser parser = XML_ParserCreateNS(NULL, '|');
    if (!parser)
    {
        zip_fclose(file);
        return false;
    }
    XML_SetUserData(parser, state);
    XML_UseParserAsHandlerArg(parser);
    XML_SetElementHandler(parser, start, end);
    XML_SetStartDoctypeDeclHandler(parser, reject_doctype);
    char buffer[32 * 1024];
    bool ok = false;
    for (;;)
    {
        zip_int64_t size = zip_fread(file, buffer, sizeof(buffer));
        if (size < 0 || XML_Parse(parser, buffer, (int)size, size == 0) != XML_STATUS_OK)
            break;
        if (size == 0)
        {
            ok = true;
            break;
        }
    }
    XML_ParserFree(parser);
    return zip_fclose(file) == 0 && ok;
}

bool has_bambu_project_settings(const char *path)
{
    zip_t *archive = zip_open(path, ZIP_RDONLY, NULL);
    if (!archive)
        return false;
    bool found = zip_name_locate(archive, "Metadata/project_settings.config", 0) >= 0;
    zip_discard(archive);
    return found;
}

static bool read_palette(zip_t *archive, PaintedMesh *mesh)
{
    const char *path = "Metadata/project_settings.config";
    zip_stat_t stat;
    if (zip_stat(archive, path, 0, &stat) != 0 || stat.size > 4u * 1024 * 1024)
        return false;
    char *json = malloc((size_t)stat.size + 1);
    zip_file_t *file = zip_fopen(archive, path, 0);
    bool ok = false;
    if (json && file && zip_fread(file, json, stat.size) == (zip_int64_t)stat.size)
    {
        json[stat.size] = '\0';
        char *key = strstr(json, "\"filament_colour\"");
        char *value = key ? strchr(key, ':') : NULL;
        if (value)
        {
            ++value;
            while (isspace((unsigned char)*value))
                ++value;
            if (*value == '[')
            {
                ++value;
                mesh->palette_size = 1;
                for (;;)
                {
                    while (isspace((unsigned char)*value))
                        ++value;
                    if (value[0] != '"' || value[1] != '#' || mesh->palette_size == 256)
                        break;
                    char *end = strchr(value + 2, '"');
                    if (!end || (end - value != 8 && end - value != 10))
                        break;
                    unsigned slot = mesh->palette_size++;
                    for (int i = 0; i < 3; ++i)
                    {
                        int hi = hex_digit(value[2 + 2 * i]), lo = hex_digit(value[3 + 2 * i]);
                        if (hi < 0 || lo < 0)
                            goto done;
                        mesh->rgb[slot][i] = (uint8_t)(16 * hi + lo);
                    }
                    value = end + 1;
                    while (isspace((unsigned char)*value))
                        ++value;
                    if (*value != ',')
                    {
                        ok = *value == ']';
                        break;
                    }
                    ++value;
                }
            }
        }
    }
done:
    if (file)
        zip_fclose(file);
    free(json);
    return ok;
}

typedef struct
{
    uint32_t object_id, part_id;
    bool object, part, in_part;
    unsigned object_slot, part_slot;
} ModelSettings;

static void XMLCALL settings_start(void *data, const char *name, const char **attrs)
{
    ModelSettings *s = XML_GetUserData(data);
    name = local_name(name);
    if (strcmp(name, "object") == 0)
        s->object = id_matches(attribute(attrs, "id"), s->object_id);
    else if (strcmp(name, "part") == 0)
    {
        s->in_part = true;
        s->part = s->object && id_matches(attribute(attrs, "id"), s->part_id);
    }
    else if (s->object && strcmp(name, "metadata") == 0 && strcmp(attribute(attrs, "key"), "extruder") == 0)
    {
        unsigned long slot = strtoul(attribute(attrs, "value"), NULL, 10);
        if (slot > 0 && slot < 256)
        {
            if (s->part)
                s->part_slot = (unsigned)slot;
            else if (!s->in_part)
                s->object_slot = (unsigned)slot;
        }
    }
}

static void XMLCALL settings_end(void *data, const char *name)
{
    ModelSettings *s = XML_GetUserData(data);
    name = local_name(name);
    if (strcmp(name, "object") == 0)
        s->object = false;
    if (strcmp(name, "part") == 0)
        s->in_part = s->part = false;
}

typedef struct
{
    PaintedMesh *mesh;
    uint32_t object_id;
    bool selected;
    const char *error;
    size_t triangle;
    char *keys[MAX_PAINT];
    uint16_t buckets[PAINT_BUCKETS];
} PaintXml;

static bool get_paint_id(PaintXml *state, const char *code, uint16_t *id)
{
    uint32_t hash = 2166136261u;
    for (const unsigned char *ch = (const unsigned char *)code; *ch; ++ch)
        hash = (hash ^ *ch) * 16777619u;
    size_t pos = hash % PAINT_BUCKETS;
    while (state->buckets[pos])
    {
        *id = (uint16_t)(state->buckets[pos] - 1);
        if (strcmp(state->keys[*id], code) == 0)
            return true;
        pos = (pos + 1) % PAINT_BUCKETS;
    }
    if (state->mesh->tree_count == MAX_PAINT || strlen(code) > 512)
        return false;
    *id = (uint16_t)state->mesh->tree_count++;
    size_t length = strlen(code) + 1;
    state->keys[*id] = malloc(length);
    if (!state->keys[*id])
        return false;
    memcpy(state->keys[*id], code, length);
    state->buckets[pos] = (uint16_t)(*id + 1);
    return decode_paint(code, state->mesh, &state->mesh->trees[*id]);
}

static void XMLCALL paint_start(void *data, const char *name, const char **attrs)
{
    PaintXml *s = XML_GetUserData(data);
    if (s->error)
        return;
    name = local_name(name);
    if (strcmp(name, "object") == 0)
        s->selected = id_matches(attribute(attrs, "id"), s->object_id);
    if (!s->selected || strcmp(name, "triangle") != 0)
        return;
    if (s->triangle >= s->mesh->triangle_count)
    {
        s->error = "Painted XML and lib3mf disagree on triangle count";
        return;
    }
    const char *indices[] = {"v1", "v2", "v3"};
    for (int i = 0; i < 3; ++i)
    {
        if (!id_matches(attribute(attrs, indices[i]), s->mesh->triangles[s->triangle].m_Indices[i]))
        {
            s->error = "Painted XML and lib3mf disagree on triangle order";
            return;
        }
    }
    if (!get_paint_id(s, attribute(attrs, "paint_color"), &s->mesh->paint_ids[s->triangle++]))
        s->error = "Invalid or unsupported Bambu paint tree";
}

static void XMLCALL paint_end(void *data, const char *name)
{
    PaintXml *s = XML_GetUserData(data);
    if (strcmp(local_name(name), "object") == 0)
        s->selected = false;
}

static void XMLCALL root_relation(void *data, const char *name, const char **attrs)
{
    char *path = XML_GetUserData(data);
    if (strcmp(local_name(name), "Relationship") == 0 &&
        strcmp(attribute(attrs, "Type"), "http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel") == 0)
        snprintf(path, 4096, "%s", attribute(attrs, "Target"));
}

static void prepend_transform(double total[4][3], sLib3MFTransform local)
{
    double product[4][3] = {{0}};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 3; ++j)
        {
            for (int k = 0; k < 3; ++k)
                product[i][j] += local.m_Fields[i][k] * total[k][j];
            if (i == 3)
                product[i][j] += total[i][j];
        }
    memcpy(total, product, sizeof(product));
}

bool load_painted_mesh(const char *path, PaintedMesh *mesh)
{
    Lib3MF_Model model = NULL;
    Lib3MF_Reader reader = NULL;
    Lib3MF_BuildItemIterator items = NULL;
    Lib3MF_BuildItem item = NULL;
    Lib3MF_Object object = NULL;
    Lib3MF_Component component = NULL;
    Lib3MF_PackagePart part = NULL;
    sLib3MFPosition *points = NULL;
    zip_t *archive = NULL;
    const char *error = NULL;
    bool ok = false, flag;
    double transform[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 0}};
    sLib3MFTransform local;
    Lib3MF_uint32 root_id, mesh_id;
    Lib3MF_uint64 vertices, triangles;
    eLib3MFModelUnit unit;
    const double unit_scale[] = {0.001, 1, 10, 25.4, 304.8, 1000};
    char model_path[4096] = "";

#define CHECK(call)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        Lib3MFResult result = (call);                                                                                  \
        if (result != 0)                                                                                               \
        {                                                                                                              \
            fprintf(stderr, "Color slices: %s failed (lib3mf error %d)\n", #call, (int)result);                        \
            goto done;                                                                                                 \
        }                                                                                                              \
    }                                                                                                                  \
    while (0)

    error = "Could not read a Bambu filament_colour palette";
    if (!(archive = zip_open(path, ZIP_RDONLY, NULL)) || !read_palette(archive, mesh))
        goto done;
    error = NULL;
    CHECK(lib3mf_createmodel(&model));
    CHECK(lib3mf_model_queryreader(model, "3mf", &reader));
    CHECK(lib3mf_reader_readfromfile(reader, path));
    CHECK(lib3mf_model_getunit(model, &unit));
    CHECK(lib3mf_model_getbuilditems(model, &items));
    CHECK(lib3mf_builditemiterator_movenext(items, &flag));
    if (!flag)
        goto single_mesh;
    CHECK(lib3mf_builditemiterator_getcurrent(items, &item));
    CHECK(lib3mf_builditemiterator_movenext(items, &flag));
    if (flag)
        goto single_mesh;
    CHECK(lib3mf_builditem_getobjectresource(item, &object));
    CHECK(lib3mf_resource_getmodelresourceid(object, &root_id));
    CHECK(lib3mf_builditem_hasobjecttransform(item, &flag));
    if (flag)
    {
        CHECK(lib3mf_builditem_getobjecttransform(item, &local));
        prepend_transform(transform, local);
    }
    for (int depth = 0;; ++depth)
    {
        CHECK(lib3mf_object_ismeshobject(object, &flag));
        if (flag)
            break;
        CHECK(lib3mf_object_iscomponentsobject(object, &flag));
        if (!flag || depth == 32)
            goto single_mesh;
        Lib3MF_uint32 count;
        CHECK(lib3mf_componentsobject_getcomponentcount(object, &count));
        if (count != 1)
            goto single_mesh;
        CHECK(lib3mf_componentsobject_getcomponent(object, 0, &component));
        CHECK(lib3mf_component_hastransform(component, &flag));
        if (flag)
        {
            CHECK(lib3mf_component_gettransform(component, &local));
            prepend_transform(transform, local);
        }
        lib3mf_release(object);
        object = NULL;
        CHECK(lib3mf_component_getobjectresource(component, &object));
        lib3mf_release(component);
        component = NULL;
    }

    CHECK(lib3mf_resource_getmodelresourceid(object, &mesh_id));
    CHECK(lib3mf_resource_packagepart(object, &part));
    if (part)
    {
        Lib3MF_uint32 length;
        CHECK(lib3mf_packagepart_getpath(part, 0, &length, NULL));
        if (length > sizeof(model_path))
        {
            error = "The 3MF model part path is too long";
            goto done;
        }
        CHECK(lib3mf_packagepart_getpath(part, sizeof(model_path), NULL, model_path));
    }
    if (!model_path[0] || strcmp(model_path, "/") == 0)
        read_xml(archive, "_rels/.rels", model_path, root_relation, NULL);
    CHECK(lib3mf_meshobject_getvertices(object, 0, &vertices, NULL));
    CHECK(lib3mf_meshobject_gettriangleindices(object, 0, &triangles, NULL));
    if (vertices == 0 || triangles == 0 || vertices > SIZE_MAX / sizeof(PaintPoint) ||
        triangles > SIZE_MAX / sizeof(sLib3MFTriangle) || (unsigned)unit >= sizeof(unit_scale) / sizeof(unit_scale[0]))
        goto single_mesh;
    mesh->vertex_count = (size_t)vertices;
    mesh->triangle_count = (size_t)triangles;
    points = malloc((size_t)vertices * sizeof(*points));
    mesh->vertices = malloc((size_t)vertices * sizeof(*mesh->vertices));
    mesh->triangles = malloc((size_t)triangles * sizeof(*mesh->triangles));
    mesh->paint_ids = malloc((size_t)triangles * sizeof(*mesh->paint_ids));
    mesh->trees = calloc(MAX_PAINT, sizeof(*mesh->trees));
    if (!points || !mesh->vertices || !mesh->triangles || !mesh->paint_ids || !mesh->trees)
    {
        error = "Not enough memory for the painted mesh";
        goto done;
    }
    CHECK(lib3mf_meshobject_getvertices(object, vertices, NULL, points));
    CHECK(lib3mf_meshobject_gettriangleindices(object, triangles, NULL, mesh->triangles));
    for (size_t i = 0; i < mesh->vertex_count; ++i)
        for (int j = 0; j < 3; ++j)
        {
            double position = transform[3][j];
            for (int k = 0; k < 3; ++k)
                position += points[i].m_Coordinates[k] * transform[k][j];
            mesh->vertices[i].xyz[j] = position * unit_scale[unit];
            if (!isfinite(mesh->vertices[i].xyz[j]))
                goto single_mesh;
        }

    ModelSettings settings = {0};
    settings.object_id = root_id;
    settings.part_id = mesh_id;
    read_xml(archive, "Metadata/model_settings.config", &settings, settings_start, settings_end);
    unsigned base = settings.part_slot ? settings.part_slot : settings.object_slot;
    mesh->base_slot = (uint8_t)(base ? base : 1);
    if (mesh->base_slot >= mesh->palette_size)
    {
        error = "Base filament is outside the palette";
        goto done;
    }
    PaintXml paint = {0};
    paint.mesh = mesh;
    paint.object_id = mesh_id;
    const char *entry = model_path[0] == '/' ? model_path + 1 : model_path;
    ok = read_xml(archive, entry, &paint, paint_start, paint_end) && !paint.error &&
        paint.triangle == mesh->triangle_count;
    for (size_t i = 0; i < mesh->tree_count; ++i)
        free(paint.keys[i]);
    if (!ok)
        error = paint.error ? paint.error : "Could not match the painted mesh XML";
    goto done;

single_mesh:
    error = "The prototype expects one valid placed mesh";
done:
    if (error)
        fprintf(stderr, "Color slices: %s\n", error);
    if (archive)
        zip_discard(archive);
    free(points);
    Lib3MF_Base handles[] = {part, component, object, item, items, reader, model};
    for (size_t i = 0; i < sizeof(handles) / sizeof(handles[0]); ++i)
        if (handles[i])
            lib3mf_release(handles[i]);
    return ok;
#undef CHECK
}

void free_painted_mesh(PaintedMesh *mesh)
{
    for (size_t i = 0; i < mesh->tree_count; ++i)
        free(mesh->trees[i].leaves);
    free(mesh->trees);
    free(mesh->paint_ids);
    free(mesh->vertices);
    free(mesh->triangles);
}
