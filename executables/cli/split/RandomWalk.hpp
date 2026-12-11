#pragma once

#include "Geometry.hpp"

#include <array>
#include <cstddef>

namespace mfa::split
{
    // Color-boundary refinement with constrained random walks:
    // Zhang, Zheng, Cai, "Interactive Mesh Cutting Using Constrained Random Walks", IEEE TVCG 2011.
    struct RefineOptions
    {
        int band = 3;                                    // vertices within this many edges of a boundary may change
        double softWeight = 3.0;                         // eq. 4: lambda_i = softWeight * d_i on boundary vertices
        double concaveFactor = 5.0;                      // eq. 6: concave edges cost this much more than convex
        std::array<double, 3> termRatio{1.0, 10.0, 100.0}; // eq. 5: average length : normal : curvature terms
        double minRegionArea = 0.1;                      // mm^2: smaller same-color islands join their neighbor
        double tolerance = 1e-6;                         // conjugate-gradient relative residual
        int maxIterations = 2000;
    };

    struct RefineReport
    {
        std::size_t vertices = 0;
        std::size_t edges = 0;
        std::size_t boundaryVertices = 0; // touch triangles of two or more colors
        std::size_t unknownVertices = 0;  // the band the walk is allowed to relabel
        std::size_t labelsSolved = 0;     // one linear system per label (paper section 6)
        int maxIterations = 0;
        double worstResidual = 0.0;
        std::size_t changedTriangles = 0;
        std::size_t protectedTriangles = 0; // in regions with no seed of their own color; left unchanged
        std::size_t islandsMerged = 0;
    };

    // Moves color boundaries along the surface so they follow concave creases and lose their triangle staircase.
    // Triangles far from any boundary keep their label.
    void RefineLabels(LabeledMesh &mesh, const RefineOptions &options, RefineReport &report);

} // namespace mfa::split
