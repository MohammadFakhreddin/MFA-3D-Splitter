#pragma once

#include "Geometry.hpp"
#include "Layout.hpp"
#include "PartExtraction.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace mfa::split
{
    // Writes the split as one 3MF laid out the way Bambu Studio and Orca Slicer (and its forks such as Flashforge's
    // Flash Studio) save projects, so those slicers open it with its colors, filaments and plates:
    //   - 3D/Objects/object_1.model: one mesh object per piece, named RRGGBB_partN (see PartNames), each with its
    //     color as a standard object-level color property (any 3MF reader sees the colors);
    //   - 3D/3dmodel.model: assembled layout: one components object (the assembly) and one build item, the pieces
    //     where they are in the model. Plates layout: one object and build item per piece, placed on its plate;
    //   - Metadata/model_settings.config: each piece's filament ("extruder"), the plates and what is on them, and
    //     the assembly view (where each piece sits in the model, so the slicer can show it assembled);
    //   - Metadata/project_settings.config: `projectSettings` (the source project's) when given, so the filament
    //     colors and printer come along; pieces get the filament whose color is nearest their own. Otherwise
    //     pieces use filaments 1..N in palette order and the slicer's current filament presets.
    void WriteSplitModel(const std::filesystem::path &path, const std::vector<Part> &parts,
                         const std::vector<Rgb> &palette, const std::string &name,
                         const std::optional<std::string> &projectSettings, const Layout &layout);

    // A file inside a 3MF (zip) package, or nullopt when `package` is not a zip or lacks it.
    std::optional<std::string> ReadPackageFile(const std::filesystem::path &package, const char *entry);

    // Writes the surface mesh with one color per triangle; for checking labels in a slicer or viewer.
    void WriteLabeledSurface(const std::filesystem::path &path, const LabeledMesh &mesh);

} // namespace mfa::split
