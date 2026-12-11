#pragma once

#include "Volume.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mfa::split
{
    struct LabelFieldOptions
    {
        double tolerance = 1e-4; // relative residual of each conjugate-gradient solve
        int maxIterations = 5000;
        // No color region may be thinner than this (mm): thinner parts of a region are given to the neighboring
        // color and the walls are solved again. Limited by the voxel size; 0 turns it off.
        double minThickness = 1.0;
        int maxThicknessRounds = 6;
    };

    struct LabelFieldReport
    {
        std::size_t fixedVoxels = 0; // solid voxels on the surface layer, held at their surface color
        std::size_t freeVoxels = 0;  // solid voxels whose color comes from the random walk
        std::size_t labelsSolved = 0;
        int maxIterations = 0;
        double worstResidual = 0.0;

        double thicknessRadius = 0.0;          // voxels, of the ball used for the opening
        int thicknessRounds = 0;               // re-solves after removing thin regions
        std::size_t thinVoxels = 0;            // solid voxels recolored because their region was too thin there
        std::size_t surfaceVoxelsRecolored = 0; // of those, on the surface layer (the outer color changes there)
        std::size_t creaseVoxels = 0;           // solid voxels a crease passes through (gaps narrower than a voxel)
        std::vector<std::size_t> thinPerRound;  // thin voxels found in each round (the last one may be what is left)
    };

    // The constrained random walk of the paper, run on the voxels inside the solid instead of on the surface.
    //
    // Voxels on the surface layer keep the color of the surface next to them. Every other solid voxel gets, for each
    // color, the probability that a random walk starting there reaches the surface first at that color. These
    // probabilities are harmonic (each voxel is the mean of its neighbors), so:
    //   - the walls between colors (where two probabilities are equal) are smooth surfaces spanning the color
    //     boundaries on the outside, close to minimal surfaces: a ring-shaped boundary gets an almost flat wall;
    //   - a color never appears inside the solid unless it is on the surface nearby (maximum principle), so there
    //     are no buried pockets or spikes along the medial axis, unlike a nearest-surface (Voronoi) labeling.
    //
    // Then no color is allowed to be thinner than options.minThickness: thin parts of a region (a sheet of one
    // color pressed between others, a flap at the end of a crease) go to the nearest color that is thick there,
    // and the walk is solved again with those voxels fixed.
    //
    // `labels` lists the voxel labels (palette label + 1) to solve for. Returns one field per entry of `labels`,
    // over the whole grid. Outside the solid a field is 1 where the nearest seed has that label and 0 elsewhere, so
    // the cutters reach past the outer surface.
    std::vector<std::vector<float>> SolveLabelProbabilities(const VoxelGrid &grid,
                                                            const std::vector<std::uint16_t> &labels,
                                                            const LabelFieldOptions &options,
                                                            LabelFieldReport &report);

} // namespace mfa::split
