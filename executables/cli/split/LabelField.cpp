#include "LabelField.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>
#include <thread>

namespace mfa::split
{
    namespace
    {
        constexpr std::uint32_t None = (std::numeric_limits<std::uint32_t>::max)();
        constexpr std::uint32_t Far = (std::numeric_limits<std::uint32_t>::max)();

        // A tiny pull toward the nearest-seed label keeps the system positive definite even for a pocket of free
        // voxels that touches no fixed voxel. It is far too weak to move a wall anywhere else.
        constexpr double Screening = 1e-6;

        // The graph Laplacian of the free voxels (6-neighborhood, unit weights). A free voxel has six solid
        // neighbors by definition, so the diagonal is the same everywhere and needs no storage.
        struct Stencil
        {
            std::vector<std::size_t> cell;                       // grid index of each free voxel
            std::vector<std::array<std::uint32_t, 6>> neighbors; // free-voxel index of each neighbor, or None
            static constexpr double Diagonal = 6.0 + Screening;
        };

        void Apply(const Stencil &stencil, const std::vector<double> &x, std::vector<double> &result)
        {
            for (std::size_t row = 0; row < x.size(); ++row)
            {
                double sum = Stencil::Diagonal * x[row];
                for (const auto neighbor : stencil.neighbors[row])
                {
                    if (neighbor != None)
                    {
                        sum -= x[neighbor];
                    }
                }
                result[row] = sum;
            }
        }

        double Dot(const std::vector<double> &a, const std::vector<double> &b)
        {
            double sum = 0.0;
            for (std::size_t i = 0; i < a.size(); ++i)
            {
                sum += a[i] * b[i];
            }
            return sum;
        }

        struct SolveStats
        {
            int iterations = 0;
            double residual = 0.0;
        };

        // Conjugate gradients without a preconditioner: with a constant diagonal, Jacobi would only rescale.
        SolveStats ConjugateGradient(const Stencil &stencil, const std::vector<double> &b, std::vector<double> &x,
                                     double tolerance, int maxIterations)
        {
            const std::size_t rows = x.size();
            std::vector<double> residual(rows), direction(rows), product(rows);
            Apply(stencil, x, product);
            for (std::size_t i = 0; i < rows; ++i)
            {
                residual[i] = b[i] - product[i];
            }
            direction = residual;

            const double bNorm = std::sqrt(Dot(b, b));
            const double scale = bNorm > 0.0 ? bNorm : 1.0;
            double rr = Dot(residual, residual);
            SolveStats stats;
            stats.residual = std::sqrt(rr) / scale;
            while (stats.iterations < maxIterations && stats.residual > tolerance)
            {
                Apply(stencil, direction, product);
                const double curvature = Dot(direction, product);
                if (!(curvature > 0.0))
                {
                    break;
                }
                const double alpha = rr / curvature;
                for (std::size_t i = 0; i < rows; ++i)
                {
                    x[i] += alpha * direction[i];
                    residual[i] -= alpha * product[i];
                }
                const double next = Dot(residual, residual);
                const double beta = next / rr;
                rr = next;
                for (std::size_t i = 0; i < rows; ++i)
                {
                    direction[i] = residual[i] + beta * direction[i];
                }
                ++stats.iterations;
                stats.residual = std::sqrt(rr) / scale;
            }
            return stats;
        }

        // Solid voxels with a face neighbor outside the solid (or on the grid border).
        std::vector<std::uint8_t> SurfaceLayer(const VoxelGrid &grid)
        {
            std::vector<std::uint8_t> surface(grid.count, 0);
            const auto solidAt = [&](int x, int y, int z)
            {
                if (x < 0 || y < 0 || z < 0 || x >= grid.dims[0] || y >= grid.dims[1] || z >= grid.dims[2])
                {
                    return false;
                }
                return grid.solid[x * grid.strides[0] + y * grid.strides[1] + z * grid.strides[2]] != 0;
            };
            for (int z = 0; z < grid.dims[2]; ++z)
            {
                for (int y = 0; y < grid.dims[1]; ++y)
                {
                    for (int x = 0; x < grid.dims[0]; ++x)
                    {
                        const std::size_t index = x * grid.strides[0] + y * grid.strides[1] + z * grid.strides[2];
                        if (grid.solid[index] &&
                            (!solidAt(x - 1, y, z) || !solidAt(x + 1, y, z) || !solidAt(x, y - 1, z) ||
                             !solidAt(x, y + 1, z) || !solidAt(x, y, z - 1) || !solidAt(x, y, z + 1)))
                        {
                            surface[index] = 1;
                        }
                    }
                }
            }
            return surface;
        }

        // One random-walk solve. Every voxel outside the solid and every solid voxel with fixed != 0 keeps the
        // indicator of its label in `voxelLabels`; the other solid voxels are solved for. `fields` is the initial
        // guess on entry when it has the right shape, and the result on return.
        void Solve(const VoxelGrid &grid, const std::vector<std::uint16_t> &voxelLabels,
                   const std::vector<std::uint8_t> &fixed, const std::vector<std::uint16_t> &labels,
                   const LabelFieldOptions &options, std::vector<std::vector<float>> &fields,
                   LabelFieldReport &report)
        {
            std::vector<int> slot(65536, -1);
            for (std::size_t index = 0; index < labels.size(); ++index)
            {
                slot[labels[index]] = static_cast<int>(index);
            }
            const bool warmStart = fields.size() == labels.size();
            if (!warmStart)
            {
                fields.assign(labels.size(), std::vector<float>(grid.count, 0.0f));
            }

            std::vector<std::uint32_t> freeIndex(grid.count, None);
            Stencil stencil;
            for (std::size_t index = 0; index < grid.count; ++index)
            {
                const bool isFree = grid.solid[index] && !fixed[index];
                if (isFree)
                {
                    freeIndex[index] = static_cast<std::uint32_t>(stencil.cell.size());
                    stencil.cell.push_back(index);
                }
                if (!isFree || !warmStart)
                {
                    const int s = slot[voxelLabels[index]];
                    for (std::size_t field = 0; field < fields.size(); ++field)
                    {
                        fields[field][index] = static_cast<int>(field) == s ? 1.0f : 0.0f;
                    }
                }
            }
            const std::size_t rows = stencil.cell.size();
            report.fixedVoxels = 0;
            for (std::size_t index = 0; index < grid.count; ++index)
            {
                report.fixedVoxels += grid.solid[index] && fixed[index] ? 1 : 0;
            }
            report.freeVoxels = rows;
            if (rows == 0 || labels.size() < 2)
            {
                return;
            }

            // Free voxels are never next to the outside (the surface layer is always fixed), so index +- stride
            // stays inside the grid.
            stencil.neighbors.resize(rows);
            for (std::size_t row = 0; row < rows; ++row)
            {
                const std::size_t index = stencil.cell[row];
                const std::size_t around[6] = {index - grid.strides[0], index + grid.strides[0],
                                               index - grid.strides[1], index + grid.strides[1],
                                               index - grid.strides[2], index + grid.strides[2]};
                for (int k = 0; k < 6; ++k)
                {
                    stencil.neighbors[row][static_cast<std::size_t>(k)] = freeIndex[around[k]];
                }
            }

            // One linear system per label, solved in parallel: L_free x = sum over fixed neighbors of their indicator.
            std::atomic<std::size_t> next{0};
            std::mutex reportMutex;
            const auto worker = [&]()
            {
                std::vector<double> b(rows), x(rows);
                for (std::size_t s = next++; s < labels.size(); s = next++)
                {
                    auto &field = fields[s];
                    for (std::size_t row = 0; row < rows; ++row)
                    {
                        const std::size_t index = stencil.cell[row];
                        const std::size_t around[6] = {index - grid.strides[0], index + grid.strides[0],
                                                       index - grid.strides[1], index + grid.strides[1],
                                                       index - grid.strides[2], index + grid.strides[2]};
                        double sum = Screening * (slot[voxelLabels[index]] == static_cast<int>(s) ? 1.0 : 0.0);
                        for (const auto neighbor : around)
                        {
                            if (freeIndex[neighbor] == None)
                            {
                                sum += field[neighbor]; // a fixed voxel: its indicator
                            }
                        }
                        b[row] = sum;
                        x[row] = field[index];
                    }
                    const auto stats = ConjugateGradient(stencil, b, x, options.tolerance, options.maxIterations);
                    for (std::size_t row = 0; row < rows; ++row)
                    {
                        field[stencil.cell[row]] = static_cast<float>((std::clamp)(x[row], 0.0, 1.0));
                    }
                    std::lock_guard lock(reportMutex);
                    ++report.labelsSolved;
                    report.maxIterations = (std::max)(report.maxIterations, stats.iterations);
                    report.worstResidual = (std::max)(report.worstResidual, stats.residual);
                }
            };
            const unsigned hardware = (std::max)(1u, std::thread::hardware_concurrency());
            const auto threadCount = static_cast<unsigned>((std::min)(labels.size(), std::size_t{hardware}));
            std::vector<std::thread> threads;
            for (unsigned t = 1; t < threadCount; ++t)
            {
                threads.emplace_back(worker);
            }
            worker();
            for (auto &thread : threads)
            {
                thread.join();
            }
        }

        // Morphological opening of every color region inside the solid with a ball of `radius` voxels: what the
        // ball cannot reach is thinner than about 2 * radius + 1 voxels.
        //
        // Not every thin voxel is a problem: where a wall meets the outer surface at an angle, the acute side is a
        // wedge whose tip is always thin, and recoloring tips only moves the wall and makes new tips. A thin voxel is
        // recolored only when it lies more than `reach` voxels from the thick part of its own color, i.e. in a sheet
        // or flap that sticks out. It takes the color of the nearest thick voxel of any color.
        // Changes `current` and returns the voxels that changed.
        //
        // Creases: where two surfaces nearly touch (a cuff pressed on a hand, the beard on the body), the air gap is
        // narrower than a voxel and the voxels there count as solid. The surface still passes through them, so a
        // solid seed voxel off the surface layer marks a crease. Those voxels count as a gap for the thickness test:
        // a color band around a crease is really two sheets, one on each side of the gap.
        std::vector<std::size_t> RemoveThinRegions(const VoxelGrid &grid, const std::vector<std::uint8_t> &surface,
                                                   std::vector<std::uint16_t> &current,
                                                   const std::vector<std::uint16_t> &labels, double radius,
                                                   double reach, std::size_t &creaseVoxels)
        {
            std::vector<std::uint8_t> crease(grid.count, 0);
            creaseVoxels = 0;
            for (std::size_t index = 0; index < grid.count; ++index)
            {
                if (grid.solid[index] && grid.seeds[index] && !surface[index])
                {
                    crease[index] = 1;
                    ++creaseVoxels;
                }
            }
            const double r2 = radius * radius;
            const double reach2 = reach * reach;
            std::vector<std::uint16_t> kept(grid.count, 0);
            std::vector<std::uint8_t> protruding(grid.count, 0);
            std::vector<std::uint32_t> distance(grid.count);
            bool anyKept = false;
            for (const auto label : labels)
            {
                bool any = false;
                for (std::size_t index = 0; index < grid.count; ++index)
                {
                    const bool in = grid.solid[index] && !crease[index] && current[index] == label;
                    distance[index] = in ? Far : 0u;
                    any = any || in;
                }
                if (!any)
                {
                    continue;
                }
                SquaredDistanceTransform(grid, distance, nullptr); // to the nearest voxel not of this color
                bool anyEroded = false;
                for (std::size_t index = 0; index < grid.count; ++index)
                {
                    const bool eroded =
                        grid.solid[index] && !crease[index] && current[index] == label && distance[index] > r2;
                    distance[index] = eroded ? 0u : Far;
                    anyEroded = anyEroded || eroded;
                }
                if (!anyEroded)
                {
                    continue; // the whole color is thinner than the limit
                }
                SquaredDistanceTransform(grid, distance, nullptr); // to the nearest eroded voxel
                for (std::size_t index = 0; index < grid.count; ++index)
                {
                    const bool keep =
                        grid.solid[index] && !crease[index] && current[index] == label && distance[index] <= r2;
                    if (keep)
                    {
                        kept[index] = label;
                        anyKept = true;
                    }
                    distance[index] = keep ? 0u : Far;
                }
                SquaredDistanceTransform(grid, distance, nullptr); // to the thick part of this color
                for (std::size_t index = 0; index < grid.count; ++index)
                {
                    if (grid.solid[index] && current[index] == label && distance[index] > reach2)
                    {
                        protruding[index] = 1;
                    }
                }
            }
            if (!anyKept)
            {
                return {};
            }

            for (std::size_t index = 0; index < grid.count; ++index)
            {
                distance[index] = kept[index] ? 0u : Far;
            }
            auto nearest = kept;
            SquaredDistanceTransform(grid, distance, &nearest);
            std::vector<std::size_t> changed;
            for (std::size_t index = 0; index < grid.count; ++index)
            {
                if (protruding[index] && nearest[index] && nearest[index] != current[index])
                {
                    current[index] = nearest[index];
                    changed.push_back(index);
                }
            }
            return changed;
        }
    } // namespace

    std::vector<std::vector<float>> SolveLabelProbabilities(const VoxelGrid &grid,
                                                            const std::vector<std::uint16_t> &labels,
                                                            const LabelFieldOptions &options,
                                                            LabelFieldReport &report)
    {
        auto voxelLabels = grid.labels;
        const auto surface = SurfaceLayer(grid);
        auto fixed = surface;
        std::vector<std::vector<float>> fields;
        Solve(grid, voxelLabels, fixed, labels, options, fields, report);
        if (options.minThickness <= 0.0 || labels.size() < 2 || report.freeVoxels == 0)
        {
            return fields;
        }

        // Minimum thickness: open each color region, give the thin parts to their thick neighbors, freeze those
        // voxels (and the recolored surface) at the new color and solve again so the walls stay smooth.
        report.thicknessRadius = (std::max)(1.0, options.minThickness / (2.0 * grid.pitch) - 0.5);
        // A flap must stick out more than twice the limit beyond the thick part of its color. Shorter thin parts are
        // the wedges where a wall leaves the surface at an angle; recoloring those would eat into the painted
        // surface along every color boundary.
        const double reach = (std::max)(2.0, 2.0 * options.minThickness / grid.pitch);
        for (int round = 0; round <= options.maxThicknessRounds; ++round)
        {
            std::vector<std::uint16_t> current(grid.count, 0);
            for (std::size_t index = 0; index < grid.count; ++index)
            {
                if (!grid.solid[index])
                {
                    continue;
                }
                std::size_t best = 0;
                for (std::size_t s = 1; s < fields.size(); ++s)
                {
                    best = fields[s][index] > fields[best][index] ? s : best;
                }
                current[index] = labels[best];
            }
            const auto changed = RemoveThinRegions(grid, surface, current, labels, report.thicknessRadius, reach,
                                                   report.creaseVoxels);
            report.thinPerRound.push_back(changed.size());
            if (changed.empty() || round == options.maxThicknessRounds)
            {
                break; // clean, or out of rounds: report what is left
            }
            ++report.thicknessRounds;
            report.thinVoxels += changed.size();
            bool surfaceChanged = false;
            for (const auto index : changed)
            {
                voxelLabels[index] = current[index];
                fixed[index] = 1;
                if (surface[index])
                {
                    ++report.surfaceVoxelsRecolored;
                    surfaceChanged = true;
                }
            }
            if (surfaceChanged)
            {
                // Outside the solid, follow the nearest surface voxel so the cutters leave the surface where the
                // surface color now changes.
                std::vector<std::uint32_t> distance(grid.count);
                std::vector<std::uint16_t> nearest(grid.count, 0);
                for (std::size_t index = 0; index < grid.count; ++index)
                {
                    distance[index] = surface[index] ? 0u : Far;
                    nearest[index] = surface[index] ? voxelLabels[index] : 0;
                }
                SquaredDistanceTransform(grid, distance, &nearest);
                for (std::size_t index = 0; index < grid.count; ++index)
                {
                    if (!grid.solid[index] && nearest[index])
                    {
                        voxelLabels[index] = nearest[index];
                    }
                }
            }
            Solve(grid, voxelLabels, fixed, labels, options, fields, report);
        }
        return fields;
    }

} // namespace mfa::split
