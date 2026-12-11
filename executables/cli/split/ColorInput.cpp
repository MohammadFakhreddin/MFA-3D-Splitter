#include "ColorInput.hpp"

#include "SceneReader.hpp"

extern "C"
{
#include "../bambu_paint.h"
#include "../color_slices.h"
}

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mfa::split
{
    namespace
    {
        const Rgb DefaultColor{128, 128, 128};

        std::uint32_t Pack(Rgb color) { return (std::uint32_t{color.r} << 16) | (std::uint32_t{color.g} << 8) | color.b; }

        // sRGB (D65) to CIELAB.
        Vec3 ToLab(Rgb color)
        {
            const auto linear = [](std::uint8_t channel)
            {
                const double c = channel / 255.0;
                return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
            };
            const double r = linear(color.r), g = linear(color.g), b = linear(color.b);
            const double x = (0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047;
            const double y = (0.2126729 * r + 0.7151522 * g + 0.0721750 * b) / 1.00000;
            const double z = (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883;
            const auto f = [](double t) { return t > 216.0 / 24389.0 ? std::cbrt(t) : (24389.0 / 27.0 * t + 16.0) / 116.0; };
            const double fx = f(x), fy = f(y), fz = f(z);
            return {116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
        }

        // Turns one color per triangle into labels. Colors are visited by covered area (largest first); each joins the
        // first cluster whose representative is within mergeDeltaE, or starts a new one.
        void BuildPalette(const std::vector<Rgb> &triangleColors, const std::vector<double> &triangleAreas,
                          double mergeDeltaE, std::size_t maxColors, LabeledMesh &mesh, ColorInputReport &report)
        {
            std::unordered_map<std::uint32_t, double> areaByColor;
            for (std::size_t index = 0; index < triangleColors.size(); ++index)
            {
                areaByColor[Pack(triangleColors[index])] += triangleAreas[index];
            }
            report.sourceColorCount = areaByColor.size();

            std::vector<std::pair<std::uint32_t, double>> colors(areaByColor.begin(), areaByColor.end());
            std::sort(colors.begin(), colors.end(), [](const auto &a, const auto &b)
                      { return a.second != b.second ? a.second > b.second : a.first < b.first; });

            std::vector<Vec3> clusterLab;
            std::vector<double> clusterArea;
            std::unordered_map<std::uint32_t, std::uint16_t> labelByColor;
            for (const auto &[packed, area] : colors)
            {
                const Rgb color{static_cast<std::uint8_t>(packed >> 16), static_cast<std::uint8_t>(packed >> 8),
                                static_cast<std::uint8_t>(packed)};
                const auto lab = ToLab(color);
                std::size_t cluster = clusterLab.size();
                for (std::size_t candidate = 0; candidate < clusterLab.size(); ++candidate)
                {
                    if (Length(Sub(lab, clusterLab[candidate])) < mergeDeltaE)
                    {
                        cluster = candidate;
                        break;
                    }
                }
                if (cluster == clusterLab.size())
                {
                    if (cluster > (std::numeric_limits<std::uint16_t>::max)())
                    {
                        throw std::runtime_error("Too many distinct colors; raise --merge-delta-e");
                    }
                    clusterLab.push_back(lab);
                    clusterArea.push_back(0.0);
                    mesh.palette.push_back(color);
                }
                clusterArea[cluster] += area;
                labelByColor.emplace(packed, static_cast<std::uint16_t>(cluster));
            }

            // The color limit: merge the color covering the least area into its nearest neighbor (in Lab) until few
            // enough remain. The clusters are in decreasing area order of their first color, so survivors keep it.
            std::vector<std::uint16_t> target(clusterLab.size());
            for (std::size_t cluster = 0; cluster < target.size(); ++cluster)
            {
                target[cluster] = static_cast<std::uint16_t>(cluster);
            }
            const auto limit = std::clamp<std::size_t>(maxColors, 1, MaxColors);
            std::vector<bool> alive(clusterLab.size(), true);
            for (std::size_t remaining = clusterLab.size(); remaining > limit; --remaining)
            {
                std::size_t smallest = clusterLab.size();
                for (std::size_t cluster = 0; cluster < clusterLab.size(); ++cluster)
                {
                    if (alive[cluster] && (smallest == clusterLab.size() || clusterArea[cluster] < clusterArea[smallest]))
                    {
                        smallest = cluster;
                    }
                }
                std::size_t nearest = clusterLab.size();
                double nearestDistance = std::numeric_limits<double>::infinity();
                for (std::size_t cluster = 0; cluster < clusterLab.size(); ++cluster)
                {
                    const double distance = Length(Sub(clusterLab[cluster], clusterLab[smallest]));
                    if (alive[cluster] && cluster != smallest && distance < nearestDistance)
                    {
                        nearest = cluster;
                        nearestDistance = distance;
                    }
                }
                alive[smallest] = false;
                clusterArea[nearest] += clusterArea[smallest];
                for (auto &label : target)
                {
                    if (label == smallest)
                    {
                        label = static_cast<std::uint16_t>(nearest);
                    }
                }
                ++report.mergedOverLimit;
            }
            if (report.mergedOverLimit > 0)
            {
                // Renumber the surviving clusters 0..limit-1, keeping their order.
                std::vector<std::uint16_t> compact(clusterLab.size(), 0);
                std::vector<Rgb> palette;
                for (std::size_t cluster = 0; cluster < clusterLab.size(); ++cluster)
                {
                    if (alive[cluster])
                    {
                        compact[cluster] = static_cast<std::uint16_t>(palette.size());
                        palette.push_back(mesh.palette[cluster]);
                    }
                }
                for (auto &label : target)
                {
                    label = compact[label];
                }
                mesh.palette = std::move(palette);
            }

            mesh.labels.resize(triangleColors.size());
            for (std::size_t index = 0; index < triangleColors.size(); ++index)
            {
                mesh.labels[index] = target[labelByColor.at(Pack(triangleColors[index]))];
            }
        }

        std::vector<double> TriangleAreas(const LabeledMesh &mesh)
        {
            std::vector<double> areas(mesh.triangles.size());
            for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
            {
                areas[index] = TriangleArea(mesh.positions, mesh.triangles[index]);
            }
            return areas;
        }

        // The dominant filament slot of a paint tree: the slot covering the largest share of the triangle.
        std::uint8_t DominantSlot(const PaintTree &tree)
        {
            if (tree.flat_slot)
            {
                return tree.flat_slot;
            }
            double area[256] = {};
            for (std::size_t leafIndex = 0; leafIndex < tree.leaf_count; ++leafIndex)
            {
                const auto &leaf = tree.leaves[leafIndex];
                const double cross = (leaf.uv[1][0] - leaf.uv[0][0]) * (leaf.uv[2][1] - leaf.uv[0][1]) -
                                     (leaf.uv[1][1] - leaf.uv[0][1]) * (leaf.uv[2][0] - leaf.uv[0][0]);
                area[leaf.slot] += std::abs(cross);
            }
            return static_cast<std::uint8_t>(std::max_element(std::begin(area), std::end(area)) - std::begin(area));
        }

        bool TryLoadSlicerPaint(const std::filesystem::path &path, double mergeDeltaE, std::size_t maxColors,
                                LabeledMesh &mesh, ColorInputReport &report)
        {
            const auto utf8 = ToUtf8(path);
            if (!has_bambu_project_settings(utf8.c_str()))
            {
                return false;
            }

            PaintedMesh painted{};
            if (!load_painted_mesh(utf8.c_str(), &painted))
            {
                free_painted_mesh(&painted);
                return false;
            }

            mesh.positions.resize(painted.vertex_count);
            for (std::size_t index = 0; index < painted.vertex_count; ++index)
            {
                const auto &xyz = painted.vertices[index].xyz;
                mesh.positions[index] = {xyz[0], xyz[1], xyz[2]};
            }
            mesh.triangles.resize(painted.triangle_count);
            std::vector<Rgb> colors(painted.triangle_count);
            for (std::size_t index = 0; index < painted.triangle_count; ++index)
            {
                const auto &indices = painted.triangles[index].m_Indices;
                mesh.triangles[index] = {indices[0], indices[1], indices[2]};
                const auto &tree = painted.trees[painted.paint_ids[index]];
                if (!tree.flat_slot)
                {
                    ++report.paintTreeTriangles;
                }
                const auto slot = DominantSlot(tree);
                colors[index] = {painted.rgb[slot][0], painted.rgb[slot][1], painted.rgb[slot][2]};
            }
            free_painted_mesh(&painted);

            report.source = "Bambu/Orca paint";
            BuildPalette(colors, TriangleAreas(mesh), mergeDeltaE, maxColors, mesh, report);
            return true;
        }

        LabeledMesh LoadStandardColors(const std::filesystem::path &path, double mergeDeltaE, std::size_t maxColors,
                                       ColorInputReport &report)
        {
            const auto scene = LoadScene(path);
            auto world = FlattenToWorld(scene);

            LabeledMesh mesh;
            mesh.positions = std::move(world.positions);
            mesh.triangles = std::move(world.triangles);

            std::vector<Rgb> colors(mesh.triangles.size(), DefaultColor);
            for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
            {
                const auto &instance = scene.instances[world.triangleInstance[index]];
                const auto &color = scene.meshes[instance.meshIndex].triangleColors[world.triangleSource[index]];
                if (color)
                {
                    colors[index] = *color;
                }
                else
                {
                    ++report.uncoloredTriangles;
                }
            }

            report.source = "3MF colors";
            BuildPalette(colors, TriangleAreas(mesh), mergeDeltaE, maxColors, mesh, report);
            return mesh;
        }
    } // namespace

    LabeledMesh LoadLabeledMesh(const std::filesystem::path &path, double mergeDeltaE, ColorInputReport &report,
                                std::size_t maxColors)
    {
        if (!std::filesystem::is_regular_file(path))
        {
            throw std::runtime_error("File not found: " + ToUtf8(path));
        }
        LabeledMesh mesh;
        if (TryLoadSlicerPaint(path, mergeDeltaE, maxColors, mesh, report))
        {
            return mesh;
        }
        return LoadStandardColors(path, mergeDeltaE, maxColors, report);
    }

} // namespace mfa::split
