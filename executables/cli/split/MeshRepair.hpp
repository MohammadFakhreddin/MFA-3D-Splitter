#pragma once

#include "Geometry.hpp"

#include <cstddef>
#include <vector>

namespace mfa::split
{
    struct MeshRepairOptions
    {
        // Shells whose enclosed volume is below this fraction of the largest shell's are debris and get dropped.
        double minShellFraction = 0.001;
        // Holes whose boundary loop has at most this many edges are closed with a triangle fan.
        std::size_t maxHoleEdges = 64;
    };

    struct EdgeStats
    {
        std::size_t edges = 0;
        std::size_t boundaryEdges = 0;    // used by one triangle: a hole
        std::size_t nonManifoldEdges = 0; // used by three or more triangles
        std::size_t flippedEdges = 0;     // two triangles traverse the edge in the same direction
    };

    struct DroppedShell
    {
        std::size_t triangles = 0;
        double volume = 0.0; // mm^3, signed
    };

    struct MeshRepairReport
    {
        std::size_t weldedVertices = 0;
        std::size_t degenerateTriangles = 0;
        std::size_t duplicateTriangles = 0;
        std::size_t shells = 0;
        std::vector<DroppedShell> droppedShells;
        bool flippedInsideOut = false;
        std::size_t overlappingTriangles = 0; // removed in pairs that shared an edge in the same direction
        std::size_t holesFilled = 0;
        std::size_t holesLeftOpen = 0;
        EdgeStats before;
        EdgeStats after;
        double volume = 0.0; // mm^3, of what is kept
    };

    EdgeStats CountEdges(const std::vector<Triangle> &triangles);

    // Cleans the mesh in place; labels stay attached to their triangles.
    void RepairMesh(LabeledMesh &mesh, const MeshRepairOptions &options, MeshRepairReport &report);

} // namespace mfa::split
