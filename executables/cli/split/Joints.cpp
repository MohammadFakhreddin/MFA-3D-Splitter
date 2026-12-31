#include "Joints.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace mfa::split
{
    namespace
    {
        constexpr double Pi = 3.14159265358979323846;
        constexpr std::size_t None = (std::numeric_limits<std::size_t>::max)();

        std::string Format(double value, int digits)
        {
            std::ostringstream stream;
            stream.setf(std::ios::fixed);
            stream.precision(digits);
            stream << value;
            return stream.str();
        }

        Vec3 Normalized(const Vec3 &v)
        {
            const double length = Length(v);
            return length > 0.0 ? Scale(v, 1.0 / length) : Vec3{0, 0, 0};
        }

        Vec3 Along(const Vec3 &point, const Vec3 &direction, double distance)
        {
            return Add(point, Scale(direction, distance));
        }

        // ------------------------------------------------------------------------------------------------------------
        // The parts' surfaces
        // ------------------------------------------------------------------------------------------------------------

        // One part's triangles, split into walls (made by a cutter) and the original outer surface.
        struct Surface
        {
            std::vector<Vec3> positions;
            std::vector<Triangle> triangles;
            std::vector<Vec3> normals; // unit, outward; zero for degenerate triangles
            std::vector<double> areas;
            std::vector<std::uint8_t> wall;
            double wallArea = 0.0;
        };

        Surface ReadSurface(const manifold::Manifold &solid, int surfaceId)
        {
            const auto mesh = solid.GetMeshGL64();
            Surface surface;
            surface.positions.resize(mesh.NumVert());
            for (std::size_t vertex = 0; vertex < surface.positions.size(); ++vertex)
            {
                const auto *xyz = &mesh.vertProperties[vertex * mesh.numProp];
                surface.positions[vertex] = {xyz[0], xyz[1], xyz[2]};
            }
            const std::size_t count = mesh.NumTri();
            surface.wall.assign(count, 0);
            for (std::size_t run = 0; run + 1 < mesh.runIndex.size(); ++run)
            {
                if (static_cast<int>(mesh.runOriginalID[run]) != surfaceId)
                {
                    std::fill(surface.wall.begin() + static_cast<std::ptrdiff_t>(mesh.runIndex[run] / 3),
                              surface.wall.begin() + static_cast<std::ptrdiff_t>(mesh.runIndex[run + 1] / 3),
                              std::uint8_t{1});
                }
            }
            surface.triangles.resize(count);
            surface.normals.resize(count);
            surface.areas.resize(count);
            for (std::size_t index = 0; index < count; ++index)
            {
                for (std::size_t corner = 0; corner < 3; ++corner)
                {
                    surface.triangles[index][corner] =
                        static_cast<std::uint32_t>(mesh.triVerts[index * 3 + corner]);
                }
                const auto area = AreaVector(surface.positions, surface.triangles[index]);
                surface.areas[index] = 0.5 * Length(area);
                surface.normals[index] = Normalized(area);
                surface.wallArea += surface.wall[index] ? surface.areas[index] : 0.0;
            }
            return surface;
        }

        // The closest point of a triangle, and the feature it lies on: 0-2 a corner, 3-5 the edge from corner
        // (feature - 3) to the next, 6 the inside. (Ericson, Real-Time Collision Detection, 5.1.5.)
        std::pair<Vec3, int> ClosestOnTriangle(const Vec3 &p, const Vec3 &a, const Vec3 &b, const Vec3 &c)
        {
            const auto ab = Sub(b, a), ac = Sub(c, a), ap = Sub(p, a);
            const double d1 = Dot(ab, ap), d2 = Dot(ac, ap);
            if (d1 <= 0.0 && d2 <= 0.0)
            {
                return {a, 0};
            }
            const auto bp = Sub(p, b);
            const double d3 = Dot(ab, bp), d4 = Dot(ac, bp);
            if (d3 >= 0.0 && d4 <= d3)
            {
                return {b, 1};
            }
            const double vc = d1 * d4 - d3 * d2;
            if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0)
            {
                return {Along(a, ab, d1 / (d1 - d3)), 3};
            }
            const auto cp = Sub(p, c);
            const double d5 = Dot(ab, cp), d6 = Dot(ac, cp);
            if (d6 >= 0.0 && d5 <= d6)
            {
                return {c, 2};
            }
            const double vb = d5 * d2 - d1 * d6;
            if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0)
            {
                return {Along(a, ac, d2 / (d2 - d6)), 5};
            }
            const double va = d3 * d6 - d5 * d4;
            if (va <= 0.0 && d4 - d3 >= 0.0 && d5 - d6 >= 0.0)
            {
                return {Along(b, Sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))), 4};
            }
            const double scale = 1.0 / (va + vb + vc);
            return {Add(a, Add(Scale(ab, vb * scale), Scale(ac, vc * scale))), 6};
        }

        // Finds the wall triangle closest to a point, up to a fixed distance away.
        class WallIndex
        {
        public:
            struct Hit
            {
                std::size_t surface = 0;
                std::size_t triangle = 0;
                int feature = 6;
                Vec3 point{0, 0, 0};
                double distance = 0.0;
            };

            WallIndex(std::vector<const Surface *> surfaces, double reach)
                : mSurfaces(std::move(surfaces)), mReach(reach)
            {
                for (const auto *surface : mSurfaces)
                {
                    ForEachWall(*surface, [&](std::size_t, const Bounds &box)
                                {
                                    mBounds.Add(box.min);
                                    mBounds.Add(box.max);
                                });
                }
                if (mBounds.IsEmpty())
                {
                    return;
                }
                const auto size = mBounds.Size();
                mCell = (std::max)(reach, (std::max)({size[0], size[1], size[2]}) / 256.0);
                for (int axis = 0; axis < 3; ++axis)
                {
                    // One empty cell all around, so a point within reach is always in the grid.
                    mDims[axis] = static_cast<int>(size[axis] / mCell) + 3;
                }
                const auto count = static_cast<std::size_t>(mDims[0]) * mDims[1] * mDims[2];
                mStart.assign(count + 1, 0);
                mNear.assign(count, 0);
                for (const bool fill : {false, true})
                {
                    if (fill)
                    {
                        std::partial_sum(mStart.begin(), mStart.end(), mStart.begin());
                        mItems.resize(mStart.back());
                    }
                    for (std::size_t s = 0; s < mSurfaces.size(); ++s)
                    {
                        ForEachWall(*mSurfaces[s],
                                    [&](std::size_t triangle, const Bounds &box)
                                    {
                                        ForEachCell(CellOf(box.min), CellOf(box.max),
                                                    [&](std::size_t cell)
                                                    {
                                                        // Counts first; then fills every cell from its end.
                                                        if (fill)
                                                        {
                                                            mItems[--mStart[cell]] = {
                                                                static_cast<std::uint32_t>(s),
                                                                static_cast<std::uint32_t>(triangle)};
                                                        }
                                                        else
                                                        {
                                                            ++mStart[cell];
                                                        }
                                                    });
                                    });
                    }
                }
                for (int z = 0; z < mDims[2]; ++z)
                {
                    for (int y = 0; y < mDims[1]; ++y)
                    {
                        for (int x = 0; x < mDims[0]; ++x)
                        {
                            const auto cell = Flat(x, y, z);
                            if (mStart[cell + 1] > mStart[cell])
                            {
                                ForEachCell({x - 1, y - 1, z - 1}, {x + 1, y + 1, z + 1},
                                            [&](std::size_t around) { mNear[around] = 1; });
                            }
                        }
                    }
                }
            }

            [[nodiscard]] const Bounds &Box() const { return mBounds; }

            // `accept(surface, triangle)` filters the candidates.
            template <typename Accept>
            std::optional<Hit> Nearest(const Vec3 &point, Accept accept) const
            {
                if (mBounds.IsEmpty())
                {
                    return std::nullopt;
                }
                const auto cell = CellOf(point);
                for (int axis = 0; axis < 3; ++axis)
                {
                    if (cell[axis] < 0 || cell[axis] >= mDims[axis])
                    {
                        return std::nullopt;
                    }
                }
                if (!mNear[Flat(cell[0], cell[1], cell[2])])
                {
                    return std::nullopt;
                }
                std::optional<Hit> best;
                double limit = mReach * mReach;
                ForEachCell({cell[0] - 1, cell[1] - 1, cell[2] - 1}, {cell[0] + 1, cell[1] + 1, cell[2] + 1},
                            [&](std::size_t around)
                            {
                                for (auto item = mStart[around]; item < mStart[around + 1]; ++item)
                                {
                                    const auto [s, t] = mItems[item];
                                    if (!accept(std::size_t{s}, std::size_t{t}))
                                    {
                                        continue;
                                    }
                                    const auto &surface = *mSurfaces[s];
                                    const auto &corners = surface.triangles[t];
                                    const auto [closest, feature] = ClosestOnTriangle(
                                        point, surface.positions[corners[0]], surface.positions[corners[1]],
                                        surface.positions[corners[2]]);
                                    const auto offset = Sub(point, closest);
                                    const double squared = Dot(offset, offset);
                                    if (squared < limit)
                                    {
                                        limit = squared;
                                        best = Hit{s, t, feature, closest, std::sqrt(squared)};
                                    }
                                }
                            });
                return best;
            }

        private:
            template <typename Visit>
            static void ForEachWall(const Surface &surface, Visit visit)
            {
                for (std::size_t triangle = 0; triangle < surface.triangles.size(); ++triangle)
                {
                    if (surface.wall[triangle] && surface.areas[triangle] > 0.0)
                    {
                        Bounds box;
                        for (const auto corner : surface.triangles[triangle])
                        {
                            box.Add(surface.positions[corner]);
                        }
                        visit(triangle, box);
                    }
                }
            }

            [[nodiscard]] std::array<int, 3> CellOf(const Vec3 &point) const
            {
                std::array<int, 3> cell{};
                for (int axis = 0; axis < 3; ++axis)
                {
                    cell[axis] = static_cast<int>(
                        std::floor((std::clamp)((point[axis] - mBounds.min[axis]) / mCell, -2.0, 1e6))) + 1;
                }
                return cell;
            }

            [[nodiscard]] std::size_t Flat(int x, int y, int z) const
            {
                return static_cast<std::size_t>(x) +
                       static_cast<std::size_t>(mDims[0]) *
                           (static_cast<std::size_t>(y) +
                            static_cast<std::size_t>(mDims[1]) * static_cast<std::size_t>(z));
            }

            template <typename Visit>
            void ForEachCell(const std::array<int, 3> &low, const std::array<int, 3> &high, Visit visit) const
            {
                for (int z = (std::max)(0, low[2]); z <= (std::min)(mDims[2] - 1, high[2]); ++z)
                {
                    for (int y = (std::max)(0, low[1]); y <= (std::min)(mDims[1] - 1, high[1]); ++y)
                    {
                        for (int x = (std::max)(0, low[0]); x <= (std::min)(mDims[0] - 1, high[0]); ++x)
                        {
                            visit(Flat(x, y, z));
                        }
                    }
                }
            }

            std::vector<const Surface *> mSurfaces;
            double mReach;
            double mCell = 1.0;
            Bounds mBounds;
            std::array<int, 3> mDims{0, 0, 0};
            std::vector<std::size_t> mStart;
            std::vector<std::pair<std::uint32_t, std::uint32_t>> mItems;
            std::vector<std::uint8_t> mNear; // a triangle is in this cell or next to it
        };

        // ------------------------------------------------------------------------------------------------------------
        // Clearance
        // ------------------------------------------------------------------------------------------------------------

        // Depth below a part's walls: positive inside the part, negative beyond the wall. The side comes from the
        // angle-weighted normal of the closest corner, edge or face, which is right at sharp edges too (Baerentzen
        // and Aanaes, 2005).
        class WallDepth
        {
        public:
            WallDepth(const Surface &surface, double reach, double pitch)
                : mSurface(surface), mIndex({&surface}, reach), mPitch(pitch),
                  mCornerNormals(surface.positions.size(), Vec3{0, 0, 0}), mCornerOnRim(surface.positions.size(), 0)
            {
                for (std::size_t triangle = 0; triangle < surface.triangles.size(); ++triangle)
                {
                    if (!surface.wall[triangle] || !(surface.areas[triangle] > 0.0))
                    {
                        continue;
                    }
                    const auto &corners = surface.triangles[triangle];
                    for (std::size_t corner = 0; corner < 3; ++corner)
                    {
                        const auto here = corners[corner], next = corners[(corner + 1) % 3];
                        const auto a = Normalized(Sub(surface.positions[next], surface.positions[here]));
                        const auto b =
                            Normalized(Sub(surface.positions[corners[(corner + 2) % 3]], surface.positions[here]));
                        const double angle = std::acos((std::clamp)(Dot(a, b), -1.0, 1.0));
                        mCornerNormals[here] = Add(mCornerNormals[here], Scale(surface.normals[triangle], angle));
                        auto &edge = mEdges[Key(here, next)];
                        edge.normal = Add(edge.normal, surface.normals[triangle]);
                        ++edge.triangles;
                    }
                }
                for (const auto &[key, edge] : mEdges)
                {
                    if (edge.triangles == 1)
                    {
                        mCornerOnRim[key >> 32] = mCornerOnRim[key & 0xffffffffu] = 1;
                    }
                }
            }

            [[nodiscard]] const WallIndex &Index() const { return mIndex; }

            // nullopt when no wall is within reach.
            [[nodiscard]] std::optional<double> At(const Vec3 &point) const
            {
                const auto hit = mIndex.Nearest(point, [](std::size_t, std::size_t) { return true; });
                if (!hit)
                {
                    return std::nullopt;
                }
                const auto &corners = mSurface.triangles[hit->triangle];
                Vec3 normal = mSurface.normals[hit->triangle];
                bool rim = false;
                if (hit->feature < 3)
                {
                    normal = Normalized(mCornerNormals[corners[hit->feature]]);
                    rim = mCornerOnRim[corners[hit->feature]] != 0;
                }
                else if (hit->feature < 6)
                {
                    const auto &edge = mEdges.at(Key(corners[hit->feature - 3], corners[(hit->feature - 2) % 3]));
                    normal = Normalized(edge.normal);
                    rim = edge.triangles == 1;
                }
                const double height = -Dot(Sub(point, hit->point), normal);
                if (!rim)
                {
                    return height >= 0.0 ? hit->distance : -hit->distance;
                }
                // Past the wall's rim, on the model's surface: carry the wall on straight for a voxel, so the cut
                // runs cleanly out of the model, then let it end.
                const double beyond = std::sqrt((std::max)(0.0, hit->distance * hit->distance - height * height));
                return height + 2.0 * (std::max)(0.0, beyond - mPitch);
            }

        private:
            struct Edge
            {
                Vec3 normal{0, 0, 0};
                int triangles = 0;
            };

            static std::uint64_t Key(std::uint32_t a, std::uint32_t b)
            {
                return (std::uint64_t{(std::min)(a, b)} << 32) | (std::max)(a, b);
            }

            const Surface &mSurface;
            WallIndex mIndex;
            double mPitch;
            std::vector<Vec3> mCornerNormals;
            std::vector<std::uint8_t> mCornerOnRim;
            std::unordered_map<std::uint64_t, Edge> mEdges;
        };

        // Takes `depth` mm off the part's walls and leaves its outer surface where it is.
        manifold::Manifold ShaveWalls(const manifold::Manifold &solid, const Surface &surface, double depth,
                                      double pitch)
        {
            // The gap is usually thinner than a voxel, too thin to mesh by itself. So cut with a slab that starts
            // `depth` inside the part and reaches two voxels out the other side, where this part has no material.
            const double reach = depth + 2.0 * pitch;
            const WallDepth walls(surface, reach, pitch);
            const auto &box = walls.Index().Box();
            // Just below zero out of reach, and uneven margins: both keep the slab's faces off the exact middle
            // between two grid points, where Manifold's LevelSet can fail (see the cutters in PartExtraction.cpp).
            const double low = reach + 1.137 * pitch, high = reach + 1.291 * pitch;
            const auto slab = manifold::Manifold::LevelSet(
                [&](manifold::vec3 p)
                {
                    const auto inside = walls.At({p.x, p.y, p.z});
                    return inside ? depth - *inside : -0.05 * pitch;
                },
                manifold::Box({box.min[0] - low, box.min[1] - low, box.min[2] - low},
                              {box.max[0] + high, box.max[1] + high, box.max[2] + high}),
                pitch);

            // The slab can reach through a thin neighbor and the air behind it into another corner of this part.
            // Only what is cut off right at a wall may go.
            std::vector<manifold::Manifold> atWall;
            bool stray = false;
            for (auto &chunk : (solid ^ slab).Decompose())
            {
                const auto mesh = chunk.GetMeshGL64();
                bool touches = false;
                for (std::size_t vertex = 0; vertex < mesh.NumVert() && !touches; ++vertex)
                {
                    const auto *xyz = &mesh.vertProperties[vertex * mesh.numProp];
                    const auto hit = walls.Index().Nearest({xyz[0], xyz[1], xyz[2]},
                                                           [](std::size_t, std::size_t) { return true; });
                    touches = hit && hit->distance < 1e-4;
                }
                if (touches)
                {
                    atWall.push_back(std::move(chunk));
                }
                else
                {
                    stray = stray || chunk.Volume() > 1e-3;
                }
            }
            return stray ? solid - manifold::Manifold::BatchBoolean(atWall, manifold::OpType::Add) : solid - slab;
        }

        // ------------------------------------------------------------------------------------------------------------
        // Which part is where
        // ------------------------------------------------------------------------------------------------------------

        // The part at every voxel center, for the many quick lookups the assembly check and the peg search need.
        class OwnerGrid
        {
        public:
            static constexpr std::uint16_t Empty = 0xffff;
            static constexpr std::uint16_t Reserved = 0xfffe; // taken by a peg already placed

            OwnerGrid(const VoxelGrid &grid, const std::vector<Surface> &surfaces)
                : mGrid(grid), mOwner(grid.count, Empty)
            {
                // Rays along Z through the voxel centers, moved off them a little so they miss the mesh's edges.
                const double shift[2] = {grid.pitch * 1.31e-4, grid.pitch * 2.17e-4};
                for (std::size_t part = 0; part < surfaces.size(); ++part)
                {
                    const auto &surface = surfaces[part];
                    std::vector<std::pair<std::size_t, double>> crossings;
                    for (const auto &triangle : surface.triangles)
                    {
                        const auto &a = surface.positions[triangle[0]], &b = surface.positions[triangle[1]],
                                   &c = surface.positions[triangle[2]];
                        int low[2], high[2];
                        for (int axis = 0; axis < 2; ++axis)
                        {
                            const double start = grid.origin[axis] + shift[axis];
                            low[axis] = (std::max)(0, static_cast<int>(std::ceil(
                                ((std::min)({a[axis], b[axis], c[axis]}) - start) / grid.pitch - 0.5)));
                            high[axis] = (std::min)(grid.dims[axis] - 1, static_cast<int>(std::floor(
                                ((std::max)({a[axis], b[axis], c[axis]}) - start) / grid.pitch - 0.5)));
                        }
                        const double area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
                        if (area == 0.0)
                        {
                            continue;
                        }
                        for (int y = low[1]; y <= high[1]; ++y)
                        {
                            for (int x = low[0]; x <= high[0]; ++x)
                            {
                                const double px = grid.origin[0] + shift[0] + (x + 0.5) * grid.pitch;
                                const double py = grid.origin[1] + shift[1] + (y + 0.5) * grid.pitch;
                                const double u = ((px - a[0]) * (c[1] - a[1]) - (py - a[1]) * (c[0] - a[0])) / area;
                                const double v = ((b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0])) / area;
                                if (u >= 0.0 && v >= 0.0 && u + v <= 1.0)
                                {
                                    crossings.emplace_back(x * grid.strides[0] + y * grid.strides[1],
                                                           a[2] + u * (b[2] - a[2]) + v * (c[2] - a[2]));
                                }
                            }
                        }
                    }
                    std::sort(crossings.begin(), crossings.end());
                    for (std::size_t first = 0; first < crossings.size();)
                    {
                        std::size_t last = first;
                        while (last < crossings.size() && crossings[last].first == crossings[first].first)
                        {
                            ++last;
                        }
                        for (std::size_t i = first; i + 1 < last && (last - first) % 2 == 0; i += 2)
                        {
                            const int from = (std::max)(0, static_cast<int>(std::ceil(
                                (crossings[i].second - grid.origin[2]) / grid.pitch - 0.5)));
                            const int to = (std::min)(grid.dims[2] - 1, static_cast<int>(std::floor(
                                (crossings[i + 1].second - grid.origin[2]) / grid.pitch - 0.5)));
                            for (int z = from; z <= to; ++z)
                            {
                                mOwner[crossings[first].first + z * grid.strides[2]] = static_cast<std::uint16_t>(part);
                            }
                        }
                        first = last;
                    }
                }
            }

            [[nodiscard]] std::uint16_t At(const Vec3 &point) const
            {
                const auto index = Index(point);
                return index == None ? Empty : mOwner[index];
            }

            void Reserve(const Vec3 &point)
            {
                const auto index = Index(point);
                if (index != None)
                {
                    mOwner[index] = Reserved;
                }
            }

            [[nodiscard]] double Pitch() const { return mGrid.pitch; }
            [[nodiscard]] double Diagonal() const
            {
                return mGrid.pitch * Length({double(mGrid.dims[0]), double(mGrid.dims[1]), double(mGrid.dims[2])});
            }

        private:
            [[nodiscard]] std::size_t Index(const Vec3 &point) const
            {
                std::size_t index = 0;
                for (int axis = 0; axis < 3; ++axis)
                {
                    const double cell = std::floor((point[axis] - mGrid.origin[axis]) / mGrid.pitch);
                    if (!(cell >= 0.0 && cell < mGrid.dims[axis]))
                    {
                        return None;
                    }
                    index += static_cast<std::size_t>(cell) * mGrid.strides[axis];
                }
                return index;
            }

            const VoxelGrid &mGrid;
            std::vector<std::uint16_t> mOwner;
        };

        // ------------------------------------------------------------------------------------------------------------
        // Assembly order
        // ------------------------------------------------------------------------------------------------------------

        struct Sample
        {
            Vec3 point;
            Vec3 normal;
            double area;
        };

        // About `count` points spread evenly over the wall (or outer) triangles.
        std::vector<Sample> SampleSurface(const Surface &surface, bool wall, std::size_t count)
        {
            const double total = std::accumulate(surface.areas.begin(), surface.areas.end(), 0.0);
            const double area = wall ? surface.wallArea : total - surface.wallArea;
            std::vector<Sample> samples;
            const double step = area / static_cast<double>(count);
            double next = 0.5 * step, sum = 0.0;
            for (std::size_t triangle = 0; triangle < surface.triangles.size() && step > 0.0; ++triangle)
            {
                if ((surface.wall[triangle] != 0) != wall)
                {
                    continue;
                }
                sum += surface.areas[triangle];
                if (sum <= next)
                {
                    continue;
                }
                // A big triangle gets several samples, spread over it with a low-discrepancy sequence.
                const auto &corners = surface.triangles[triangle];
                for (std::size_t i = 1; next < sum; ++i, next += step)
                {
                    double u = std::fmod(0.33 + 0.754877666 * static_cast<double>(i), 1.0);
                    double v = std::fmod(0.33 + 0.569840291 * static_cast<double>(i), 1.0);
                    if (u + v > 1.0)
                    {
                        u = 1.0 - u;
                        v = 1.0 - v;
                    }
                    const auto &a = surface.positions[corners[0]];
                    samples.push_back({Add(a, Add(Scale(Sub(surface.positions[corners[1]], a), u),
                                                  Scale(Sub(surface.positions[corners[2]], a), v))),
                                       surface.normals[triangle], step});
                }
            }
            return samples;
        }

        // The six axes, then an even spread over the sphere.
        std::vector<Vec3> CandidateDirections()
        {
            std::vector<Vec3> directions{{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
            constexpr int Count = 250;
            for (int i = 0; i < Count; ++i)
            {
                const double z = 1.0 - (2.0 * i + 1.0) / Count;
                const double radius = std::sqrt(1.0 - z * z), angle = Pi * (3.0 - std::sqrt(5.0)) * i;
                directions.push_back({radius * std::cos(angle), radius * std::sin(angle), z});
            }
            return directions;
        }

        struct WayOut
        {
            Vec3 direction{0, 0, 1};
            double blockedShare = 1.0;
            std::size_t blocker = None;
        };

        // Looks for a direction in which `part` slides out of the parts still in place without catching on them.
        // Catching less than `tolerance` deep is ignored: the gap (or the voxel size) swallows it.
        WayOut FindWayOut(std::size_t part, const OwnerGrid &owners, const std::vector<std::uint8_t> &inPlace,
                          const std::vector<Sample> &walls, const std::vector<Sample> &outer, double tolerance)
        {
            // Rank by how well the walls face away from the direction of travel, and try the best ones for real.
            auto directions = CandidateDirections();
            const std::size_t axes = 6;
            Vec3 mean{0, 0, 0};
            double wallArea = 0.0;
            for (const auto &sample : walls)
            {
                mean = Sub(mean, Scale(sample.normal, sample.area));
                wallArea += sample.area;
            }
            if (Length(mean) > 1e-3 * wallArea)
            {
                directions.push_back(Normalized(mean));
            }
            std::vector<std::pair<double, std::size_t>> ranked;
            for (std::size_t index = 0; index < directions.size(); ++index)
            {
                double score = 0.0;
                for (const auto &sample : walls)
                {
                    const double facing = Dot(sample.normal, directions[index]);
                    score -= sample.area * (facing > 0.1 ? 5.0 * facing : facing);
                }
                // Straight along an axis prints better, so a slightly worse axis is still preferred.
                ranked.emplace_back(-(score + (index < axes ? 0.05 * std::abs(score) : 0.0)), index);
            }
            std::sort(ranked.begin(), ranked.end());
            ranked.resize((std::min)(ranked.size(), std::size_t{32}));

            const double step = owners.Pitch();
            const int steps = static_cast<int>(owners.Diagonal() / step);
            const auto othersAt = [&](const Vec3 &point) -> std::size_t
            {
                const auto owner = owners.At(point);
                return owner < OwnerGrid::Reserved && owner != part && inPlace[owner] ? owner : None;
            };
            WayOut best;
            for (const auto &[score, index] : ranked)
            {
                const auto &direction = directions[index];
                double blocked = 0.0;
                std::map<std::size_t, double> blockers;
                for (const auto *samples : {&walls, &outer})
                {
                    for (const auto &sample : *samples)
                    {
                        if (Dot(sample.normal, direction) <= 0.02)
                        {
                            continue;
                        }
                        for (int i = 1; i <= steps; ++i)
                        {
                            const auto point = Along(sample.point, direction, i * step);
                            const auto other = othersAt(point);
                            if (other == None)
                            {
                                continue;
                            }
                            bool deep = true;
                            for (int corner = 0; corner < 14 && deep; ++corner)
                            {
                                Vec3 offset{0, 0, 0};
                                if (corner < 6)
                                {
                                    offset[corner / 2] = corner % 2 ? 1.0 : -1.0;
                                }
                                else
                                {
                                    for (int axis = 0; axis < 3; ++axis)
                                    {
                                        offset[axis] = ((corner - 6) >> axis) & 1 ? 0.57735 : -0.57735;
                                    }
                                }
                                deep = othersAt(Along(point, offset, tolerance)) != None;
                            }
                            if (deep)
                            {
                                blocked += sample.area;
                                blockers[other] += sample.area;
                                break;
                            }
                        }
                    }
                }
                const double share = blocked / wallArea;
                if (share < best.blockedShare || best.blocker == None)
                {
                    best = {direction, (std::min)(share, 1.0), None};
                    for (const auto &[other, area] : blockers)
                    {
                        if (best.blocker == None || area > blockers[best.blocker])
                        {
                            best.blocker = other;
                        }
                    }
                }
                if (share < 0.01)
                {
                    best.blocker = None;
                    break;
                }
            }
            return best;
        }

        // ------------------------------------------------------------------------------------------------------------
        // Pegs
        // ------------------------------------------------------------------------------------------------------------

        struct PegFrame
        {
            Vec3 u, v, axis; // axis points from the base to the tip

            explicit PegFrame(const Vec3 &direction) : axis(direction)
            {
                // Keep the square parallel to the model's axes where the direction allows it.
                Vec3 reference{1, 0, 0};
                if (std::abs(direction[0]) > 0.8)
                {
                    reference = {0, 1, 0};
                }
                v = Normalized(Cross(axis, reference));
                u = Cross(v, axis);
            }

            [[nodiscard]] Vec3 At(const Vec3 &base, double x, double y, double t) const
            {
                return Add(Add(base, Scale(axis, t)), Add(Scale(u, x), Scale(v, y)));
            }
        };

        // A box around the peg's axis, its last `chamfer` mm tapered.
        manifold::Manifold PegBox(const PegFrame &frame, const Vec3 &base, double half, double from, double to,
                                  double chamfer)
        {
            std::vector<manifold::vec3> points;
            const auto square = [&](double h, double t)
            {
                for (const auto &[x, y] : {std::pair{-h, -h}, {h, -h}, {h, h}, {-h, h}})
                {
                    const auto p = frame.At(base, x, y, t);
                    points.emplace_back(p[0], p[1], p[2]);
                }
            };
            square(half, from);
            square(half, to - chamfer);
            if (chamfer > 0.0)
            {
                square(half - chamfer, to);
            }
            return manifold::Manifold::Hull(points);
        }

        // How far the peg's box has to start behind the base to be anchored in its part, or nullopt when the peg or
        // the material around its pocket does not fit: every line along the axis must run through the peg's part,
        // cross the wall once, and stay in the pocket's part until past the tip.
        std::optional<double> CheckPeg(const OwnerGrid &owners, const PegFrame &frame, const Peg &peg,
                                       const JointOptions &options)
        {
            constexpr double Anchor = 1.0; // mm of solid part behind the lowest point of the wall
            const double step = 0.5 * owners.Pitch();
            const double half = 0.5 * peg.size, outerHalf = half + options.clearance + options.pocketWall;
            const double end = peg.length + options.clearance + options.pocketWall;
            const double dip = 0.6 * peg.length; // how far the wall may rise or fall across the peg
            const int count = (std::max)(2, static_cast<int>(std::ceil(outerHalf / owners.Pitch())));
            const auto owner = [&](double x, double y, double t) { return owners.At(frame.At(peg.base, x, y, t)); };

            double lowest = 0.0;
            for (const bool anchor : {false, true})
            {
                for (int i = -count; i <= count; ++i)
                {
                    for (int j = -count; j <= count; ++j)
                    {
                        const double x = outerHalf * i / count, y = outerHalf * j / count;
                        if (!anchor)
                        {
                            double t = 0.0;
                            while (t > -dip && owner(x, y, t) == peg.pocket)
                            {
                                t -= step;
                            }
                            while (t < dip && owner(x, y, t) == peg.part)
                            {
                                t += step;
                            }
                            lowest = (std::min)(lowest, t - step);
                            for (; t < end; t += step)
                            {
                                if (owner(x, y, t) != peg.pocket)
                                {
                                    return std::nullopt;
                                }
                            }
                            if (owner(x, y, end) != peg.pocket)
                            {
                                return std::nullopt;
                            }
                            continue;
                        }
                        const bool core = (std::max)(std::abs(x), std::abs(y)) <= half + step;
                        double t = lowest - (core ? Anchor : 0.0);
                        while (t < dip && owner(x, y, t) == peg.part)
                        {
                            t += step;
                        }
                        // Whatever follows the peg's part must be the pocket's, all the way.
                        for (; t < 0.5 * peg.length + dip; t += step)
                        {
                            if (owner(x, y, t) != peg.pocket)
                            {
                                return std::nullopt;
                            }
                        }
                    }
                }
            }
            return -lowest + Anchor;
        }

        // Places up to `options.pegsPerWall` pegs between `part` and `other`, all along `wayOut`. Returns the pegs
        // with, for each, how far it is anchored.
        std::vector<std::pair<Peg, double>> PlacePegs(std::size_t part, std::size_t other, const Vec3 &wayOut,
                                                      const std::vector<Sample> &contact, OwnerGrid &owners,
                                                      const std::vector<Part> &parts,
                                                      const std::vector<manifold::Manifold> &uncut,
                                                      const JointOptions &options)
        {
            std::vector<Vec3> bases;
            Vec3 center{0, 0, 0};
            double weight = 0.0;
            for (const auto &sample : contact)
            {
                center = Add(center, Scale(sample.point, sample.area));
                weight += sample.area;
                if (std::abs(Dot(sample.normal, wayOut)) >= 0.5)
                {
                    bases.push_back(sample.point);
                }
            }
            center = Scale(center, 1.0 / weight);

            std::vector<std::pair<Peg, double>> placed;
            // The pocket goes into the bigger part when it can.
            const bool intoOther = parts[other].volume >= parts[part].volume;
            for (const double scale : {1.0, 0.75, 0.5})
            {
                const double size = options.pegSize * scale, length = options.pegLength * scale;
                if (scale < 1.0 && (size < 2.0 || length < 2.0))
                {
                    break; // too small to print and hold
                }
                for (const bool swap : {false, true})
                {
                    Peg peg;
                    peg.part = intoOther != swap ? part : other;
                    peg.pocket = intoOther != swap ? other : part;
                    peg.direction = peg.part == part ? Scale(wayOut, -1.0) : wayOut;
                    peg.size = size;
                    peg.length = length;
                    const PegFrame frame(peg.direction);

                    std::vector<std::pair<Vec3, double>> fitting;
                    for (const auto &base : bases)
                    {
                        peg.base = base;
                        if (const auto root = CheckPeg(owners, frame, peg, options))
                        {
                            fitting.emplace_back(base, *root);
                        }
                    }

                    // One peg sits near the middle of the wall; two or more go as far apart as they can.
                    const double apart = std::sqrt(2.0) * (size + 2.0 * (options.clearance + options.pocketWall));
                    const auto distance = [](const Vec3 &a, const Vec3 &b) { return Length(Sub(a, b)); };
                    if (options.pegsPerWall > 1 && !fitting.empty())
                    {
                        const auto farthest = [&](const Vec3 &from)
                        {
                            return std::max_element(fitting.begin(), fitting.end(), [&](const auto &a, const auto &b)
                                                    { return distance(a.first, from) < distance(b.first, from); })
                                ->first;
                        };
                        const auto first = farthest(center);
                        center = distance(farthest(first), first) >= apart ? first : center;
                    }
                    for (int attempts = 0; attempts < 12 && placed.size() < options.pegsPerWall && !fitting.empty();
                         ++attempts)
                    {
                        const auto pick = std::max_element(
                            fitting.begin(), fitting.end(),
                            [&](const auto &a, const auto &b)
                            {
                                const auto score = [&](const Vec3 &point)
                                {
                                    double nearest = std::numeric_limits<double>::infinity();
                                    for (const auto &[done, root] : placed)
                                    {
                                        nearest = (std::min)(nearest, distance(done.base, point));
                                    }
                                    return placed.empty() ? -distance(point, center) : nearest;
                                };
                                return score(a.first) < score(b.first);
                            });
                        const auto [base, root] = *pick;
                        fitting.erase(pick);
                        if (std::any_of(placed.begin(), placed.end(), [&](const auto &done)
                                        { return distance(done.first.base, base) < apart; }))
                        {
                            break; // the others are closer still
                        }
                        peg.base = base;

                        // The voxels say it fits; make sure on the exact solids, with half the pocket wall to spare.
                        const double spare = options.clearance + 0.5 * options.pocketWall;
                        const auto pocket = PegBox(frame, base, 0.5 * size + spare, 0.0, length + spare, 0.0);
                        const double inside =
                            (pocket ^ uncut[peg.part]).Volume() + (pocket ^ uncut[peg.pocket]).Volume();
                        const auto anchor = PegBox(frame, base, 0.5 * size, -root, 0.0, 0.0);
                        const double anchored =
                            (anchor ^ uncut[peg.part]).Volume() + (anchor ^ uncut[peg.pocket]).Volume();
                        if (inside < 0.995 * pocket.Volume() || anchored < 0.995 * anchor.Volume())
                        {
                            continue;
                        }

                        const double reserved = 0.5 * size + options.clearance + options.pocketWall;
                        const double voxel = 0.5 * owners.Pitch();
                        for (double x = -reserved; x <= reserved; x += voxel)
                        {
                            for (double y = -reserved; y <= reserved; y += voxel)
                            {
                                for (double t = -root; t <= length + options.clearance + options.pocketWall; t += voxel)
                                {
                                    owners.Reserve(frame.At(base, x, y, t));
                                }
                            }
                        }
                        placed.emplace_back(peg, root);
                    }
                    if (!placed.empty())
                    {
                        return placed;
                    }
                }
            }
            return placed;
        }
    } // namespace

    void AddJoints(std::vector<Part> &parts, const VoxelGrid &grid, int surfaceId,
                   const std::vector<std::string> &names, const JointOptions &options, JointReport &report,
                   const LogFunction &log)
    {
        report.ran = options.IsEnabled();
        if (!report.ran || parts.empty())
        {
            return;
        }
        const auto say = [&](const std::string &message)
        {
            if (log)
            {
                log("  " + message);
            }
        };
        if (options.pegs && options.clearance <= 0.0)
        {
            report.warnings.push_back("The pegs have no clearance, so they will hardly go into their pockets. "
                                      "0.15 to 0.2 mm suits most printers.");
        }

        std::vector<Surface> surfaces;
        for (const auto &part : parts)
        {
            surfaces.push_back(ReadSurface(part.solid, surfaceId));
        }
        OwnerGrid owners(grid, surfaces);

        // Take the parts out one at a time. Removing one never gets in the way of another, so any part that comes
        // out may go first: if there is an order at all, this finds one.
        say("looking for a way to put the parts together");
        const double tolerance = options.clearance + 0.75 * grid.pitch;
        std::vector<std::vector<Sample>> walls, outer;
        std::vector<std::size_t> waiting;
        std::vector<std::uint8_t> inPlace(parts.size(), 0);
        for (std::size_t index = 0; index < parts.size(); ++index)
        {
            walls.push_back(SampleSurface(surfaces[index], true, 1500));
            outer.push_back(SampleSurface(surfaces[index], false, 500));
            if (!walls[index].empty()) // a separate shell in one color touches nothing
            {
                waiting.push_back(index);
                inPlace[index] = 1;
            }
        }
        std::sort(waiting.begin(), waiting.end(),
                  [&](std::size_t a, std::size_t b) { return parts[a].volume < parts[b].volume; });
        while (waiting.size() > 1)
        {
            std::size_t chosen = None;
            WayOut chosenWay;
            for (std::size_t i = 0; i < waiting.size(); ++i)
            {
                const auto part = waiting[i];
                const auto way = FindWayOut(part, owners, inPlace, walls[part], outer[part], tolerance);
                if (chosen == None || way.blockedShare < chosenWay.blockedShare)
                {
                    chosen = i;
                    chosenWay = way;
                }
                if (way.blocker == None)
                {
                    break;
                }
            }
            const auto part = waiting[chosen];
            const bool blocked = chosenWay.blocker != None;
            report.steps.push_back({part, chosenWay.direction, blocked, chosenWay.blockedShare});
            if (blocked)
            {
                report.warnings.push_back(
                    names[part] + " cannot be pushed in: in the best direction, " +
                    Format(100.0 * chosenWay.blockedShare, 0) + "% of its wall catches, mostly on " +
                    names[chosenWay.blocker] + ". Recolor the model there, or cut one of the two in half.");
            }
            waiting.erase(waiting.begin() + static_cast<std::ptrdiff_t>(chosen));
            inPlace[part] = 0;
        }

        // The solids as they were cut, to check the pegs against.
        std::vector<manifold::Manifold> uncut;
        for (const auto &part : parts)
        {
            uncut.push_back(part.solid);
        }

        if (options.clearance > 0.0)
        {
            say("opening a gap of " + Format(options.clearance, 2) + " mm between the parts");
            for (std::size_t index = 0; index < parts.size(); ++index)
            {
                if (surfaces[index].wallArea <= 0.0)
                {
                    continue;
                }
                const auto shaved = ShaveWalls(uncut[index], surfaces[index], 0.5 * options.clearance, grid.pitch);
                // Thin edges can come off as crumbs. Leave them out; more than one real piece is worth a warning.
                std::vector<manifold::Manifold> pieces;
                for (auto &piece : shaved.Decompose())
                {
                    if (piece.Volume() > 1.0)
                    {
                        pieces.push_back(std::move(piece));
                    }
                }
                if (pieces.empty())
                {
                    report.warnings.push_back(names[index] + " is too thin for the clearance and was left as it is.");
                    continue;
                }
                if (pieces.size() > 1)
                {
                    report.warnings.push_back("The clearance cuts " + names[index] + " into " +
                                              std::to_string(pieces.size()) + " loose pieces.");
                }
                parts[index].solid = manifold::Manifold::BatchBoolean(pieces, manifold::OpType::Add);
                report.removedVolume += uncut[index].Volume() - parts[index].solid.Volume();
            }
        }

        if (options.pegs)
        {
            say("placing pegs");
            // Which part is on the other side of each wall triangle: the one whose own wall lies there, facing back.
            std::vector<const Surface *> pointers;
            for (const auto &surface : surfaces)
            {
                pointers.push_back(&surface);
            }
            const WallIndex allWalls(pointers, 0.25 * grid.pitch);
            std::map<std::pair<std::size_t, std::size_t>, std::vector<Sample>> contacts;
            for (const auto &step : report.steps)
            {
                for (const auto &sample : walls[step.part])
                {
                    const auto hit = allWalls.Nearest(
                        sample.point, [&](std::size_t surface, std::size_t triangle)
                        {
                            return surface != step.part &&
                                   Dot(pointers[surface]->normals[triangle], sample.normal) < 0.0;
                        });
                    if (hit)
                    {
                        contacts[{step.part, hit->surface}].push_back(sample);
                    }
                }
            }

            std::fill(inPlace.begin(), inPlace.end(), std::uint8_t{1});
            for (const auto &step : report.steps)
            {
                inPlace[step.part] = 0;
                for (std::size_t other = 0; other < parts.size(); ++other)
                {
                    const auto contact = contacts.find({step.part, other});
                    if (!inPlace[other] || contact == contacts.end())
                    {
                        continue;
                    }
                    const auto between = names[step.part] + " and " + names[other];
                    if (step.blocked)
                    {
                        report.warnings.push_back("No peg between " + between + ": the part cannot be pushed in.");
                        continue;
                    }
                    const auto pegs = PlacePegs(step.part, other, step.direction, contact->second, owners, parts,
                                                uncut, options);
                    if (pegs.empty())
                    {
                        // A narrow strip next to a wall that did get a peg needs none of its own.
                        double area = 0.0;
                        for (const auto &sample : contact->second)
                        {
                            area += sample.area;
                        }
                        const bool held = std::any_of(report.pegs.begin(), report.pegs.end(), [&](const Peg &peg)
                                                      { return peg.part == step.part || peg.pocket == step.part; });
                        const double needed = options.pegSize + 2.0 * (options.clearance + options.pocketWall);
                        if (held && area < needed * needed)
                        {
                            continue;
                        }
                        report.warnings.push_back(
                            "No peg fits between " + between + ": the wall is too small, too steep or too close to "
                            "the outside for a " + Format(options.pegSize, 1) + " x " + Format(options.pegLength, 1) +
                            " mm peg with " + Format(options.pocketWall, 1) + " mm around its pocket.");
                        continue;
                    }
                    if (pegs.front().first.size < options.pegSize)
                    {
                        report.warnings.push_back(
                            "The pegs between " + between + " were made smaller to fit: " +
                            Format(pegs.front().first.size, 1) + " x " + Format(pegs.front().first.length, 1) + " mm.");
                    }
                    for (const auto &[peg, root] : pegs)
                    {
                        const PegFrame frame(peg.direction);
                        const double half = 0.5 * peg.size;
                        parts[peg.part].solid += PegBox(frame, peg.base, half, -root, peg.length,
                                                        (std::min)(0.5, 0.25 * half));
                        parts[peg.pocket].solid -= PegBox(frame, peg.base, half + options.clearance, -root,
                                                          peg.length + options.clearance, 0.0);
                        report.pegs.push_back(peg);
                    }
                }
            }
        }

        for (std::size_t index = 0; index < parts.size(); ++index)
        {
            parts[index].solid.NumTri(); // evaluate now rather than while writing
            parts[index].volume = parts[index].solid.Volume();
        }
    }

} // namespace mfa::split
