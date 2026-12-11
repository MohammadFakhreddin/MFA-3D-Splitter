#pragma once

#include "Geometry.hpp"
#include "PartExtraction.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace mfa::split
{
    // Bambu Studio and OrcaSlicer (and its forks) refuse more plates than this.
    inline constexpr std::size_t MaxPlates = 36;

    enum class LayoutMode
    {
        Plates,    // each color on its own plate(s), parts packed side by side, ready to print one color at a time
        Assembled, // the parts where they are in the model, all on plate 1 (for multi-material printers)
    };

    // The printable area of one plate, in the slicer's plate coordinates (mm).
    struct BedArea
    {
        double minX = 0.0;
        double minY = 0.0;
        double width = 256.0;
        double depth = 256.0;
        bool fromProject = false; // read from the source project's printable_area, not the default
    };

    struct LayoutOptions
    {
        LayoutMode mode = LayoutMode::Plates;
        // Rest every part on its largest flat face: the face of its convex hull with the most surface lying in it
        // (on the bed), among those the part is stable on. Otherwise parts keep the model's orientation.
        bool layFlat = false;
        double margin = 5.0;               // mm kept free along the plate edges
        double spacing = 5.0;              // mm between parts
        std::size_t maxPlates = MaxPlates; // 1..MaxPlates; more plates fall back to the assembled layout
    };

    // A rigid motion from the split's (model) coordinates to the output's: out = rotation * in + translation, with
    // the rotation row-major.
    struct Placement
    {
        std::array<double, 9> rotation{1, 0, 0, 0, 1, 0, 0, 0, 1};
        Vec3 translation{0, 0, 0};
        std::size_t plate = 0;
    };

    struct Plate
    {
        Vec3 origin{0, 0, 0}; // where this plate's (0, 0) sits in the output, on the slicer's plate grid
        std::uint16_t label = 0;           // the color on it (plates layout)
        std::vector<std::size_t> parts;    // indices into the parts
        std::size_t colorPlate = 0;        // 0-based among the plates of this color
        std::size_t colorPlates = 1;       // plates this color needs
    };

    struct Layout
    {
        LayoutMode mode = LayoutMode::Plates;
        bool layFlat = false;
        BedArea bed;
        std::vector<Placement> placements; // one per part
        std::vector<Plate> plates;
        std::size_t oversizedParts = 0; // parts larger than the bed, each alone on its plate
        std::vector<std::string> warnings;
    };

    // The printable area from a slicer project's Metadata/project_settings.config ("printable_area"), or the
    // default 256 x 256 mm bed.
    BedArea ReadBedArea(const std::optional<std::string> &projectSettings);

    // Where the slicers put plate `index` of `count`: a grid with round(sqrt(count)) columns (one more when that is
    // too few), 1.2 bed sizes apart, rows going toward -y.
    Vec3 PlateOrigin(std::size_t index, std::size_t count, const BedArea &bed);

    // Plans where each part goes. Plates: every color gets its own plates; its parts (optionally laid flat, then
    // turned about Z to their smallest footprint) are packed in rows and centered on the plate. A part larger than
    // the bed gets a plate of its own and a warning. Assembled: identity placements on one plate.
    Layout PlanLayout(const std::vector<Part> &parts, const std::vector<Rgb> &palette, const BedArea &bed,
                      const LayoutOptions &options);

    // The names parts get in the output and in reports: RRGGBB_partN, N counting the parts of each color from 1.
    std::vector<std::string> PartNames(const std::vector<Part> &parts, const std::vector<Rgb> &palette);

    // The world position of a point under a placement.
    Vec3 Apply(const Placement &placement, const Vec3 &point);

} // namespace mfa::split
