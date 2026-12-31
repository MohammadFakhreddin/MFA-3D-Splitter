#include "PartExtraction.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

namespace mfa::split
{
    namespace
    {
        constexpr std::uint32_t Far = (std::numeric_limits<std::uint32_t>::max)();

        std::string ErrorName(manifold::Manifold::Error error)
        {
            using Error = manifold::Manifold::Error;
            switch (error)
            {
            case Error::NoError:
                return "no error";
            case Error::NonFiniteVertex:
                return "non-finite vertex";
            case Error::NotManifold:
                return "not manifold";
            case Error::VertexOutOfBounds:
                return "vertex index out of bounds";
            default:
                return "error " + std::to_string(static_cast<int>(error));
            }
        }

        // A signed distance in mm, sampled at voxel centers: positive inside the set, negative outside, and zero
        // halfway between a voxel in the set and its neighbor outside it.
        template <typename InSet>
        std::vector<float> SignedField(const VoxelGrid &grid, InSet inSet)
        {
            std::vector<std::uint32_t> toInside(grid.count), toOutside(grid.count);
            for (std::size_t index = 0; index < grid.count; ++index)
            {
                const bool inside = inSet(index);
                toInside[index] = inside ? 0u : Far;
                toOutside[index] = inside ? Far : 0u;
            }
            SquaredDistanceTransform(grid, toInside, nullptr);
            SquaredDistanceTransform(grid, toOutside, nullptr);

            std::vector<float> field(grid.count);
            for (std::size_t index = 0; index < grid.count; ++index)
            {
                const double distance = toInside[index] == 0 ? std::sqrt(double(toOutside[index]))
                                                             : -std::sqrt(double(toInside[index]));
                field[index] = static_cast<float>(distance * grid.pitch);
            }
            return field;
        }

        // Separable Gaussian blur of a voxel field (sigma in voxels; edges are clamped). A distance field computed on
        // voxels has terraces one voxel wide, and its zero surface inherits them as a staircase. Blurring the field
        // before extracting the surface leaves a smooth wall that still follows the same color boundary.
        void GaussianBlur(const VoxelGrid &grid, std::vector<float> &field, double sigma)
        {
            if (sigma <= 0.0)
            {
                return;
            }
            const int radius = static_cast<int>(std::ceil(3.0 * sigma));
            std::vector<float> kernel(static_cast<std::size_t>(2 * radius + 1));
            double sum = 0.0;
            for (int offset = -radius; offset <= radius; ++offset)
            {
                const double weight = std::exp(-0.5 * (offset * offset) / (sigma * sigma));
                kernel[static_cast<std::size_t>(offset + radius)] = static_cast<float>(weight);
                sum += weight;
            }
            for (auto &weight : kernel)
            {
                weight = static_cast<float>(weight / sum);
            }

            const int longest = (std::max)({grid.dims[0], grid.dims[1], grid.dims[2]});
            std::vector<float> line(static_cast<std::size_t>(longest));
            for (int axis = 0; axis < 3; ++axis)
            {
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                const int count = grid.dims[axis];
                const std::size_t stride = grid.strides[axis];
                for (int y = 0; y < grid.dims[v]; ++y)
                {
                    for (int x = 0; x < grid.dims[u]; ++x)
                    {
                        const std::size_t first = static_cast<std::size_t>(x) * grid.strides[u] +
                                                  static_cast<std::size_t>(y) * grid.strides[v];
                        for (int i = 0; i < count; ++i)
                        {
                            line[static_cast<std::size_t>(i)] = field[first + static_cast<std::size_t>(i) * stride];
                        }
                        for (int i = 0; i < count; ++i)
                        {
                            float value = 0.0f;
                            for (int offset = -radius; offset <= radius; ++offset)
                            {
                                const int source = (std::clamp)(i + offset, 0, count - 1);
                                value += kernel[static_cast<std::size_t>(offset + radius)] *
                                         line[static_cast<std::size_t>(source)];
                            }
                            field[first + static_cast<std::size_t>(i) * stride] = value;
                        }
                    }
                }
            }
        }

        // Trilinear interpolation of a voxel-center field; everything beyond the outermost voxel centers gets
        // `outside`, a negative value that closes every level set at the grid boundary.
        double SampleField(const VoxelGrid &grid, const std::vector<float> &field, const manifold::vec3 &point,
                           double outside)
        {
            double g[3];
            int base[3];
            double t[3];
            for (int axis = 0; axis < 3; ++axis)
            {
                g[axis] = (point[axis] - grid.origin[axis]) / grid.pitch - 0.5;
                if (!(g[axis] >= 0.0) || g[axis] > grid.dims[axis] - 1)
                {
                    return outside;
                }
                base[axis] = (std::min)(static_cast<int>(g[axis]), grid.dims[axis] - 2);
                t[axis] = g[axis] - base[axis];
            }
            double value = 0.0;
            for (int corner = 0; corner < 8; ++corner)
            {
                double weight = 1.0;
                std::size_t index = 0;
                for (int axis = 0; axis < 3; ++axis)
                {
                    const int bit = (corner >> axis) & 1;
                    weight *= bit ? t[axis] : 1.0 - t[axis];
                    index += static_cast<std::size_t>(base[axis] + bit) * grid.strides[axis];
                }
                value += weight * field[index];
            }
            return value;
        }

        // The world-space box around every voxel the predicate selects, padded by two voxels.
        template <typename InSet>
        manifold::Box FieldBounds(const VoxelGrid &grid, InSet inSet, double extraVoxels)
        {
            int lo[3] = {grid.dims[0], grid.dims[1], grid.dims[2]};
            int hi[3] = {-1, -1, -1};
            for (int z = 0; z < grid.dims[2]; ++z)
            {
                for (int y = 0; y < grid.dims[1]; ++y)
                {
                    for (int x = 0; x < grid.dims[0]; ++x)
                    {
                        const std::size_t index = x * grid.strides[0] + y * grid.strides[1] + z * grid.strides[2];
                        if (inSet(index))
                        {
                            const int c[3] = {x, y, z};
                            for (int axis = 0; axis < 3; ++axis)
                            {
                                lo[axis] = (std::min)(lo[axis], c[axis]);
                                hi[axis] = (std::max)(hi[axis], c[axis]);
                            }
                        }
                    }
                }
            }
            const auto low = grid.Center(lo[0], lo[1], lo[2]);
            const auto high = grid.Center(hi[0], hi[1], hi[2]);
            const double pad = (2.0 + extraVoxels) * grid.pitch;
            return manifold::Box({low[0] - pad, low[1] - pad, low[2] - pad}, {high[0] + pad, high[1] + pad, high[2] + pad});
        }

        template <typename InSet>
        manifold::Manifold LevelSetOf(const VoxelGrid &grid, InSet inSet, double smoothing)
        {
            auto field = SignedField(grid, inSet);
            GaussianBlur(grid, field, smoothing);
            return manifold::Manifold::LevelSet(
                [&](manifold::vec3 point) { return SampleField(grid, field, point, -grid.pitch); },
                FieldBounds(grid, inSet, smoothing), grid.pitch);
        }

        manifold::Manifold ImportSolid(const LabeledMesh &mesh, const VoxelGrid &grid, double smoothing,
                                       PartReport &report, int &solidId)
        {
            manifold::MeshGL64 meshGL;
            meshGL.numProp = 3;
            meshGL.vertProperties.reserve(mesh.positions.size() * 3);
            for (const auto &position : mesh.positions)
            {
                meshGL.vertProperties.insert(meshGL.vertProperties.end(), position.begin(), position.end());
            }
            meshGL.triVerts.reserve(mesh.triangles.size() * 3);
            for (const auto &triangle : mesh.triangles)
            {
                meshGL.triVerts.insert(meshGL.triVerts.end(), triangle.begin(), triangle.end());
            }
            meshGL.Merge(); // stitches open edges whose vertices coincide

            manifold::Manifold solid(meshGL);
            if (solid.Status() == manifold::Manifold::Error::NoError && !solid.IsEmpty())
            {
                // Booleans keep this ID on every output triangle that comes from the original surface. A Manifold
                // built from a mesh is not an "original" (its OriginalID() is -1) until AsOriginal() makes it one.
                solid = solid.AsOriginal();
                solidId = solid.OriginalID();
                // Overlapping shells would be counted twice; unioning them resolves the overlap.
                auto shells = solid.Decompose();
                if (shells.size() > 1)
                {
                    solid = manifold::Manifold::BatchBoolean(shells, manifold::OpType::Add);
                }
                return solid;
            }

            report.usedVoxelSolid = true;
            report.importError = ErrorName(solid.Status());
            const auto voxelSolid =
                LevelSetOf(grid, [&](std::size_t index) { return grid.solid[index] != 0; }, smoothing).AsOriginal();
            solidId = voxelSolid.OriginalID();
            return voxelSolid;
        }

        // Measures the walls between colors: every part triangle that did not come from the original surface. For
        // each edge shared by two wall triangles, the angle between their normals says how much the wall bends there;
        // a voxel staircase shows up as many edges near 45 or 90 degrees.
        void MeasureWalls(const std::vector<Part> &parts, int solidId, PartReport &report)
        {
            double angleSum = 0.0;
            std::size_t sharp = 0;
            for (const auto &part : parts)
            {
                const auto meshGL = part.solid.GetMeshGL64();
                const auto triangleCount = meshGL.NumTri();
                std::vector<std::uint8_t> wall(triangleCount, 0);
                for (std::size_t run = 0; run + 1 < meshGL.runIndex.size(); ++run)
                {
                    if (static_cast<int>(meshGL.runOriginalID[run]) == solidId)
                    {
                        continue;
                    }
                    for (auto corner = meshGL.runIndex[run]; corner < meshGL.runIndex[run + 1]; corner += 3)
                    {
                        wall[corner / 3] = 1;
                    }
                }

                const auto position = [&](std::uint64_t vertex)
                {
                    return Vec3{meshGL.vertProperties[vertex * meshGL.numProp + 0],
                                meshGL.vertProperties[vertex * meshGL.numProp + 1],
                                meshGL.vertProperties[vertex * meshGL.numProp + 2]};
                };
                // Outer-surface patches: outer triangles joined through shared vertices.
                {
                    std::vector<std::uint64_t> parent(meshGL.NumVert());
                    std::iota(parent.begin(), parent.end(), std::uint64_t{0});
                    const auto find = [&](std::uint64_t v)
                    {
                        while (parent[v] != v)
                        {
                            v = parent[v] = parent[parent[v]];
                        }
                        return v;
                    };
                    for (std::size_t triangle = 0; triangle < triangleCount; ++triangle)
                    {
                        if (!wall[triangle])
                        {
                            const auto a = find(meshGL.triVerts[triangle * 3]);
                            parent[find(meshGL.triVerts[triangle * 3 + 1])] = a;
                            parent[find(meshGL.triVerts[triangle * 3 + 2])] = a;
                        }
                    }
                    std::unordered_map<std::uint64_t, double> patchArea;
                    for (std::size_t triangle = 0; triangle < triangleCount; ++triangle)
                    {
                        if (!wall[triangle])
                        {
                            const auto a = position(meshGL.triVerts[triangle * 3]);
                            const auto b = position(meshGL.triVerts[triangle * 3 + 1]);
                            const auto c = position(meshGL.triVerts[triangle * 3 + 2]);
                            patchArea[find(meshGL.triVerts[triangle * 3])] += 0.5 * Length(Cross(Sub(b, a), Sub(c, a)));
                        }
                    }
                    for (const auto &[root, area] : patchArea)
                    {
                        if (area < 1.0)
                        {
                            ++report.surfaceSlivers;
                            report.surfaceSliverArea += area;
                        }
                    }
                }

                std::vector<Vec3> normals(triangleCount);
                for (std::size_t triangle = 0; triangle < triangleCount; ++triangle)
                {
                    const auto a = position(meshGL.triVerts[triangle * 3 + 0]);
                    const auto b = position(meshGL.triVerts[triangle * 3 + 1]);
                    const auto c = position(meshGL.triVerts[triangle * 3 + 2]);
                    const auto area = Cross(Sub(b, a), Sub(c, a));
                    const double length = Length(area);
                    normals[triangle] = length > 0.0 ? Scale(area, 1.0 / length) : Vec3{0, 0, 0};
                    if (wall[triangle])
                    {
                        report.wallArea += 0.5 * length;
                    }
                }

                std::unordered_map<std::uint64_t, std::size_t> firstTriangle;
                for (std::size_t triangle = 0; triangle < triangleCount; ++triangle)
                {
                    if (!wall[triangle])
                    {
                        continue;
                    }
                    for (int corner = 0; corner < 3; ++corner)
                    {
                        const auto from = meshGL.triVerts[triangle * 3 + corner];
                        const auto to = meshGL.triVerts[triangle * 3 + (corner + 1) % 3];
                        const auto key = ((std::min)(from, to) << 32) | (std::max)(from, to);
                        const auto [found, inserted] = firstTriangle.try_emplace(key, triangle);
                        if (inserted)
                        {
                            continue;
                        }
                        const double cosine = (std::clamp)(Dot(normals[found->second], normals[triangle]), -1.0, 1.0);
                        const double degrees = std::acos(cosine) * 180.0 / 3.14159265358979323846;
                        angleSum += degrees;
                        sharp += degrees > 30.0 ? 1 : 0;
                        ++report.wallEdges;
                    }
                }
            }
            if (report.wallEdges > 0)
            {
                report.meanWallAngle = angleSum / static_cast<double>(report.wallEdges);
                report.sharpWallFraction = static_cast<double>(sharp) / static_cast<double>(report.wallEdges);
            }
        }

        struct Piece
        {
            std::uint16_t label;
            manifold::Manifold solid;
            double volume;
            double surfaceArea; // mm^2 of the original outer surface
        };

        // Measures each piece's outer surface and finds which pieces touch: two pieces share a wall exactly where
        // the same cut produced both sides, so their wall vertices coincide. Returns, per piece, its neighbors
        // with the number of wall vertices they share.
        std::vector<std::vector<std::pair<std::size_t, std::size_t>>> MeasurePieces(std::vector<Piece> &pieces,
                                                                                    int solidId)
        {
            using Key = std::tuple<std::int64_t, std::int64_t, std::int64_t, std::size_t>;
            std::vector<Key> wallVertices;
            for (std::size_t index = 0; index < pieces.size(); ++index)
            {
                const auto meshGL = pieces[index].solid.GetMeshGL64();
                std::vector<std::uint8_t> onWall(meshGL.NumVert(), 0);
                const auto position = [&](std::uint64_t vertex)
                {
                    return Vec3{meshGL.vertProperties[vertex * meshGL.numProp + 0],
                                meshGL.vertProperties[vertex * meshGL.numProp + 1],
                                meshGL.vertProperties[vertex * meshGL.numProp + 2]};
                };
                for (std::size_t run = 0; run + 1 < meshGL.runIndex.size(); ++run)
                {
                    const bool outer = static_cast<int>(meshGL.runOriginalID[run]) == solidId;
                    for (auto corner = meshGL.runIndex[run]; corner < meshGL.runIndex[run + 1]; corner += 3)
                    {
                        const auto a = meshGL.triVerts[corner], b = meshGL.triVerts[corner + 1],
                                   c = meshGL.triVerts[corner + 2];
                        if (outer)
                        {
                            pieces[index].surfaceArea +=
                                0.5 * Length(Cross(Sub(position(b), position(a)), Sub(position(c), position(a))));
                        }
                        else
                        {
                            onWall[a] = onWall[b] = onWall[c] = 1;
                        }
                    }
                }
                for (std::size_t vertex = 0; vertex < onWall.size(); ++vertex)
                {
                    if (onWall[vertex])
                    {
                        const auto p = position(vertex);
                        wallVertices.emplace_back(std::llround(p[0] * 1e5), std::llround(p[1] * 1e5),
                                                  std::llround(p[2] * 1e5), index);
                    }
                }
            }

            std::sort(wallVertices.begin(), wallVertices.end());
            std::map<std::pair<std::size_t, std::size_t>, std::size_t> contact;
            for (std::size_t first = 0; first < wallVertices.size();)
            {
                std::size_t last = first + 1;
                const auto same = [&](const Key &a, const Key &b)
                { return std::get<0>(a) == std::get<0>(b) && std::get<1>(a) == std::get<1>(b) && std::get<2>(a) == std::get<2>(b); };
                while (last < wallVertices.size() && same(wallVertices[first], wallVertices[last]))
                {
                    ++last;
                }
                for (std::size_t i = first; i < last; ++i)
                {
                    for (std::size_t j = i + 1; j < last; ++j)
                    {
                        const auto a = std::get<3>(wallVertices[i]), b = std::get<3>(wallVertices[j]);
                        if (a != b)
                        {
                            ++contact[{(std::min)(a, b), (std::max)(a, b)}];
                        }
                    }
                }
                first = last;
            }

            std::vector<std::vector<std::pair<std::size_t, std::size_t>>> neighbors(pieces.size());
            for (const auto &[pair, count] : contact)
            {
                neighbors[pair.first].emplace_back(pair.second, count);
                neighbors[pair.second].emplace_back(pair.first, count);
            }
            return neighbors;
        }
    } // namespace

    std::vector<Part> ExtractParts(const LabeledMesh &mesh, const VoxelGrid &grid, const PartOptions &options,
                                   PartReport &report, const LogFunction &log)
    {
        int solidId = -1;
        auto remaining = ImportSolid(mesh, grid, options.wallSmoothing, report, solidId);
        report.surfaceId = solidId;
        report.solidVolume = remaining.Volume();
        if (report.usedVoxelSolid && log)
        {
            log("  mesh import failed (" + report.importError + "), using the voxel surface instead");
        }

        // Every label that some voxel carries, and its random-walk probability over the grid.
        std::vector<std::uint8_t> seen(65536, 0);
        for (std::size_t index = 0; index < grid.count; ++index)
        {
            seen[grid.labels[index]] = 1;
        }
        std::vector<std::uint16_t> voxelLabels;
        for (std::size_t voxelLabel = 1; voxelLabel < seen.size(); ++voxelLabel)
        {
            if (seen[voxelLabel])
            {
                voxelLabels.push_back(static_cast<std::uint16_t>(voxelLabel));
            }
        }
        if (log)
        {
            log("  placing the walls inside the solid (volumetric random walk, " + std::to_string(voxelLabels.size()) +
                " colors)");
        }
        const auto probabilities = SolveLabelProbabilities(grid, voxelLabels, options.fieldOptions, report.field);

        // A cutter's field: the label's probability minus the best one among `rivals`. Positive where it wins,
        // zero on the walls, and smooth because the probabilities are harmonic.
        const auto labelField = [&](std::size_t slot, const std::vector<std::size_t> &rivals)
        {
            std::vector<float> field(grid.count);
            for (std::size_t index = 0; index < grid.count; ++index)
            {
                float other = 0.0f;
                for (const auto s : rivals)
                {
                    other = (std::max)(other, probabilities[s][index]);
                }
                field[index] = probabilities[slot][index] - other;
            }
            return field;
        };

        // Labels by how much of the solid they win, smallest first; the largest takes whatever is left at the end.
        std::vector<std::size_t> owned(voxelLabels.size(), 0);
        for (std::size_t index = 0; index < grid.count; ++index)
        {
            if (!grid.solid[index])
            {
                continue;
            }
            std::size_t best = 0;
            for (std::size_t s = 1; s < probabilities.size(); ++s)
            {
                best = probabilities[s][index] > probabilities[best][index] ? s : best;
            }
            ++owned[best];
        }
        std::vector<std::pair<std::size_t, std::size_t>> order;
        for (std::size_t s = 0; s < voxelLabels.size(); ++s)
        {
            if (owned[s] > 0)
            {
                order.emplace_back(owned[s], s);
            }
        }
        std::sort(order.begin(), order.end());

        // Sequential cutting: part_k = remaining ^ cutter_k, remaining -= cutter_k. The parts tile the solid exactly.
        //
        // A cutter competes only with the labels cut after it. The labels cut before it are already gone from
        // `remaining`, so its region may run through theirs. This matters: if every cutter stopped at every wall,
        // the wall between two earlier labels would be extracted twice (once per cutter), and wherever the two
        // triangulations of that same surface part, a film thinner than a hair would be left for the last label.
        std::vector<Piece> pieces;
        const auto addPieces = [&](std::uint16_t label, const manifold::Manifold &part)
        {
            for (auto &piece : part.Decompose())
            {
                const double volume = piece.Volume();
                if (volume > 0.0)
                {
                    pieces.push_back({label, std::move(piece), volume, 0.0});
                }
            }
        };
        for (std::size_t i = 0; i < order.size(); ++i)
        {
            const std::size_t slot = order[i].second;
            const std::uint16_t label = static_cast<std::uint16_t>(voxelLabels[slot] - 1);
            if (i + 1 == order.size())
            {
                addPieces(label, remaining);
                break;
            }
            if (log)
            {
                log("  cutting color " + ToHex(mesh.palette[label]) + " (" + std::to_string(i + 1) + "/" +
                    std::to_string(order.size()) + ")");
            }
            std::vector<std::size_t> rivals;
            for (std::size_t later = i + 1; later < order.size(); ++later)
            {
                rivals.push_back(order[later].second);
            }
            auto field = labelField(slot, rivals);
            const auto bounds = FieldBounds(grid, [&](std::size_t index) { return field[index] > 0.0f; },
                                            options.wallSmoothing);
            GaussianBlur(grid, field, options.wallSmoothing);
            // The field ends at the grid's edge, outside the solid. A value just below zero there puts the cutter's
            // closing faces close to grid points: Manifold's LevelSet reads out of bounds when no vertex of the first
            // batch can snap to one, which happened for box-shaped models with -1 (the crossing sat halfway).
            const auto cutter = manifold::Manifold::LevelSet(
                [&](manifold::vec3 point) { return SampleField(grid, field, point, -0.05); }, bounds, grid.pitch);
            ++report.cutters;
            if (cutter.Status() != manifold::Manifold::Error::NoError)
            {
                throw std::runtime_error("Could not build the cutter for " + ToHex(mesh.palette[label]) + ": " +
                                         ErrorName(cutter.Status()));
            }
            auto part = remaining ^ cutter;
            remaining = remaining - cutter;
            remaining.NumTri(); // evaluate now rather than growing a lazy CSG tree
            addPieces(label, part);
        }
        report.pieces = pieces.size();

        // Isolated clusters: a piece with too little outer surface (or volume) is unioned into the neighbor it
        // shares the most wall with, smallest first, so a cluster of slivers ends up in the part around it.
        const auto neighbors = MeasurePieces(pieces, solidId);
        const auto isSmall = [&](double surface, double volume)
        { return surface < options.minPartSurface || volume < options.minPartVolume; };
        std::vector<std::size_t> parent(pieces.size());
        std::iota(parent.begin(), parent.end(), std::size_t{0});
        const auto find = [&](std::size_t index)
        {
            while (parent[index] != index)
            {
                index = parent[index] = parent[parent[index]];
            }
            return index;
        };
        std::vector<double> groupSurface(pieces.size()), groupVolume(pieces.size());
        std::vector<std::size_t> representative(pieces.size()); // the piece whose color the group keeps
        std::vector<std::size_t> smallPieces;
        for (std::size_t index = 0; index < pieces.size(); ++index)
        {
            groupSurface[index] = pieces[index].surfaceArea;
            groupVolume[index] = pieces[index].volume;
            representative[index] = index;
            if (isSmall(pieces[index].surfaceArea, pieces[index].volume))
            {
                smallPieces.push_back(index);
            }
        }
        std::sort(smallPieces.begin(), smallPieces.end(), [&](std::size_t a, std::size_t b)
                  { return pieces[a].surfaceArea < pieces[b].surfaceArea; });
        for (const auto small : smallPieces)
        {
            const auto root = find(small);
            if (!isSmall(groupSurface[root], groupVolume[root]))
            {
                continue;
            }
            std::size_t best = pieces.size(), bestContact = 0;
            for (const auto &[other, count] : neighbors[small])
            {
                if (find(other) != root && count > bestContact)
                {
                    best = other;
                    bestContact = count;
                }
            }
            if (best == pieces.size())
            {
                ++report.keptSmallPieces;
                continue;
            }
            const auto target = find(best);
            parent[root] = target;
            groupSurface[target] += groupSurface[root];
            groupVolume[target] += groupVolume[root];
            if (pieces[representative[root]].surfaceArea > pieces[representative[target]].surfaceArea)
            {
                representative[target] = representative[root];
            }
            ++report.mergedPieces;
        }

        std::map<std::size_t, std::vector<std::size_t>> groups;
        for (std::size_t index = 0; index < pieces.size(); ++index)
        {
            groups[find(index)].push_back(index);
        }
        std::vector<Part> parts;
        for (const auto &[root, members] : groups)
        {
            manifold::Manifold solid;
            if (members.size() == 1)
            {
                solid = std::move(pieces[members.front()].solid);
            }
            else
            {
                std::vector<manifold::Manifold> group;
                for (const auto member : members)
                {
                    group.push_back(std::move(pieces[member].solid));
                }
                solid = manifold::Manifold::BatchBoolean(group, manifold::OpType::Add);
            }
            const double volume = solid.Volume();
            report.partsVolume += volume;
            parts.push_back({pieces[representative[root]].label, std::move(solid), volume, groupSurface[root]});
        }
        std::stable_sort(parts.begin(), parts.end(), [](const Part &a, const Part &b)
                         { return a.label != b.label ? a.label < b.label : a.volume > b.volume; });
        MeasureWalls(parts, solidId, report);
        return parts;
    }

} // namespace mfa::split
