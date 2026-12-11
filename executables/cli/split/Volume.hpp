#pragma once

#include "Geometry.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mfa::split
{
    // A regular voxel grid around the mesh. Voxel (x, y, z) covers origin + [x, x+1) * pitch on each axis.
    struct VoxelGrid
    {
        std::array<int, 3> dims{0, 0, 0};
        std::array<std::size_t, 3> strides{0, 0, 0};
        std::size_t count = 0;
        Vec3 origin{0, 0, 0};
        double pitch = 0.0;

        std::vector<std::uint8_t> solid;   // 1 = inside the mesh
        std::vector<std::uint16_t> labels; // palette label + 1 of the nearest surface seed, for every voxel
        std::vector<std::uint8_t> seeds;   // 1 = the surface passes through this voxel

        [[nodiscard]] Vec3 Center(int x, int y, int z) const
        {
            return {origin[0] + (x + 0.5) * pitch, origin[1] + (y + 0.5) * pitch, origin[2] + (z + 0.5) * pitch};
        }
    };

    struct VolumeReport
    {
        std::array<int, 3> dims{0, 0, 0};
        double pitch = 0.0;
        std::size_t solidVoxels = 0;
        std::size_t seedVoxels = 0;
        std::array<std::size_t, 3> openRays{0, 0, 0}; // rays with an odd number of crossings (holes), ignored
    };

    // Voxelizes the solid with ray parity along X, Y and Z (a majority vote decides inside), seeds the voxels the
    // surface passes through with that surface's label, and gives every voxel the label of its nearest seed.
    // `resolution` is the number of voxels along the longest side of the bounding box.
    VoxelGrid BuildVolume(const LabeledMesh &mesh, int resolution, VolumeReport &report);

    // Exact squared Euclidean distance transform (in voxel units) over the whole grid.
    // On entry distances[i] is 0 for sites and UINT32_MAX elsewhere. If labels is given, each voxel also receives
    // the label of its nearest site.
    void SquaredDistanceTransform(const VoxelGrid &grid, std::vector<std::uint32_t> &distances,
                                  std::vector<std::uint16_t> *labels);

} // namespace mfa::split
