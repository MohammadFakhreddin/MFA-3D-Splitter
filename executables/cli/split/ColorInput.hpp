#pragma once

#include "Geometry.hpp"

#include <cstddef>
#include <filesystem>
#include <string>

namespace mfa::split
{
    struct ColorInputReport
    {
        std::string source;                 // "Bambu/Orca paint" or "3MF colors"
        std::size_t sourceColorCount = 0;   // distinct colors before merging
        std::size_t uncoloredTriangles = 0; // standard 3MF only: triangles with no color property
        std::size_t paintTreeTriangles = 0; // slicer paint only: triangles with sub-triangle paint
        std::size_t mergedOverLimit = 0;    // colors merged into their nearest neighbor to stay within maxColors
    };

    // More colors than any real print uses (and than slicers have filament slots for). A model with more distinct
    // colors after merging by mergeDeltaE has its smallest colors merged into their nearest neighbor until it fits.
    inline constexpr std::size_t MaxColors = 16;

    // Reads the file and returns world-space triangles in mm, each with a palette label.
    // Colors closer than mergeDeltaE (CIE76, in Lab) are merged into the one covering more area. At most maxColors
    // (1..MaxColors) remain: past that, the color covering the least area joins the nearest remaining one.
    LabeledMesh LoadLabeledMesh(const std::filesystem::path &path, double mergeDeltaE, ColorInputReport &report,
                                std::size_t maxColors = MaxColors);

} // namespace mfa::split
