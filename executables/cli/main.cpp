#include "split/SceneReader.hpp"
#include "split/Split.hpp"

#include <cmath>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include "color_slices.h"

namespace
{
    namespace split = mfa::split;

    constexpr auto DefaultPath = "assets/20261124211332_8c948214.3mf";

    // ------------------------------------------------------------------------------------------------------------
    // --meshes: list build items, instances and the world bounding box
    // ------------------------------------------------------------------------------------------------------------

    void PrintSceneSummary(const split::Scene &scene, const split::WorldMesh &world)
    {
        std::cout << "Build items:     " << scene.buildItemCount << '\n'
                  << "Meshes:          " << scene.meshes.size() << '\n'
                  << "Mesh instances:  " << scene.instances.size() << '\n';
        if (scene.skippedObjectCount > 0)
        {
            std::cout << "Skipped objects: " << scene.skippedObjectCount << '\n';
        }
        for (std::size_t index = 0; index < scene.instances.size(); ++index)
        {
            const auto &instance = scene.instances[index];
            const auto &mesh = scene.meshes[instance.meshIndex];
            std::cout << "  instance " << index << ": mesh " << instance.meshIndex << " \"" << mesh.name << "\", "
                      << mesh.positions.size() << " vertices, " << mesh.triangles.size() << " triangles, build item "
                      << instance.buildItemIndex << (instance.mirrored ? ", mirrored" : "") << '\n';
        }
        std::cout << "World vertices:  " << world.positions.size() << '\n'
                  << "World triangles: " << world.triangles.size() << '\n';

        const auto bounds = split::ComputeBounds(world.positions);
        if (bounds.IsEmpty())
        {
            std::cout << "Bounds:          (no geometry)\n";
            return;
        }
        const auto size = bounds.Size();
        std::cout << std::fixed << std::setprecision(3) << "Bounds min (mm): " << bounds.min[0] << ", "
                  << bounds.min[1] << ", " << bounds.min[2] << '\n'
                  << "Bounds max (mm): " << bounds.max[0] << ", " << bounds.max[1] << ", " << bounds.max[2] << '\n'
                  << "Size (mm):       " << size[0] << " x " << size[1] << " x " << size[2] << '\n';
    }

    int RunMeshInfo(const std::filesystem::path &path)
    {
        try
        {
            const auto scene = split::LoadScene(path);
            PrintSceneSummary(scene, split::FlattenToWorld(scene));
        }
        catch (const std::exception &error)
        {
            std::cerr << error.what() << '\n';
            return 1;
        }
        return 0;
    }

    // ------------------------------------------------------------------------------------------------------------
    // --split: color regions -> printable parts, one 3MF per color
    // ------------------------------------------------------------------------------------------------------------

    constexpr auto SplitUsage =
        "Usage: Mfa3dSplitter --split [file.3mf] [--output dir] [--resolution 16-512] [--no-refine]\n"
        "                     [--refine-band k] [--merge-delta-e x] [--min-part-volume mm3]\n"
        "                     [--min-part-surface mm2 (default 4; smaller clusters join a neighbor)]\n"
        "                     [--min-island-area mm2 (default 0.1; smaller paint islands join a neighbor)]\n"
        "                     [--min-thickness mm (default 1; thinner color regions join a neighbor, 0 = off)]\n"
        "                     [--wall-smoothing voxels (default 1.5, 0 = off)]\n"
        "                     [--layout plates|assembled (default plates: one plate per color)] [--lay-flat]\n"
        "                     [--max-colors 1-16] [--max-plates 1-36] [--debug]\n"
        "                     [--clearance mm (default 0 = off; gap between the parts, 0.15-0.2 suits most printers)]\n"
        "                     [--pegs (square pegs and pockets between the parts)] [--peg-size mm (default 4)]\n"
        "                     [--peg-length mm (default 4)] [--pegs-per-wall 1-8 (default 2)]\n"
        "                     [--pocket-wall mm (default 1.2; material kept around a pocket)]\n"
        "                     [--check-assembly (only warn about parts that cannot be pushed in)]\n";

    double ParseNumber(std::string_view text, double minimum, double maximum)
    {
        const std::string value(text);
        char *end = nullptr;
        const double number = std::strtod(value.c_str(), &end);
        if (value.empty() || *end != '\0' || !(number >= minimum && number <= maximum))
        {
            throw std::invalid_argument("Invalid number: " + value);
        }
        return number;
    }

    // Returns nullopt for bad arguments (usage already printed).
    std::optional<split::SplitOptions> ParseSplitOptions(int argc, char **argv)
    {
        split::SplitOptions options;
        std::optional<std::filesystem::path> input;
        try
        {
            for (int i = 0; i < argc; ++i)
            {
                const std::string_view arg = argv[i];
                const auto next = [&]() -> std::string_view
                {
                    if (i + 1 >= argc)
                    {
                        throw std::invalid_argument(std::string(arg) + " needs a value");
                    }
                    return argv[++i];
                };
                if (arg == "--output")
                {
                    options.output = std::filesystem::path(std::string(next()));
                }
                else if (arg == "--resolution")
                {
                    options.resolution = static_cast<int>(ParseNumber(next(), 16, 512));
                }
                else if (arg == "--no-refine")
                {
                    options.refine = false;
                }
                else if (arg == "--refine-band")
                {
                    options.refineOptions.band = static_cast<int>(ParseNumber(next(), 1, 50));
                }
                else if (arg == "--merge-delta-e")
                {
                    options.mergeDeltaE = ParseNumber(next(), 0, 100);
                }
                else if (arg == "--min-part-volume")
                {
                    options.partOptions.minPartVolume = ParseNumber(next(), 0, 1e9);
                }
                else if (arg == "--min-thickness")
                {
                    options.partOptions.fieldOptions.minThickness = ParseNumber(next(), 0, 100);
                }
                else if (arg == "--min-island-area")
                {
                    options.refineOptions.minRegionArea = ParseNumber(next(), 0, 1e9);
                }
                else if (arg == "--min-part-surface")
                {
                    options.partOptions.minPartSurface = ParseNumber(next(), 0, 1e9);
                }
                else if (arg == "--wall-smoothing")
                {
                    options.partOptions.wallSmoothing = ParseNumber(next(), 0, 5);
                }
                else if (arg == "--layout")
                {
                    const auto mode = next();
                    if (mode == "plates")
                    {
                        options.layoutOptions.mode = split::LayoutMode::Plates;
                    }
                    else if (mode == "assembled")
                    {
                        options.layoutOptions.mode = split::LayoutMode::Assembled;
                    }
                    else
                    {
                        throw std::invalid_argument("--layout is plates or assembled, not " + std::string(mode));
                    }
                }
                else if (arg == "--lay-flat")
                {
                    options.layoutOptions.layFlat = true;
                }
                else if (arg == "--max-colors")
                {
                    options.maxColors =
                        static_cast<std::size_t>(ParseNumber(next(), 1, static_cast<double>(split::MaxColors)));
                }
                else if (arg == "--max-plates")
                {
                    options.layoutOptions.maxPlates =
                        static_cast<std::size_t>(ParseNumber(next(), 1, static_cast<double>(split::MaxPlates)));
                }
                else if (arg == "--clearance")
                {
                    options.jointOptions.clearance = ParseNumber(next(), 0, 2);
                }
                else if (arg == "--pegs")
                {
                    options.jointOptions.pegs = true;
                }
                else if (arg == "--peg-size")
                {
                    options.jointOptions.pegSize = ParseNumber(next(), 1, 50);
                }
                else if (arg == "--peg-length")
                {
                    options.jointOptions.pegLength = ParseNumber(next(), 1, 50);
                }
                else if (arg == "--pegs-per-wall")
                {
                    options.jointOptions.pegsPerWall = static_cast<std::size_t>(ParseNumber(next(), 1, 8));
                }
                else if (arg == "--pocket-wall")
                {
                    options.jointOptions.pocketWall = ParseNumber(next(), 0, 20);
                }
                else if (arg == "--check-assembly")
                {
                    options.jointOptions.checkAssembly = true;
                }
                else if (arg == "--debug")
                {
                    options.debug = true;
                }
                else if (!arg.empty() && arg[0] != '-' && !input)
                {
                    input = std::filesystem::path(std::string(arg));
                }
                else
                {
                    throw std::invalid_argument("Unknown argument: " + std::string(arg));
                }
            }
        }
        catch (const std::invalid_argument &error)
        {
            std::cerr << error.what() << '\n' << SplitUsage;
            return std::nullopt;
        }
        options.input = input.value_or(std::filesystem::path(DefaultPath));
        return options;
    }

    void PrintSplitSummary(const split::SplitResult &result)
    {
        std::cout << std::fixed << std::setprecision(3);
        std::cout << "\nColors (" << result.colorInput.source << "): " << result.palette.size() << " after merging "
                  << result.colorInput.sourceColorCount << " source colors\n";
        for (std::size_t label = 0; label < result.palette.size(); ++label)
        {
            std::cout << "  " << label << ": " << split::ToHex(result.palette[label]) << '\n';
        }
        if (result.colorInput.mergedOverLimit)
        {
            std::cout << "  " << result.colorInput.mergedOverLimit << " least-used colors merged into their nearest to "
                      << "stay within the color limit\n";
        }
        if (result.colorInput.uncoloredTriangles)
        {
            std::cout << "  uncolored triangles (gray): " << result.colorInput.uncoloredTriangles << '\n';
        }

        const auto &repair = result.repair;
        std::cout << "Repair: " << result.inputTriangles << " triangles in, welded " << repair.weldedVertices
                  << " vertices, removed " << repair.degenerateTriangles << " degenerate and "
                  << repair.duplicateTriangles << " duplicate triangles\n"
                  << "  shells: " << repair.shells << ", dropped " << repair.droppedShells.size();
        for (const auto &shell : repair.droppedShells)
        {
            std::cout << " (" << shell.triangles << " triangles)";
        }
        std::cout << ", overlapping triangles removed " << repair.overlappingTriangles << ", holes filled "
                  << repair.holesFilled << ", left open " << repair.holesLeftOpen
                  << "\n  boundary edges " << repair.before.boundaryEdges << " -> " << repair.after.boundaryEdges
                  << ", non-manifold edges " << repair.before.nonManifoldEdges << " -> "
                  << repair.after.nonManifoldEdges << ", flipped edges " << repair.before.flippedEdges << " -> "
                  << repair.after.flippedEdges << ", volume " << repair.volume << " mm^3\n";

        const auto &refine = result.refine;
        if (refine.edges)
        {
            std::cout << "Refinement: " << refine.boundaryVertices << " boundary vertices, " << refine.unknownVertices
                      << " in the band, " << refine.labelsSolved << " systems, <= " << refine.maxIterations
                      << " CG iterations (residual " << std::scientific << std::setprecision(1) << refine.worstResidual
                      << std::fixed << std::setprecision(3) << ")\n  " << refine.changedTriangles
                      << " triangles changed color, " << refine.protectedTriangles
                      << " kept (region too thin for the band), " << refine.islandsMerged << " small islands merged\n";
        }

        const auto &volume = result.volume;
        std::cout << "Volume: " << volume.dims[0] << " x " << volume.dims[1] << " x " << volume.dims[2] << " voxels of "
                  << volume.pitch << " mm, " << volume.solidVoxels << " inside, " << volume.seedVoxels << " seeds";
        if (volume.openRays[0] || volume.openRays[1] || volume.openRays[2])
        {
            std::cout << ", open rays " << volume.openRays[0] << '/' << volume.openRays[1] << '/' << volume.openRays[2];
        }
        std::cout << '\n';

        const auto &parts = result.parts;
        const double error =
            parts.solidVolume > 0.0 ? 100.0 * (parts.partsVolume - parts.solidVolume) / parts.solidVolume : 0.0;
        const auto &field = parts.field;
        std::cout << "Walls: volumetric random walk over " << field.freeVoxels << " inner voxels ("
                  << field.fixedVoxels << " surface voxels fixed), " << field.labelsSolved << " systems, <= "
                  << field.maxIterations << " CG iterations (residual " << std::scientific << std::setprecision(1)
                  << field.worstResidual << std::fixed << std::setprecision(3) << ")\n";
        if (field.thicknessRadius > 0.0)
        {
            std::cout << "  minimum thickness: " << field.thinVoxels << " voxels in thin regions recolored ("
                      << field.surfaceVoxelsRecolored << " on the surface), " << field.thicknessRounds
                      << " re-solves, " << field.creaseVoxels << " crease voxels, opening radius "
                      << std::setprecision(2) << field.thicknessRadius
                      << " voxels" << std::setprecision(3) << '\n';
            std::cout << "  thin voxels found per round:";
            for (const auto count : field.thinPerRound)
            {
                std::cout << ' ' << count;
            }
            std::cout << '\n';
        }
        std::cout << "Parts: " << result.partSummaries.size() << " (from " << parts.pieces << " pieces, "
                  << parts.mergedPieces << " isolated clusters merged";
        if (parts.keptSmallPieces)
        {
            std::cout << ", " << parts.keptSmallPieces << " small separate shells kept";
        }
        std::cout << ")"
                  << (parts.usedVoxelSolid ? ", solid from voxels: " + parts.importError : std::string()) << '\n';
        for (const auto &part : result.partSummaries)
        {
            std::cout << "  " << split::ToHex(result.palette[part.label]) << "  " << std::setw(10) << part.volume
                      << " mm^3  " << std::setw(9) << part.surfaceArea << " mm^2 outer surface  " << part.triangles
                  << " triangles\n";
        }
        std::cout << "  solid " << parts.solidVolume << " mm^3, parts " << parts.partsVolume << " mm^3 ("
                  << std::showpos << std::setprecision(4) << error << std::noshowpos << std::setprecision(3) << "%)\n";
        if (parts.wallEdges > 0)
        {
            std::cout << "  walls between colors: " << parts.wallArea << " mm^2, mean bend between neighboring "
                      << "triangles " << std::setprecision(2) << parts.meanWallAngle << " deg, "
                      << parts.sharpWallFraction * 100.0 << "% of wall edges bend more than 30 deg"
                      << std::setprecision(3) << '\n';
            std::cout << "  outer-surface slivers (< 1 mm^2 patches cut off by a wall): " << parts.surfaceSlivers << ", "
                      << parts.surfaceSliverArea << " mm^2\n";
        }

        if (result.joints.ran)
        {
            const auto &joints = result.joints;
            const auto names = split::PartNames(result.partSolids, result.palette);
            const auto direction = [](const split::Vec3 &d)
            {
                std::ostringstream text;
                // Adding 0 after rounding turns -0.00 into 0.00.
                const auto rounded = [](double value) { return std::round(value * 100.0) / 100.0 + 0.0; };
                text << std::fixed << std::setprecision(2) << '(' << rounded(d[0]) << ", " << rounded(d[1]) << ", "
                     << rounded(d[2]) << ')';
                return text.str();
            };
            std::cout << "Joints: " << joints.pegs.size() << " pegs, " << joints.removedVolume
                      << " mm^3 taken off the walls for the clearance\n";
            for (const auto &peg : joints.pegs)
            {
                std::cout << "  peg on " << names[peg.part] << ", pocket in " << names[peg.pocket] << ": "
                          << std::setprecision(1) << peg.size << " x " << peg.size << " x " << peg.length << " mm\n"
                          << std::setprecision(3);
            }
            if (!joints.steps.empty())
            {
                std::cout << "  put together in this order, each part pushed in along the direction given:\n";
            }
            for (auto step = joints.steps.rbegin(); step != joints.steps.rend(); ++step)
            {
                std::cout << "    " << names[step->part] << ' ' << direction(split::Scale(step->direction, -1.0))
                          << (step->blocked ? "  does not go in" : "") << '\n';
            }
            for (const auto &warning : joints.warnings)
            {
                std::cout << "  warning: " << warning << '\n';
            }
        }

        const auto &layout = result.layout;
        const auto &bed = layout.bed;
        if (layout.mode == split::LayoutMode::Plates)
        {
            std::cout << "Layout: " << layout.plates.size() << " plates of " << std::setprecision(0) << bed.width
                      << " x " << bed.depth << " mm" << std::setprecision(3)
                      << (bed.fromProject ? " (the project's printer)" : " (default bed)")
                      << (layout.layFlat ? ", parts laid flat on their largest face" : ", parts as modeled") << '\n';
            const auto names = split::PartNames(result.partSolids, result.palette);
            for (std::size_t index = 0; index < layout.plates.size(); ++index)
            {
                const auto &plate = layout.plates[index];
                std::cout << "  plate " << index + 1 << ": " << split::ToHex(result.palette[plate.label]) << ',';
                for (const auto part : plate.parts)
                {
                    std::cout << ' ' << names[part];
                }
                std::cout << '\n';
            }
        }
        else
        {
            std::cout << "Layout: assembled on one plate\n";
        }
        for (const auto &warning : layout.warnings)
        {
            std::cout << "  warning: " << warning << '\n';
        }

        std::cout << "Output: " << split::ToUtf8(result.output) << " (" << result.partSummaries.size()
                  << " colored parts, "
                  << (layout.mode == split::LayoutMode::Plates ? std::to_string(layout.plates.size()) + " plates)\n"
                                                                : std::string("one object)\n"));
        for (const auto &file : result.debugFiles)
        {
            std::cout << "  debug: " << split::ToUtf8(file) << '\n';
        }
        std::cout << "Time:";
        double total = 0.0;
        for (const auto &[stage, seconds] : result.stageSeconds)
        {
            std::cout << "\n  " << std::setw(7) << std::setprecision(2) << seconds << " s  " << stage;
            total += seconds;
        }
        std::cout << "\n  " << std::setw(7) << total << " s  total\n";
    }

    int RunSplit(int argc, char **argv)
    {
        auto options = ParseSplitOptions(argc, argv);
        if (!options)
        {
            return 2;
        }
        options->log = [](const std::string &message) { std::cout << message << std::endl; };
        try
        {
            PrintSplitSummary(split::RunSplit(*options));
        }
        catch (const std::exception &error)
        {
            std::cerr << "Split failed: " << error.what() << '\n';
            return 1;
        }
        return 0;
    }

} // anonymous namespace

int main(int argc, char **argv)
{
    if (argc >= 2 && std::string_view(argv[1]) == "--split")
    {
        return RunSplit(argc - 2, argv + 2);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "--meshes" && argc <= 3)
    {
        return RunMeshInfo(std::filesystem::path(argc == 3 ? argv[2] : DefaultPath));
    }
    // The default model is a local sample that a downloaded copy does not have: show the help instead.
    const bool noInput = argc == 1 && !std::filesystem::exists(DefaultPath);
    if (!noInput && (argc == 1 || std::string_view(argv[1]) == "--color-slices"))
    {
        return run_color_slices(argc == 1 ? 0 : argc - 2, argc == 1 ? argv + 1 : argv + 2, DefaultPath);
    }
    if (argc == 2 && argv[1][0] != '-' && has_bambu_project_settings(argv[1]))
    {
        return run_color_slices(1, argv + 1, DefaultPath);
    }
    if (argc == 2 && argv[1][0] != '-')
    {
        return RunMeshInfo(std::filesystem::path(argv[1]));
    }

    std::cerr << "Splits a color-painted 3MF into one printable part per color region. For example:\n"
                 "  Mfa3dSplitter --split model.3mf --output model_split.3mf --clearance 0.2 --pegs\n\n"
                 "Usage: Mfa3dSplitter [file.3mf]\n"
                 "       Mfa3dSplitter --meshes [file.3mf]\n"
                 "       Mfa3dSplitter --color-slices [file.3mf] [--output dir] [--resolution cells] [--paint-depth mm]\n"
              << SplitUsage;
    return 2;
}
