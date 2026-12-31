#pragma once

#include "Geometry.hpp"
#include "LabelField.hpp"
#include "Volume.hpp"

#include <manifold/manifold.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mfa::split
{
    struct PartOptions
    {
        // Cleanup of isolated clusters. Only the outer surface is seen, so a piece is judged by the area of outer
        // surface it carries: a piece below either limit is unioned into the neighbor it shares the most wall with.
        double minPartVolume = 1.0;  // mm^3
        double minPartSurface = 4.0; // mm^2 of outer surface (a 2 x 2 mm patch); pieces with none are always merged
        // Gaussian blur (sigma, in voxels) applied to each color's distance field before its wall is extracted.
        // Removes the voxel staircase so walls between colors come out smooth; 0 turns it off.
        double wallSmoothing = 1.5;
        LabelFieldOptions fieldOptions;
    };

    struct Part
    {
        std::uint16_t label = 0;
        manifold::Manifold solid;
        double volume = 0.0;      // mm^3
        double surfaceArea = 0.0; // mm^2 of the original outer surface this part carries
    };

    struct PartReport
    {
        bool usedVoxelSolid = false; // the mesh could not be imported as a manifold; its voxel surface was used
        std::string importError;
        int surfaceId = -1; // original ID of the outer surface's triangles in the parts; all others are walls
        double solidVolume = 0.0; // mm^3, of the solid that was cut
        double partsVolume = 0.0; // mm^3, sum over all parts (should equal solidVolume)
        LabelFieldReport field;       // the volumetric random walk that places the walls
        std::size_t cutters = 0;
        std::size_t pieces = 0;       // connected pieces before cleanup
        std::size_t mergedPieces = 0; // isolated clusters unioned into a neighbor
        std::size_t keptSmallPieces = 0; // small pieces touching no other piece (separate shells), kept

        // Walls between colors (triangles that came from a cutter, not from the original surface).
        std::size_t wallEdges = 0;        // edges shared by two wall triangles
        double wallArea = 0.0;            // mm^2, counted once per part (so each wall twice)
        double meanWallAngle = 0.0;       // degrees between the normals of neighboring wall triangles
        double sharpWallFraction = 0.0;   // share of wall edges bending more than 30 degrees

        // Slivers: connected patches of outer surface smaller than 1 mm^2 that a part carries apart from its main
        // patches, where a wall grazes the outer surface. They show as specks of the wrong color.
        std::size_t surfaceSlivers = 0;
        double surfaceSliverArea = 0.0; // mm^2
    };

    using LogFunction = std::function<void(const std::string &)>;

    // Cuts the exact solid into one or more parts per label. The outer surface stays the original mesh; the internal
    // walls between colors are level sets of the volumetric random walk (see LabelField.hpp).
    std::vector<Part> ExtractParts(const LabeledMesh &mesh, const VoxelGrid &grid, const PartOptions &options,
                                   PartReport &report, const LogFunction &log);

} // namespace mfa::split
