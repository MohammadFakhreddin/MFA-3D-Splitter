#include "color_slices.h"

#include "bambu_paint.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

enum
{
    MAX_RESOLUTION = 256,
    MAX_LINE = MAX_RESOLUTION + 2
};
static const double centers[3] = {0.500001, 0.500003, 0.500007};

typedef struct
{
    int dimensions[3];
    size_t strides[3], count;
    double origin[3], pitch;
    uint8_t *labels;
    size_t open_rays[3];
} Volume;

static bool initialize_grid(Volume *grid, PaintedMesh *mesh, int resolution)
{
    PaintPoint min = mesh->vertices[0], max = min;
    for (size_t i = 1; i < mesh->vertex_count; ++i)
        for (int a = 0; a < 3; ++a)
        {
            min.xyz[a] = fmin(min.xyz[a], mesh->vertices[i].xyz[a]);
            max.xyz[a] = fmax(max.xyz[a], mesh->vertices[i].xyz[a]);
        }
    double longest = 0;
    for (int a = 0; a < 3; ++a)
    {
        double extent = max.xyz[a] - min.xyz[a];
        if (extent <= 0 || !isfinite(extent))
            return false;
        longest = fmax(longest, extent);
    }
    grid->pitch = longest / resolution;
    if (grid->pitch <= 0)
        return false;
    grid->count = 1;
    for (int a = 0; a < 3; ++a)
    {
        grid->origin[a] = min.xyz[a] - grid->pitch;
        grid->dimensions[a] = (int)fmin(resolution, ceil((max.xyz[a] - min.xyz[a]) / grid->pitch)) + 2;
        grid->strides[a] = grid->count;
        grid->count *= (size_t)grid->dimensions[a];
        for (size_t i = 0; i < mesh->vertex_count; ++i)
            mesh->vertices[i].xyz[a] = 1 + (mesh->vertices[i].xyz[a] - min.xyz[a]) / grid->pitch;
    }
    return true;
}

static bool trace_axis(const Volume *grid, const PaintedMesh *mesh, int axis, uint8_t *crossings, uint8_t *seeds,
                       float *seed_error)
{
    int u_axis = (axis + 1) % 3, v_axis = (axis + 2) % 3;
    for (size_t i = 0; i < mesh->triangle_count; ++i)
    {
        const uint32_t *indices = mesh->triangles[i].m_Indices;
        if (indices[0] >= mesh->vertex_count || indices[1] >= mesh->vertex_count || indices[2] >= mesh->vertex_count)
            return false;
        const double *a = mesh->vertices[indices[0]].xyz, *b = mesh->vertices[indices[1]].xyz,
                     *c = mesh->vertices[indices[2]].xyz;
        double bu = b[u_axis] - a[u_axis], bv = b[v_axis] - a[v_axis];
        double cu = c[u_axis] - a[u_axis], cv = c[v_axis] - a[v_axis];
        double determinant = bu * cv - bv * cu;
        if (fabs(determinant) <= 1e-13)
            continue;

        int lo_u = (int)ceil(fmin(a[u_axis], fmin(b[u_axis], c[u_axis])) - centers[u_axis]);
        int hi_u = (int)floor(fmax(a[u_axis], fmax(b[u_axis], c[u_axis])) - centers[u_axis]);
        int lo_v = (int)ceil(fmin(a[v_axis], fmin(b[v_axis], c[v_axis])) - centers[v_axis]);
        int hi_v = (int)floor(fmax(a[v_axis], fmax(b[v_axis], c[v_axis])) - centers[v_axis]);
        for (int y = lo_v; y <= hi_v; ++y)
            for (int x = lo_u; x <= hi_u; ++x)
            {
                double dx = x + centers[u_axis] - a[u_axis], dy = y + centers[v_axis] - a[v_axis];
                double u = (dx * cv - dy * cu) / determinant;
                double v = (bu * dy - bv * dx) / determinant;
                if (u < 0 || v < 0 || u + v > 1)
                    continue;
                double depth = a[axis] + u * (b[axis] - a[axis]) + v * (c[axis] - a[axis]);
                int voxel = (int)floor(depth);
                int after = (int)floor(depth - centers[axis]) + 1;
                if (voxel < 0 || after < 0 || voxel >= grid->dimensions[axis] || after >= grid->dimensions[axis])
                    return false;
                size_t start = (size_t)x * grid->strides[u_axis] + (size_t)y * grid->strides[v_axis];
                crossings[start + (size_t)after * grid->strides[axis]] ^= 1;
                size_t seed = start + (size_t)voxel * grid->strides[axis];
                float distance = (float)fabs(depth - voxel - centers[axis]);
                if (distance < seed_error[seed])
                {
                    uint8_t slot = sample_paint(&mesh->trees[mesh->paint_ids[i]], u, v);
                    if (!slot)
                        return false;
                    seed_error[seed] = distance;
                    seeds[seed] = slot;
                }
            }
    }
    return true;
}

static void vote_on_rays(Volume *grid, int axis, uint8_t *crossings, uint8_t *votes, uint8_t *valid)
{
    int u_axis = (axis + 1) % 3, v_axis = (axis + 2) % 3;
    size_t stride = grid->strides[axis];
    for (int y = 0; y < grid->dimensions[v_axis]; ++y)
        for (int x = 0; x < grid->dimensions[u_axis]; ++x)
        {
            size_t first = (size_t)x * grid->strides[u_axis] + (size_t)y * grid->strides[v_axis];
            uint8_t parity = 0;
            for (int i = 0; i < grid->dimensions[axis]; ++i)
            {
                size_t index = first + (size_t)i * stride;
                parity ^= crossings[index];
                crossings[index] = parity;
            }
            if (parity)
            {
                ++grid->open_rays[axis];
                continue;
            }
            for (int i = 0; i < grid->dimensions[axis]; ++i)
            {
                size_t index = first + (size_t)i * stride;
                votes[index] += crossings[index];
                ++valid[index];
            }
        }
}

// Apply the lower envelope of (q - site)^2 + previousDistance along one line.
// Three passes give exact squared Euclidean distances between sampled voxels.
static void distance_line(size_t first, size_t stride, int count, const uint32_t *input, uint32_t *output,
                          const uint8_t *input_slots, uint8_t *output_slots)
{
    int sites[MAX_LINE];
    double cuts[MAX_LINE + 1];
    int last = -1;
    for (int q = 0; q < count; ++q)
    {
        uint32_t d = input[first + (size_t)q * stride];
        if (d == UINT32_MAX)
            continue;
        double cut = -INFINITY;
        while (last >= 0)
        {
            int p = sites[last];
            cut = ((double)d + q * q - input[first + (size_t)p * stride] - p * p) / (2 * (q - p));
            if (cut > cuts[last])
                break;
            --last;
        }
        ++last;
        sites[last] = q;
        cuts[last] = last == 0 ? -INFINITY : cut;
        cuts[last + 1] = INFINITY;
    }

    int active = 0;
    for (int q = 0; q < count; ++q)
    {
        size_t index = first + (size_t)q * stride;
        if (last < 0)
        {
            output[index] = UINT32_MAX;
            output_slots[index] = 0;
            continue;
        }
        while (cuts[active + 1] < q)
            ++active;
        int p = sites[active], delta = q - p;
        size_t source = first + (size_t)p * stride;
        output[index] = input[source] + (uint32_t)(delta * delta);
        output_slots[index] = input_slots[source];
    }
}

static bool assign_slots(Volume *grid, uint8_t *seeds, double depth, uint8_t base_slot)
{
    uint32_t *distances = malloc(grid->count * sizeof(*distances));
    uint32_t *scratch = malloc(grid->count * sizeof(*scratch));
    uint8_t *slots_scratch = malloc(grid->count);
    bool ok = distances && scratch && slots_scratch;
    if (ok)
    {
        for (size_t i = 0; i < grid->count; ++i)
            distances[i] = seeds[i] ? 0u : UINT32_MAX;
        uint8_t *slot_source = seeds, *slot_target = slots_scratch;
        for (int a = 0; a < 3; ++a)
        {
            int u = (a + 1) % 3, v = (a + 2) % 3;
            for (int y = 0; y < grid->dimensions[v]; ++y)
                for (int x = 0; x < grid->dimensions[u]; ++x)
                    distance_line((size_t)x * grid->strides[u] + (size_t)y * grid->strides[v], grid->strides[a],
                                  grid->dimensions[a], distances, scratch, slot_source, slot_target);
            uint32_t *swap_distance = distances;
            distances = scratch;
            scratch = swap_distance;
            uint8_t *swap_slot = slot_source;
            slot_source = slot_target;
            slot_target = swap_slot;
        }
        double radius = depth / grid->pitch;
        for (size_t i = 0; i < grid->count; ++i)
            if (grid->labels[i])
                grid->labels[i] = slot_source[i] && distances[i] <= radius * radius ? slot_source[i] : base_slot;
    }
    free(distances);
    free(scratch);
    free(slots_scratch);
    return ok;
}

static bool voxelize(Volume *grid, PaintedMesh *mesh, int resolution, double depth)
{
    if (!initialize_grid(grid, mesh, resolution))
        return false;
    uint8_t *seeds = calloc(grid->count, 1);
    uint8_t *votes = calloc(grid->count, 1);
    uint8_t *valid = calloc(grid->count, 1);
    uint8_t *crossings = malloc(grid->count);
    float *seed_error = malloc(grid->count * sizeof(*seed_error));
    bool ok = seeds && votes && valid && crossings && seed_error;
    if (ok)
    {
        for (size_t i = 0; i < grid->count; ++i)
            seed_error[i] = FLT_MAX;
        for (int axis = 0; axis < 3 && ok; ++axis)
        {
            memset(crossings, 0, grid->count);
            ok = trace_axis(grid, mesh, axis, crossings, seeds, seed_error);
            if (ok)
                vote_on_rays(grid, axis, crossings, votes, valid);
        }
    }
    free(seed_error);
    free(crossings);
    if (ok)
    {
        size_t occupied = 0;
        grid->labels = votes;
        votes = NULL;
        for (size_t i = 0; i < grid->count; ++i)
        {
            grid->labels[i] = grid->labels[i] * 2 > valid[i];
            occupied += grid->labels[i];
        }
        ok = occupied != 0 && assign_slots(grid, seeds, depth, mesh->base_slot);
    }
    free(seeds);
    free(votes);
    free(valid);
    return ok;
}

static bool finish_file(FILE *file)
{
    bool ok = !ferror(file);
    return fclose(file) == 0 && ok;
}

static bool write_volume(const char *path, const Volume *grid, const PaintedMesh *mesh)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return false;
    fprintf(file, "NRRD0004\ntype: uint8\ndimension: 3\nencoding: raw\nsizes: %d %d %d\n", grid->dimensions[0],
            grid->dimensions[1], grid->dimensions[2]);
    fprintf(file, "space dimension: 3\nspace directions: (%.9g,0,0) (0,%.9g,0) (0,0,%.9g)\n", grid->pitch, grid->pitch,
            grid->pitch);
    fprintf(file, "space units: \"mm\" \"mm\" \"mm\"\nspace origin: (%.9g,%.9g,%.9g)\n",
            grid->origin[0] + grid->pitch / 2, grid->origin[1] + grid->pitch / 2, grid->origin[2] + grid->pitch / 2);
    fprintf(file, "base_filament:=%u\n", (unsigned)mesh->base_slot);
    for (unsigned slot = 1; slot < mesh->palette_size; ++slot)
        fprintf(file, "filament_%u_rgb:=#%02x%02x%02x\n", slot, mesh->rgb[slot][0], mesh->rgb[slot][1],
                mesh->rgb[slot][2]);
    fputc('\n', file);
    bool ok = fwrite(grid->labels, 1, grid->count, file) == grid->count;
    return finish_file(file) && ok;
}

static void draw_slice(FILE *file, const Volume *grid, const PaintedMesh *mesh, int axis, int index, int x, int y)
{
    int u = axis == 0 ? 1 : 0, v = axis == 2 ? 1 : 2;
    int columns = grid->dimensions[u], rows = grid->dimensions[v];
    double scale = fmin(214.0 / columns, 208.0 / rows);
    double image_x = x + 8 + (214 - scale * columns) / 2;
    double image_y = y + 8 + (208 - scale * rows) / 2;
    fprintf(file, "<rect x=\"%d\" y=\"%d\" width=\"230\" height=\"246\" rx=\"8\" fill=\"white\"/>\n", x, y);
    fprintf(file, "<rect x=\"%d\" y=\"%d\" width=\"214\" height=\"208\" rx=\"4\" fill=\"#232830\"/>\n", x + 8, y + 8);
    fprintf(file, "<g transform=\"translate(%.4f %.4f) scale(%.5f)\" shape-rendering=\"crispEdges\">\n", image_x,
            image_y, scale);
    for (int row = 0; row < rows; ++row)
    {
        size_t start = (size_t)index * grid->strides[axis] + (size_t)(rows - 1 - row) * grid->strides[v];
        for (int col = 0; col < columns;)
        {
            uint8_t slot = grid->labels[start + (size_t)col * grid->strides[u]];
            int end = col + 1;
            while (end < columns && grid->labels[start + (size_t)end * grid->strides[u]] == slot)
                ++end;
            if (slot)
                fprintf(file, "<rect x=\"%d\" y=\"%d\" width=\"%d\" height=\"1\" fill=\"#%02x%02x%02x\"/>\n", col, row,
                        end - col, mesh->rgb[slot][0], mesh->rgb[slot][1], mesh->rgb[slot][2]);
            col = end;
        }
    }
    fprintf(file, "</g><text x=\"%d\" y=\"%d\" font-size=\"13\">%c = %.2f mm</text>\n", x + 12, y + 235, "XYZ"[axis],
            grid -> origin[axis] + (index + 0.5) * grid -> pitch);
}

static bool write_preview(const char *path, const Volume *grid, const PaintedMesh *mesh, double depth)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return false;
    fputs("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"996\" height=\"655\" viewBox=\"0 0 996 655\">\n"
          "<rect width=\"100%\" height=\"100%\" fill=\"#f1f3f5\"/>\n"
          "<g font-family=\"Segoe UI, sans-serif\" fill=\"#16202a\">\n"
          "<text x=\"20\" y=\"34\" font-size=\"24\" font-weight=\"650\">Filament slice preview</text>\n",
          file);
    fprintf(file,
            "<text x=\"20\" y=\"60\" font-size=\"14\">%.3f mm voxels | %.3g mm paint depth | core uses filament "
            "%u</text>\n",
            grid->pitch, depth, (unsigned)mesh->base_slot);
    for (int i = 0; i < 8; ++i)
    {
        int axis = i < 6 ? 2 : i - 6;
        int slice = i < 6 ? (int)round((0.1 + 0.15 * i) * (grid->dimensions[2] - 3)) + 1 : grid->dimensions[axis] / 2;
        draw_slice(file, grid, mesh, axis, slice, 20 + i % 4 * 242, 82 + i / 4 * 258);
    }
    for (unsigned slot = 1; slot < mesh->palette_size && slot <= 8; ++slot)
    {
        unsigned x = 20 + (slot - 1) * 119;
        fprintf(file,
                "<rect x=\"%u\" y=\"614\" width=\"17\" height=\"17\" fill=\"#%02x%02x%02x\" stroke=\"#585f68\"/>\n", x,
                mesh->rgb[slot][0], mesh->rgb[slot][1], mesh->rgb[slot][2]);
        fprintf(file, "<text x=\"%u\" y=\"627\" font-size=\"13\">Filament %u</text>\n", x + 24, slot);
    }
    fputs("</g></svg>\n", file);
    return finish_file(file);
}

static bool make_directories(const char *directory)
{
    char path[4096];
    size_t size = strlen(directory);
    if (!size || size >= sizeof(path))
        return false;
    memcpy(path, directory, size + 1);
    for (size_t i = 1; i <= size; ++i)
    {
        if (path[i] != '\0' && path[i] != '/' && path[i] != '\\')
            continue;
        if (path[i - 1] == ':' || path[i - 1] == '/' || path[i - 1] == '\\')
            continue;
        char separator = path[i];
        path[i] = '\0';
#ifdef _WIN32
        int result = _mkdir(path);
#else
        int result = mkdir(path, 0777);
#endif
        if (result != 0 && errno != EEXIST)
            return false;
        path[i] = separator;
    }
    return true;
}

int run_color_slices(int argc, char **argv, const char *default_path)
{
    const char *input = NULL;
    const char *directory = "build/color-slices";
    int resolution = 160;
    double depth = 2;
    for (int i = 0; i < argc; ++i)
    {
        const char *arg = argv[i];
        if (strcmp(arg, "--output") == 0 && i + 1 < argc)
            directory = argv[++i];
        else if (strcmp(arg, "--resolution") == 0 && i + 1 < argc)
        {
            char *end;
            long value = strtol(argv[++i], &end, 10);
            if (*end || value < 16 || value > MAX_RESOLUTION)
                goto usage;
            resolution = (int)value;
        }
        else if (strcmp(arg, "--paint-depth") == 0 && i + 1 < argc)
        {
            char *end;
            depth = strtod(argv[++i], &end);
            if (*end || !isfinite(depth) || depth <= 0)
                goto usage;
        }
        else if (arg[0] != '-' && !input)
            input = arg;
        else
            goto usage;
    }

    PaintedMesh mesh = {0};
    Volume volume = {0};
    bool ok = load_painted_mesh(input ? input : default_path, &mesh);
    if (ok && !(ok = voxelize(&volume, &mesh, resolution, depth)))
        fputs("Color slices: could not sample the solid mesh\n", stderr);
    if (ok)
    {
        char slices[4096], labels[4096];
        int a = snprintf(slices, sizeof(slices), "%s/slices.svg", directory);
        int b = snprintf(labels, sizeof(labels), "%s/volume.nrrd", directory);
        ok = a > 0 && (size_t)a < sizeof(slices) && b > 0 && (size_t)b < sizeof(labels) &&
            make_directories(directory) && write_preview(slices, &volume, &mesh, depth) &&
            write_volume(labels, &volume, &mesh);
        if (!ok)
            fputs("Color slices: could not write the preview or label volume\n", stderr);
        else if (volume.open_rays[0] || volume.open_rays[1] || volume.open_rays[2])
            fprintf(stderr, "Color slices: ignored open rays along X/Y/Z (%zu/%zu/%zu)\n", volume.open_rays[0],
                    volume.open_rays[1], volume.open_rays[2]);
    }
    free(volume.labels);
    free_painted_mesh(&mesh);
    return ok ? 0 : 1;

usage:
    fputs("Usage: Mfa3dSplitter --color-slices [file.3mf] [--output dir] [--resolution 16-256] [--paint-depth mm]\n",
          stderr);
    return 2;
}
