#pragma once

#include "ColorInput.hpp"
#include "Joints.hpp"
#include "Layout.hpp"
#include "MeshRepair.hpp"
#include "PartExtraction.hpp"
#include "RandomWalk.hpp"
#include "Volume.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace mfa::split
{
    struct SplitOptions
    {
        std::filesystem::path input;
        std::filesystem::path output; // the 3MF to write; empty = build/split/<input name>_split.3mf
        double mergeDeltaE = 6.0;
        std::size_t maxColors = MaxColors; // 1..MaxColors; the least-used colors merge into their nearest beyond it
        bool refine = true;
        RefineOptions refineOptions;
        MeshRepairOptions repairOptions;
        int resolution = 256;
        PartOptions partOptions;
        JointOptions jointOptions; // clearance and pegs, off by default
        LayoutOptions layoutOptions;
        bool debug = false; // also write the surface labels before and after refinement
        LogFunction log;    // progress messages; may be empty
    };

    struct PartSummary
    {
        std::uint16_t label = 0;
        double volume = 0.0;
        std::size_t triangles = 0;
        double surfaceArea = 0.0; // mm^2 of outer surface
    };

    struct SplitResult
    {
        std::vector<Rgb> palette;
        std::size_t inputTriangles = 0;
        ColorInputReport colorInput;
        MeshRepairReport repair;
        RefineReport refine;
        VolumeReport volume;
        PartReport parts;
        JointReport joints;
        std::vector<PartSummary> partSummaries;
        Layout layout;                               // where the parts are in the output
        std::filesystem::path output;                // the split model
        std::vector<std::filesystem::path> debugFiles;
        std::vector<std::pair<std::string, double>> stageSeconds;

        // What writing the output again with another layout needs (see Relayout).
        std::vector<Part> partSolids;
        std::string name;                              // the model's name in the output
        std::optional<std::string> projectSettings;    // the source project's, copied into the output
    };

    // Read -> palette -> repair -> paper refinement -> voxel volume -> cutters + booleans -> clearance and pegs
    // (optional) -> layout -> one 3MF of colored parts, on one plate per color or assembled.
    SplitResult RunSplit(const SplitOptions &options);

    // Plans a new layout for the parts of a finished split and writes result.output again with it.
    void Relayout(SplitResult &result, const LayoutOptions &options);

} // namespace mfa::split
