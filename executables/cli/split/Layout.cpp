#include "Layout.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numeric>
#include <unordered_map>

namespace mfa::split
{
    namespace
    {
        using Matrix = std::array<double, 9>; // row-major 3 x 3

        constexpr Matrix Identity{1, 0, 0, 0, 1, 0, 0, 0, 1};
        constexpr double PlateGap = 0.2; // the slicers' LOGICAL_PART_PLATE_GAP: plates are 1.2 bed sizes apart

        Vec3 Multiply(const Matrix &m, const Vec3 &v)
        {
            return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
                    m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
        }

        Matrix Multiply(const Matrix &a, const Matrix &b)
        {
            Matrix out{};
            for (int row = 0; row < 3; ++row)
            {
                for (int column = 0; column < 3; ++column)
                {
                    out[row * 3 + column] = a[row * 3 + 0] * b[0 + column] + a[row * 3 + 1] * b[3 + column] +
                                            a[row * 3 + 2] * b[6 + column];
                }
            }
            return out;
        }

        Vec3 Normalized(const Vec3 &v)
        {
            const double length = Length(v);
            return length > 0.0 ? Scale(v, 1.0 / length) : Vec3{0, 0, 0};
        }

        Matrix RotationZ(double angle)
        {
            const double c = std::cos(angle), s = std::sin(angle);
            return {c, -s, 0, s, c, 0, 0, 0, 1};
        }

        // The rotation turning unit vector `from` onto unit vector `to`.
        Matrix RotationBetween(const Vec3 &from, const Vec3 &to)
        {
            const double c = Dot(from, to);
            if (c > 1.0 - 1e-12)
            {
                return Identity;
            }
            if (c < -1.0 + 1e-12)
            {
                // Half turn about any axis perpendicular to `from`.
                auto axis = Cross(from, {1, 0, 0});
                if (Length(axis) < 1e-6)
                {
                    axis = Cross(from, {0, 1, 0});
                }
                axis = Normalized(axis);
                Matrix out{};
                for (int row = 0; row < 3; ++row)
                {
                    for (int column = 0; column < 3; ++column)
                    {
                        out[row * 3 + column] = 2.0 * axis[row] * axis[column] - (row == column ? 1.0 : 0.0);
                    }
                }
                return out;
            }
            // Rodrigues: R = I + [v]x + [v]x^2 / (1 + c), v = from x to.
            const auto v = Cross(from, to);
            const Matrix k{0, -v[2], v[1], v[2], 0, -v[0], -v[1], v[0], 0};
            const auto k2 = Multiply(k, k);
            Matrix out{};
            for (int index = 0; index < 9; ++index)
            {
                out[index] = Identity[index] + k[index] + k2[index] / (1.0 + c);
            }
            return out;
        }

        struct Mesh
        {
            std::vector<Vec3> positions;
            std::vector<Triangle> triangles;
        };

        Mesh ToMesh(const manifold::Manifold &solid)
        {
            const auto gl = solid.GetMeshGL64();
            Mesh mesh;
            mesh.positions.resize(gl.NumVert());
            for (std::size_t vertex = 0; vertex < mesh.positions.size(); ++vertex)
            {
                for (int axis = 0; axis < 3; ++axis)
                {
                    mesh.positions[vertex][axis] = gl.vertProperties[vertex * gl.numProp + axis];
                }
            }
            mesh.triangles.resize(gl.NumTri());
            for (std::size_t triangle = 0; triangle < mesh.triangles.size(); ++triangle)
            {
                for (int corner = 0; corner < 3; ++corner)
                {
                    mesh.triangles[triangle][corner] = static_cast<std::uint32_t>(gl.triVerts[triangle * 3 + corner]);
                }
            }
            return mesh;
        }

        Vec3 Centroid(const Mesh &mesh)
        {
            // Volume centroid: the signed tetrahedra from the origin to each triangle.
            Vec3 sum{0, 0, 0};
            double volume = 0.0;
            for (const auto &triangle : mesh.triangles)
            {
                const auto &a = mesh.positions[triangle[0]];
                const auto &b = mesh.positions[triangle[1]];
                const auto &c = mesh.positions[triangle[2]];
                const double v = Dot(a, Cross(b, c)) / 6.0;
                volume += v;
                sum = Add(sum, Scale(Add(Add(a, b), c), v / 4.0));
            }
            if (std::abs(volume) < 1e-12)
            {
                const auto bounds = ComputeBounds(mesh.positions);
                return Scale(Add(bounds.min, bounds.max), 0.5);
            }
            return Scale(sum, 1.0 / volume);
        }

        // A flat face of the convex hull: hull triangles grown from a seed while they stay coplanar with it.
        struct HullFace
        {
            Vec3 normal{0, 0, 0}; // outward
            double offset = 0.0;  // the plane: dot(normal, x) = offset, every point of the part has dot <= offset
            double area = 0.0;
            std::vector<std::size_t> triangles;
        };

        std::vector<HullFace> FlatHullFaces(const Mesh &hull)
        {
            const auto count = hull.triangles.size();
            std::vector<Vec3> normals(count);
            std::vector<double> areas(count);
            std::unordered_map<std::uint64_t, std::array<std::size_t, 2>> edges;
            const auto key = [](std::uint32_t a, std::uint32_t b)
            { return (std::uint64_t{(std::min)(a, b)} << 32) | (std::max)(a, b); };
            for (std::size_t triangle = 0; triangle < count; ++triangle)
            {
                const auto area = AreaVector(hull.positions, hull.triangles[triangle]);
                areas[triangle] = 0.5 * Length(area);
                normals[triangle] = Normalized(area);
                for (int corner = 0; corner < 3; ++corner)
                {
                    const auto edge = key(hull.triangles[triangle][corner], hull.triangles[triangle][(corner + 1) % 3]);
                    auto [it, inserted] = edges.try_emplace(edge, std::array<std::size_t, 2>{triangle, count});
                    if (!inserted)
                    {
                        it->second[1] = triangle;
                    }
                }
            }

            // Grow faces from the largest triangles: a neighbor joins while its normal is within 2 degrees of the
            // seed's and its center within 0.2 mm of the seed's plane (gently curved walls still count as flat).
            std::vector<std::size_t> order(count);
            std::iota(order.begin(), order.end(), std::size_t{0});
            std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return areas[a] > areas[b]; });
            const double cosLimit = std::cos(2.0 * 3.14159265358979323846 / 180.0);
            std::vector<bool> used(count, false);
            std::vector<HullFace> faces;
            for (const auto seed : order)
            {
                if (used[seed] || areas[seed] <= 0.0)
                {
                    continue;
                }
                HullFace face;
                const auto seedNormal = normals[seed];
                const double seedOffset = Dot(seedNormal, hull.positions[hull.triangles[seed][0]]);
                std::vector<std::size_t> stack{seed};
                used[seed] = true;
                Vec3 weighted{0, 0, 0};
                while (!stack.empty())
                {
                    const auto triangle = stack.back();
                    stack.pop_back();
                    face.triangles.push_back(triangle);
                    face.area += areas[triangle];
                    weighted = Add(weighted, Scale(normals[triangle], areas[triangle]));
                    for (int corner = 0; corner < 3; ++corner)
                    {
                        const auto &pair = edges[key(hull.triangles[triangle][corner],
                                                     hull.triangles[triangle][(corner + 1) % 3])];
                        const auto neighbor = pair[0] == triangle ? pair[1] : pair[0];
                        if (neighbor >= count || used[neighbor] || Dot(normals[neighbor], seedNormal) < cosLimit)
                        {
                            continue;
                        }
                        const auto &t = hull.triangles[neighbor];
                        const auto center =
                            Scale(Add(Add(hull.positions[t[0]], hull.positions[t[1]]), hull.positions[t[2]]), 1.0 / 3.0);
                        if (std::abs(Dot(seedNormal, center) - seedOffset) > 0.2)
                        {
                            continue;
                        }
                        used[neighbor] = true;
                        stack.push_back(neighbor);
                    }
                }
                face.normal = Normalized(weighted);
                face.offset = -std::numeric_limits<double>::infinity();
                for (const auto &position : hull.positions)
                {
                    face.offset = (std::max)(face.offset, Dot(face.normal, position));
                }
                faces.push_back(std::move(face));
            }
            std::sort(faces.begin(), faces.end(), [](const HullFace &a, const HullFace &b) { return a.area > b.area; });
            return faces;
        }

        // Whether the part, standing on this face, has its center of mass above the face (so it does not tip over).
        bool IsStable(const HullFace &face, const Mesh &hull, const Vec3 &centroid)
        {
            const auto point = Sub(centroid, Scale(face.normal, Dot(face.normal, centroid) - face.offset));
            for (const auto triangle : face.triangles)
            {
                const auto &t = hull.triangles[triangle];
                bool inside = true;
                for (int corner = 0; corner < 3 && inside; ++corner)
                {
                    const auto &a = hull.positions[t[corner]];
                    const auto &b = hull.positions[t[(corner + 1) % 3]];
                    inside = Dot(Cross(Sub(b, a), Sub(point, a)), face.normal) >= -1e-9;
                }
                if (inside)
                {
                    return true;
                }
            }
            return false;
        }

        // Surface of the part lying in the face's plane (within a first layer): what actually touches the bed.
        double ContactArea(const HullFace &face, const Mesh &mesh, const std::vector<Vec3> &normals,
                           const std::vector<double> &areas)
        {
            constexpr double Tolerance = 0.2; // mm
            const double cosLimit = std::cos(10.0 * 3.14159265358979323846 / 180.0);
            double contact = 0.0;
            for (std::size_t triangle = 0; triangle < mesh.triangles.size(); ++triangle)
            {
                if (Dot(normals[triangle], face.normal) < cosLimit)
                {
                    continue;
                }
                const auto &t = mesh.triangles[triangle];
                bool onPlane = true;
                for (int corner = 0; corner < 3 && onPlane; ++corner)
                {
                    onPlane = face.offset - Dot(face.normal, mesh.positions[t[corner]]) <= Tolerance;
                }
                if (onPlane)
                {
                    contact += areas[triangle];
                }
            }
            return contact;
        }

        // The rotation that rests the part on its largest flat face (normal turned to -Z).
        Matrix LayFlatRotation(const manifold::Manifold &solid)
        {
            const auto hull = ToMesh(solid.Hull());
            if (hull.triangles.empty())
            {
                return Identity;
            }
            const auto faces = FlatHullFaces(hull);
            const auto mesh = ToMesh(solid);
            const auto centroid = Centroid(mesh);
            std::vector<Vec3> normals(mesh.triangles.size());
            std::vector<double> areas(mesh.triangles.size());
            for (std::size_t triangle = 0; triangle < mesh.triangles.size(); ++triangle)
            {
                const auto area = AreaVector(mesh.positions, mesh.triangles[triangle]);
                areas[triangle] = 0.5 * Length(area);
                normals[triangle] = Normalized(area);
            }

            // The largest hull faces are the candidates; among the stable ones, the most contact wins (ties within
            // 1 mm^2 go to the larger face). Without contact anywhere (a round part) the largest stable face wins.
            constexpr std::size_t Candidates = 32;
            const HullFace *best = nullptr;
            double bestContact = -1.0;
            for (std::size_t index = 0; index < faces.size() && index < Candidates; ++index)
            {
                const auto &face = faces[index];
                if (!IsStable(face, hull, centroid))
                {
                    continue;
                }
                const double contact = ContactArea(face, mesh, normals, areas);
                if (contact > bestContact + 1.0)
                {
                    best = &face;
                    bestContact = contact;
                }
            }
            if (best == nullptr)
            {
                best = &faces.front();
            }
            return RotationBetween(best->normal, {0, 0, -1});
        }

        // Andrew's monotone chain; counter-clockwise, without collinear points.
        std::vector<std::array<double, 2>> ConvexHull2d(std::vector<std::array<double, 2>> points)
        {
            std::sort(points.begin(), points.end());
            points.erase(std::unique(points.begin(), points.end()), points.end());
            if (points.size() < 3)
            {
                return points;
            }
            const auto cross = [](const auto &o, const auto &a, const auto &b)
            { return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]); };
            std::vector<std::array<double, 2>> hull(2 * points.size());
            std::size_t size = 0;
            for (const auto &point : points)
            {
                while (size >= 2 && cross(hull[size - 2], hull[size - 1], point) <= 0)
                {
                    --size;
                }
                hull[size++] = point;
            }
            const auto lower = size + 1;
            for (std::size_t index = points.size() - 1; index-- > 0;)
            {
                while (size >= lower && cross(hull[size - 2], hull[size - 1], points[index]) <= 0)
                {
                    --size;
                }
                hull[size++] = points[index];
            }
            hull.resize(size - 1);
            return hull;
        }

        // The turn about Z giving the smallest axis-aligned footprint (the minimum-area rectangle has a side along a
        // hull edge), with the longer side along X.
        Matrix SmallestFootprint(const std::vector<Vec3> &points)
        {
            std::vector<std::array<double, 2>> flat;
            flat.reserve(points.size());
            for (const auto &point : points)
            {
                flat.push_back({point[0], point[1]});
            }
            const auto hull = ConvexHull2d(std::move(flat));
            if (hull.size() < 3)
            {
                return Identity;
            }
            double bestArea = std::numeric_limits<double>::infinity(), bestAngle = 0.0, bestWidth = 0, bestDepth = 0;
            for (std::size_t edge = 0; edge < hull.size(); ++edge)
            {
                const auto &a = hull[edge];
                const auto &b = hull[(edge + 1) % hull.size()];
                const double angle = -std::atan2(b[1] - a[1], b[0] - a[0]);
                const double c = std::cos(angle), s = std::sin(angle);
                double minX = 1e300, maxX = -1e300, minY = 1e300, maxY = -1e300;
                for (const auto &p : hull)
                {
                    const double x = c * p[0] - s * p[1], y = s * p[0] + c * p[1];
                    minX = (std::min)(minX, x);
                    maxX = (std::max)(maxX, x);
                    minY = (std::min)(minY, y);
                    maxY = (std::max)(maxY, y);
                }
                const double area = (maxX - minX) * (maxY - minY);
                if (area < bestArea - 1e-9)
                {
                    bestArea = area;
                    bestAngle = angle;
                    bestWidth = maxX - minX;
                    bestDepth = maxY - minY;
                }
            }
            if (bestDepth > bestWidth)
            {
                bestAngle += 3.14159265358979323846 / 2.0;
            }
            return RotationZ(bestAngle);
        }

        Bounds RotatedBounds(const Matrix &rotation, const std::vector<Vec3> &points)
        {
            Bounds bounds;
            for (const auto &point : points)
            {
                bounds.Add(Multiply(rotation, point));
            }
            return bounds;
        }

        std::size_t ColumnCount(std::size_t count)
        {
            const double value = std::sqrt(static_cast<double>(count));
            const double rounded = std::round(value);
            return static_cast<std::size_t>(value > rounded ? rounded + 1 : (std::max)(rounded, 1.0));
        }

        std::string FormatMm(double width, double depth)
        {
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%.0f x %.0f mm", width, depth);
            return buffer;
        }
    } // namespace

    BedArea ReadBedArea(const std::optional<std::string> &projectSettings)
    {
        BedArea bed;
        if (!projectSettings)
        {
            return bed;
        }
        const auto &json = *projectSettings;
        const auto keyAt = json.find("\"printable_area\"");
        const auto open = keyAt == std::string::npos ? std::string::npos : json.find('[', keyAt);
        const auto close = open == std::string::npos ? std::string::npos : json.find(']', open);
        if (close == std::string::npos)
        {
            return bed;
        }
        // Points are strings like "0x0", "256x0", "256x256".
        double minX = 1e300, minY = 1e300, maxX = -1e300, maxY = -1e300;
        std::size_t points = 0;
        for (auto quote = json.find('"', open); quote != std::string::npos && quote < close;)
        {
            const auto end = json.find('"', quote + 1);
            if (end == std::string::npos || end > close)
            {
                break;
            }
            double x = 0, y = 0;
            if (std::sscanf(json.substr(quote + 1, end - quote - 1).c_str(), "%lfx%lf", &x, &y) == 2)
            {
                minX = (std::min)(minX, x);
                maxX = (std::max)(maxX, x);
                minY = (std::min)(minY, y);
                maxY = (std::max)(maxY, y);
                ++points;
            }
            quote = json.find('"', end + 1);
        }
        if (points >= 3 && maxX - minX > 1.0 && maxY - minY > 1.0)
        {
            bed = {minX, minY, maxX - minX, maxY - minY, true};
        }
        return bed;
    }

    Vec3 PlateOrigin(std::size_t index, std::size_t count, const BedArea &bed)
    {
        const auto columns = ColumnCount(count);
        const auto column = index % columns, row = index / columns;
        return {static_cast<double>(column) * bed.width * (1.0 + PlateGap),
                -static_cast<double>(row) * bed.depth * (1.0 + PlateGap), 0.0};
    }

    Vec3 Apply(const Placement &placement, const Vec3 &point)
    {
        return Add(Multiply(placement.rotation, point), placement.translation);
    }

    std::vector<std::string> PartNames(const std::vector<Part> &parts, const std::vector<Rgb> &palette)
    {
        std::vector<std::string> names;
        std::unordered_map<std::uint16_t, std::size_t> countByLabel;
        for (const auto &part : parts)
        {
            names.push_back(ToHex(palette[part.label]).substr(1) + "_part" + std::to_string(++countByLabel[part.label]));
        }
        return names;
    }

    Layout PlanLayout(const std::vector<Part> &parts, const std::vector<Rgb> &palette, const BedArea &bed,
                      const LayoutOptions &options)
    {
        const auto names = PartNames(parts, palette);
        Layout layout;
        layout.bed = bed;
        layout.placements.resize(parts.size());
        const auto assembled = [&]()
        {
            layout.mode = LayoutMode::Assembled;
            layout.layFlat = false;
            layout.placements.assign(parts.size(), Placement{});
            layout.plates.assign(1, Plate{});
            layout.plates[0].parts.resize(parts.size());
            std::iota(layout.plates[0].parts.begin(), layout.plates[0].parts.end(), std::size_t{0});
            layout.oversizedParts = 0;
            return layout;
        };
        if (options.mode == LayoutMode::Assembled || parts.empty())
        {
            return assembled();
        }
        layout.mode = LayoutMode::Plates;
        layout.layFlat = options.layFlat;

        // Orient each part: optionally on its largest flat face, then turned about Z to its smallest footprint.
        struct Item
        {
            std::size_t part = 0;
            Matrix rotation = Identity;
            Bounds bounds; // of the rotated part
        };
        std::vector<Item> items(parts.size());
        for (std::size_t index = 0; index < parts.size(); ++index)
        {
            auto &item = items[index];
            item.part = index;
            const auto hull = ToMesh(parts[index].solid.Hull()).positions;
            const auto down = options.layFlat ? LayFlatRotation(parts[index].solid) : Identity;
            std::vector<Vec3> turned(hull.size());
            for (std::size_t point = 0; point < hull.size(); ++point)
            {
                turned[point] = Multiply(down, hull[point]);
            }
            item.rotation = Multiply(SmallestFootprint(turned), down);
            item.bounds = RotatedBounds(item.rotation, hull);
        }

        // Pack each color in rows ("shelves"), deepest parts first, on as many plates as it needs.
        const double margin = (std::max)(0.0, (std::min)({options.margin, bed.width / 4, bed.depth / 4}));
        const double usableWidth = bed.width - 2 * margin, usableDepth = bed.depth - 2 * margin;
        const double spacing = (std::max)(0.0, options.spacing);
        constexpr double Slack = 1e-6;
        struct Spot
        {
            std::size_t item = 0;
            double x = 0, y = 0; // the footprint's corner on the usable area
            bool turned = false; // a quarter turn about Z to fit
        };
        struct Shelf
        {
            double y = 0, height = 0, x = 0;
        };
        struct Sheet
        {
            std::uint16_t label = 0;
            std::vector<Shelf> shelves;
            double usedDepth = 0;
            std::vector<Spot> spots;
            bool oversized = false;
        };
        std::vector<Sheet> sheets;

        std::vector<std::uint16_t> labels;
        for (const auto &part : parts)
        {
            labels.push_back(part.label);
        }
        std::sort(labels.begin(), labels.end());
        labels.erase(std::unique(labels.begin(), labels.end()), labels.end());

        for (const auto label : labels)
        {
            std::vector<std::size_t> order;
            for (std::size_t index = 0; index < items.size(); ++index)
            {
                if (parts[index].label == label)
                {
                    order.push_back(index);
                }
            }
            const auto firstSheet = sheets.size();
            std::sort(order.begin(), order.end(),
                      [&](std::size_t a, std::size_t b)
                      {
                          const auto sa = items[a].bounds.Size(), sb = items[b].bounds.Size();
                          return sa[1] != sb[1] ? sa[1] > sb[1] : sa[0] > sb[0];
                      });
            for (const auto index : order)
            {
                const auto size = items[index].bounds.Size();
                // Landscape (wider than deep) when that fits, else a quarter turn.
                bool turned = false;
                double width = size[0], depth = size[1];
                if (width > usableWidth + Slack && depth <= usableWidth + Slack && width <= usableDepth + Slack)
                {
                    std::swap(width, depth);
                    turned = true;
                }
                if (width > usableWidth + Slack || depth > usableDepth + Slack)
                {
                    Sheet sheet;
                    sheet.label = label;
                    sheet.oversized = true;
                    sheet.spots.push_back({index, 0, 0, false});
                    sheets.push_back(std::move(sheet));
                    ++layout.oversizedParts;
                    layout.warnings.push_back(names[index] + " is " + FormatMm(size[0], size[1]) +
                                              ", larger than the " + FormatMm(bed.width, bed.depth) +
                                              " bed: it has a plate of its own and hangs over the edges.");
                    continue;
                }
                bool placed = false;
                for (auto sheet = firstSheet; sheet < sheets.size() && !placed; ++sheet)
                {
                    auto &current = sheets[sheet];
                    if (current.oversized)
                    {
                        continue;
                    }
                    for (auto &shelf : current.shelves)
                    {
                        if (shelf.x + width <= usableWidth + Slack && depth <= shelf.height + Slack)
                        {
                            current.spots.push_back({index, shelf.x, shelf.y, turned});
                            shelf.x += width + spacing;
                            placed = true;
                            break;
                        }
                    }
                    if (!placed && current.usedDepth + depth <= usableDepth + Slack)
                    {
                        current.shelves.push_back({current.usedDepth, depth, width + spacing});
                        current.spots.push_back({index, 0, current.usedDepth, turned});
                        current.usedDepth += depth + spacing;
                        placed = true;
                    }
                }
                if (!placed)
                {
                    Sheet sheet;
                    sheet.label = label;
                    sheet.shelves.push_back({0, depth, width + spacing});
                    sheet.spots.push_back({index, 0, 0, turned});
                    sheet.usedDepth = depth + spacing;
                    sheets.push_back(std::move(sheet));
                }
            }
        }

        const auto plateLimit = std::clamp<std::size_t>(options.maxPlates, 1, MaxPlates);
        if (sheets.size() > plateLimit)
        {
            auto warnings = std::move(layout.warnings);
            assembled();
            layout.warnings = std::move(warnings);
            layout.warnings.push_back("One plate per color needs " + std::to_string(sheets.size()) +
                                      " plates, more than the limit of " + std::to_string(plateLimit) +
                                      ": the parts were left assembled on one plate.");
            return layout;
        }

        // Place: each plate's content is centered on its bed.
        layout.plates.resize(sheets.size());
        std::unordered_map<std::uint16_t, std::size_t> platesOfColor;
        for (const auto &sheet : sheets)
        {
            ++platesOfColor[sheet.label];
        }
        std::unordered_map<std::uint16_t, std::size_t> seenOfColor;
        for (std::size_t index = 0; index < sheets.size(); ++index)
        {
            const auto &sheet = sheets[index];
            auto &plate = layout.plates[index];
            plate.origin = PlateOrigin(index, sheets.size(), bed);
            plate.label = sheet.label;
            plate.colorPlate = seenOfColor[sheet.label]++;
            plate.colorPlates = platesOfColor[sheet.label];

            // The footprint of each spot, then of the whole sheet.
            double usedWidth = 0, usedDepth = 0;
            for (const auto &spot : sheet.spots)
            {
                const auto size = items[spot.item].bounds.Size();
                usedWidth = (std::max)(usedWidth, spot.x + (spot.turned ? size[1] : size[0]));
                usedDepth = (std::max)(usedDepth, spot.y + (spot.turned ? size[0] : size[1]));
            }
            const double offsetX = bed.minX + (bed.width - usedWidth) / 2;
            const double offsetY = bed.minY + (bed.depth - usedDepth) / 2;

            for (const auto &spot : sheet.spots)
            {
                const auto &item = items[spot.item];
                auto rotation = item.rotation;
                auto bounds = item.bounds;
                if (spot.turned)
                {
                    // A quarter turn: (x, y) -> (-y, x).
                    const Matrix quarter{0, -1, 0, 1, 0, 0, 0, 0, 1};
                    rotation = Multiply(quarter, rotation);
                    Bounds turned;
                    turned.Add({-item.bounds.max[1], item.bounds.min[0], item.bounds.min[2]});
                    turned.Add({-item.bounds.min[1], item.bounds.max[0], item.bounds.max[2]});
                    bounds = turned;
                }
                auto &placement = layout.placements[spot.item];
                placement.rotation = rotation;
                placement.plate = index;
                placement.translation = {plate.origin[0] + offsetX + spot.x - bounds.min[0],
                                         plate.origin[1] + offsetY + spot.y - bounds.min[1], -bounds.min[2]};
                plate.parts.push_back(spot.item);
            }
        }
        return layout;
    }

} // namespace mfa::split
