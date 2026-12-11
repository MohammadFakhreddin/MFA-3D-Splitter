#include "Volume.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

// Ported from executables/cli/color_slices.c (voxelize, trace_axis, vote_on_rays, distance_line, assign_slots).
// The algorithms are unchanged; what differs: labels are 16-bit, the grid keeps 2 voxels of padding, and the nearest
// seed label is kept for every voxel (outside ones too) so the per-color cutters reach past the outer surface.

namespace mfa::split
{
    namespace
    {
        constexpr int Padding = 2;
        constexpr std::size_t MaxVoxels = 160'000'000; // ~2 GB of working memory at the peak
        // Ray positions sit a hair off the voxel centers so rays never pass exactly through mesh vertices or edges.
        constexpr double RayCenters[3] = {0.500001, 0.500003, 0.500007};
        constexpr std::uint32_t Far = (std::numeric_limits<std::uint32_t>::max)();

        // Casts one ray per voxel column along `axis` through every triangle. A crossing flips the inside/outside
        // parity of every voxel after it; the voxel containing the hit becomes a seed with the triangle's label.
        void TraceAxis(const VoxelGrid &grid, const std::vector<Vec3> &gridPositions, const LabeledMesh &mesh, int axis,
                       std::vector<std::uint8_t> &crossings, std::vector<std::uint16_t> &seeds,
                       std::vector<float> &seedError)
        {
            const int uAxis = (axis + 1) % 3, vAxis = (axis + 2) % 3;
            for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
            {
                const auto &t = mesh.triangles[index];
                const auto &a = gridPositions[t[0]], &b = gridPositions[t[1]], &c = gridPositions[t[2]];
                const double bu = b[uAxis] - a[uAxis], bv = b[vAxis] - a[vAxis];
                const double cu = c[uAxis] - a[uAxis], cv = c[vAxis] - a[vAxis];
                const double determinant = bu * cv - bv * cu;
                if (std::abs(determinant) <= 1e-13)
                {
                    continue; // the triangle is edge-on to these rays
                }

                const int loU = static_cast<int>(std::ceil((std::min)({a[uAxis], b[uAxis], c[uAxis]}) - RayCenters[uAxis]));
                const int hiU = static_cast<int>(std::floor((std::max)({a[uAxis], b[uAxis], c[uAxis]}) - RayCenters[uAxis]));
                const int loV = static_cast<int>(std::ceil((std::min)({a[vAxis], b[vAxis], c[vAxis]}) - RayCenters[vAxis]));
                const int hiV = static_cast<int>(std::floor((std::max)({a[vAxis], b[vAxis], c[vAxis]}) - RayCenters[vAxis]));
                for (int y = loV; y <= hiV; ++y)
                {
                    for (int x = loU; x <= hiU; ++x)
                    {
                        const double dx = x + RayCenters[uAxis] - a[uAxis], dy = y + RayCenters[vAxis] - a[vAxis];
                        const double u = (dx * cv - dy * cu) / determinant;
                        const double v = (bu * dy - bv * dx) / determinant;
                        if (u < 0 || v < 0 || u + v > 1)
                        {
                            continue;
                        }
                        const double depth = a[axis] + u * (b[axis] - a[axis]) + v * (c[axis] - a[axis]);
                        const int voxel = static_cast<int>(std::floor(depth));
                        const int after = static_cast<int>(std::floor(depth - RayCenters[axis])) + 1;
                        if (voxel < 0 || after < 0 || voxel >= grid.dims[axis] || after >= grid.dims[axis])
                        {
                            throw std::runtime_error("Voxelizer: a surface hit fell outside the grid");
                        }
                        const std::size_t start =
                            static_cast<std::size_t>(x) * grid.strides[uAxis] + static_cast<std::size_t>(y) * grid.strides[vAxis];
                        crossings[start + static_cast<std::size_t>(after) * grid.strides[axis]] ^= 1;
                        const std::size_t seed = start + static_cast<std::size_t>(voxel) * grid.strides[axis];
                        const auto distance = static_cast<float>(std::abs(depth - voxel - RayCenters[axis]));
                        if (distance < seedError[seed])
                        {
                            seedError[seed] = distance;
                            seeds[seed] = static_cast<std::uint16_t>(mesh.labels[index] + 1);
                        }
                    }
                }
            }
        }

        // Turns crossings into inside/outside along each ray. Rays with odd parity went through a hole; skip them.
        void VoteOnRays(const VoxelGrid &grid, int axis, std::vector<std::uint8_t> &crossings,
                        std::vector<std::uint8_t> &votes, std::vector<std::uint8_t> &valid, std::size_t &openRays)
        {
            const int uAxis = (axis + 1) % 3, vAxis = (axis + 2) % 3;
            const std::size_t stride = grid.strides[axis];
            for (int y = 0; y < grid.dims[vAxis]; ++y)
            {
                for (int x = 0; x < grid.dims[uAxis]; ++x)
                {
                    const std::size_t first =
                        static_cast<std::size_t>(x) * grid.strides[uAxis] + static_cast<std::size_t>(y) * grid.strides[vAxis];
                    std::uint8_t parity = 0;
                    for (int i = 0; i < grid.dims[axis]; ++i)
                    {
                        const std::size_t index = first + static_cast<std::size_t>(i) * stride;
                        parity ^= crossings[index];
                        crossings[index] = parity;
                    }
                    if (parity)
                    {
                        ++openRays;
                        continue;
                    }
                    for (int i = 0; i < grid.dims[axis]; ++i)
                    {
                        const std::size_t index = first + static_cast<std::size_t>(i) * stride;
                        votes[index] += crossings[index];
                        ++valid[index];
                    }
                }
            }
        }

        // The lower envelope of parabolas (q - site)^2 + previous distance along one line (Felzenszwalb &
        // Huttenlocher). Three passes, one per axis, give exact squared Euclidean distances.
        void DistanceLine(std::size_t first, std::size_t stride, int count, const std::uint32_t *input,
                          std::uint32_t *output, const std::uint16_t *inputLabels, std::uint16_t *outputLabels,
                          std::vector<int> &sites, std::vector<double> &cuts)
        {
            int last = -1;
            for (int q = 0; q < count; ++q)
            {
                const std::uint32_t d = input[first + static_cast<std::size_t>(q) * stride];
                if (d == Far)
                {
                    continue;
                }
                double cut = -std::numeric_limits<double>::infinity();
                while (last >= 0)
                {
                    const int p = sites[last];
                    cut = (static_cast<double>(d) + double(q) * q - input[first + static_cast<std::size_t>(p) * stride] -
                           double(p) * p) /
                          (2.0 * (q - p));
                    if (cut > cuts[last])
                    {
                        break;
                    }
                    --last;
                }
                ++last;
                sites[last] = q;
                cuts[last] = last == 0 ? -std::numeric_limits<double>::infinity() : cut;
                cuts[last + 1] = std::numeric_limits<double>::infinity();
            }

            int active = 0;
            for (int q = 0; q < count; ++q)
            {
                const std::size_t index = first + static_cast<std::size_t>(q) * stride;
                if (last < 0)
                {
                    output[index] = Far;
                    if (outputLabels)
                    {
                        outputLabels[index] = 0;
                    }
                    continue;
                }
                while (cuts[active + 1] < q)
                {
                    ++active;
                }
                const int p = sites[active];
                const int delta = q - p;
                const std::size_t source = first + static_cast<std::size_t>(p) * stride;
                output[index] = input[source] + static_cast<std::uint32_t>(delta * delta);
                if (outputLabels)
                {
                    outputLabels[index] = inputLabels[source];
                }
            }
        }
    } // namespace

    void SquaredDistanceTransform(const VoxelGrid &grid, std::vector<std::uint32_t> &distances,
                                  std::vector<std::uint16_t> *labels)
    {
        std::vector<std::uint32_t> scratch(grid.count);
        std::vector<std::uint16_t> labelScratch(labels ? grid.count : 0);
        const int longest = (std::max)({grid.dims[0], grid.dims[1], grid.dims[2]});
        std::vector<int> sites(static_cast<std::size_t>(longest) + 1);
        std::vector<double> cuts(static_cast<std::size_t>(longest) + 2);

        for (int axis = 0; axis < 3; ++axis)
        {
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            for (int y = 0; y < grid.dims[v]; ++y)
            {
                for (int x = 0; x < grid.dims[u]; ++x)
                {
                    DistanceLine(static_cast<std::size_t>(x) * grid.strides[u] + static_cast<std::size_t>(y) * grid.strides[v],
                                 grid.strides[axis], grid.dims[axis], distances.data(), scratch.data(),
                                 labels ? labels->data() : nullptr, labels ? labelScratch.data() : nullptr, sites, cuts);
                }
            }
            distances.swap(scratch);
            if (labels)
            {
                labels->swap(labelScratch);
            }
        }
    }

    VoxelGrid BuildVolume(const LabeledMesh &mesh, int resolution, VolumeReport &report)
    {
        const auto bounds = ComputeBounds(mesh.positions);
        if (bounds.IsEmpty())
        {
            throw std::runtime_error("Voxelizer: the mesh is empty");
        }
        const auto size = bounds.Size();
        const double longest = (std::max)({size[0], size[1], size[2]});
        if (!(longest > 0.0) || !std::isfinite(longest))
        {
            throw std::runtime_error("Voxelizer: the mesh has no extent");
        }

        VoxelGrid grid;
        grid.pitch = longest / resolution;
        grid.count = 1;
        for (int axis = 0; axis < 3; ++axis)
        {
            grid.origin[axis] = bounds.min[axis] - Padding * grid.pitch;
            grid.dims[axis] =
                static_cast<int>((std::min)(double(resolution), std::ceil(size[axis] / grid.pitch))) + 2 * Padding;
            grid.strides[axis] = grid.count;
            grid.count *= static_cast<std::size_t>(grid.dims[axis]);
        }
        if (grid.count > MaxVoxels)
        {
            throw std::runtime_error("Voxelizer: " + std::to_string(grid.count) +
                                     " voxels would not fit in memory; lower --resolution");
        }

        // Mesh positions in grid units: voxel x spans [x, x + 1).
        std::vector<Vec3> gridPositions(mesh.positions.size());
        for (std::size_t index = 0; index < mesh.positions.size(); ++index)
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                gridPositions[index][axis] = (mesh.positions[index][axis] - grid.origin[axis]) / grid.pitch;
            }
        }

        std::vector<std::uint16_t> seeds(grid.count, 0);
        std::vector<float> seedError(grid.count, std::numeric_limits<float>::max());
        std::vector<std::uint8_t> votes(grid.count, 0), valid(grid.count, 0), crossings(grid.count);
        for (int axis = 0; axis < 3; ++axis)
        {
            std::fill(crossings.begin(), crossings.end(), std::uint8_t{0});
            TraceAxis(grid, gridPositions, mesh, axis, crossings, seeds, seedError);
            VoteOnRays(grid, axis, crossings, votes, valid, report.openRays[axis]);
        }
        seedError = {};
        crossings = {};

        grid.solid.resize(grid.count);
        for (std::size_t index = 0; index < grid.count; ++index)
        {
            grid.solid[index] = votes[index] * 2 > valid[index] ? 1 : 0;
            report.solidVoxels += grid.solid[index];
        }
        votes = {};
        valid = {};
        if (report.solidVoxels == 0)
        {
            throw std::runtime_error("Voxelizer: no voxel is inside the mesh (is it closed?)");
        }

        std::vector<std::uint32_t> distances(grid.count);
        grid.seeds.resize(grid.count);
        for (std::size_t index = 0; index < grid.count; ++index)
        {
            distances[index] = seeds[index] ? 0u : Far;
            grid.seeds[index] = seeds[index] ? 1 : 0;
            report.seedVoxels += seeds[index] ? 1 : 0;
        }
        grid.labels = std::move(seeds);
        SquaredDistanceTransform(grid, distances, &grid.labels);

        report.dims = grid.dims;
        report.pitch = grid.pitch;
        return grid;
    }

} // namespace mfa::split
