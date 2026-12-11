#include "MeshRepair.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <unordered_map>

namespace mfa::split
{
    namespace
    {
        struct PositionKey
        {
            std::uint64_t bits[3];
            bool operator==(const PositionKey &other) const
            {
                return bits[0] == other.bits[0] && bits[1] == other.bits[1] && bits[2] == other.bits[2];
            }
        };

        struct PositionKeyHash
        {
            std::size_t operator()(const PositionKey &key) const
            {
                std::uint64_t hash = 1469598103934665603ull;
                for (auto bits : key.bits)
                {
                    hash = (hash ^ bits) * 1099511628211ull;
                    hash ^= hash >> 29;
                }
                return static_cast<std::size_t>(hash);
            }
        };

        PositionKey KeyOf(const Vec3 &position)
        {
            PositionKey key{};
            for (int axis = 0; axis < 3; ++axis)
            {
                const double value = position[axis] + 0.0; // folds -0.0 into +0.0
                std::memcpy(&key.bits[axis], &value, sizeof(value));
            }
            return key;
        }

        // Merges vertices with bit-identical positions. Files often repeat a vertex per object or per triangle.
        std::size_t WeldVertices(LabeledMesh &mesh)
        {
            std::unordered_map<PositionKey, std::uint32_t, PositionKeyHash> indexByPosition;
            indexByPosition.reserve(mesh.positions.size());
            std::vector<std::uint32_t> remap(mesh.positions.size());
            std::vector<Vec3> positions;
            positions.reserve(mesh.positions.size());
            for (std::size_t index = 0; index < mesh.positions.size(); ++index)
            {
                const auto [found, inserted] =
                    indexByPosition.try_emplace(KeyOf(mesh.positions[index]), static_cast<std::uint32_t>(positions.size()));
                if (inserted)
                {
                    positions.push_back(mesh.positions[index]);
                }
                remap[index] = found->second;
            }
            const auto welded = mesh.positions.size() - positions.size();
            mesh.positions = std::move(positions);
            for (auto &triangle : mesh.triangles)
            {
                for (auto &vertex : triangle)
                {
                    vertex = remap[vertex];
                }
            }
            return welded;
        }

        template <typename Keep>
        void FilterTriangles(LabeledMesh &mesh, Keep keep)
        {
            std::size_t write = 0;
            for (std::size_t read = 0; read < mesh.triangles.size(); ++read)
            {
                if (keep(read))
                {
                    mesh.triangles[write] = mesh.triangles[read];
                    mesh.labels[write] = mesh.labels[read];
                    ++write;
                }
            }
            mesh.triangles.resize(write);
            mesh.labels.resize(write);
        }

        // Removes repeated triangles. Copies with the same winding collapse to one; a pair with opposite windings is a
        // zero-thickness sheet and both copies go.
        std::size_t RemoveDuplicateTriangles(LabeledMesh &mesh)
        {
            struct Entry
            {
                std::array<std::uint32_t, 3> sorted;
                int winding; // +1 if the triangle's cyclic order matches sorted order, else -1
                std::uint32_t triangle;
            };
            std::vector<Entry> entries(mesh.triangles.size());
            for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
            {
                auto t = mesh.triangles[index];
                // Rotate so the smallest index comes first; the cyclic order then shows the winding.
                while (t[0] > t[1] || t[0] > t[2])
                {
                    t = {t[1], t[2], t[0]};
                }
                const int winding = t[1] < t[2] ? 1 : -1;
                if (winding < 0)
                {
                    std::swap(t[1], t[2]);
                }
                entries[index] = {t, winding, static_cast<std::uint32_t>(index)};
            }
            std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b)
                      { return a.sorted != b.sorted ? a.sorted < b.sorted : a.triangle < b.triangle; });

            std::vector<std::uint8_t> keep(mesh.triangles.size(), 0);
            std::size_t removed = 0;
            for (std::size_t begin = 0; begin < entries.size();)
            {
                std::size_t end = begin + 1;
                while (end < entries.size() && entries[end].sorted == entries[begin].sorted)
                {
                    ++end;
                }
                int net = 0;
                for (std::size_t i = begin; i < end; ++i)
                {
                    net += entries[i].winding;
                }
                std::size_t kept = 0;
                if (net != 0)
                {
                    const int wanted = net > 0 ? 1 : -1;
                    for (std::size_t i = begin; i < end; ++i)
                    {
                        if (entries[i].winding == wanted)
                        {
                            keep[entries[i].triangle] = 1;
                            kept = 1;
                            break;
                        }
                    }
                }
                removed += (end - begin) - kept;
                begin = end;
            }
            FilterTriangles(mesh, [&](std::size_t index) { return keep[index] != 0; });
            return removed;
        }

        std::uint32_t FindRoot(std::vector<std::uint32_t> &parent, std::uint32_t node)
        {
            while (parent[node] != node)
            {
                parent[node] = parent[parent[node]];
                node = parent[node];
            }
            return node;
        }

        void RemoveUnusedVertices(LabeledMesh &mesh)
        {
            constexpr auto Unused = (std::numeric_limits<std::uint32_t>::max)();
            std::vector<std::uint32_t> remap(mesh.positions.size(), Unused);
            std::vector<Vec3> positions;
            for (auto &triangle : mesh.triangles)
            {
                for (auto &vertex : triangle)
                {
                    if (remap[vertex] == Unused)
                    {
                        remap[vertex] = static_cast<std::uint32_t>(positions.size());
                        positions.push_back(mesh.positions[vertex]);
                    }
                    vertex = remap[vertex];
                }
            }
            mesh.positions = std::move(positions);
        }
    } // namespace

    namespace
    {
        struct DirectedEdge
        {
            std::uint64_t key; // undirected: (min << 32) | max
            std::uint32_t from, to;
            std::uint32_t triangle;
        };

        std::vector<DirectedEdge> SortedEdges(const std::vector<Triangle> &triangles)
        {
            std::vector<DirectedEdge> edges;
            edges.reserve(triangles.size() * 3);
            for (std::uint32_t index = 0; index < triangles.size(); ++index)
            {
                const auto &triangle = triangles[index];
                for (int corner = 0; corner < 3; ++corner)
                {
                    const auto a = triangle[corner], b = triangle[(corner + 1) % 3];
                    edges.push_back({(std::uint64_t{(std::min)(a, b)} << 32) | (std::max)(a, b), a, b, index});
                }
            }
            std::sort(edges.begin(), edges.end(),
                      [](const DirectedEdge &x, const DirectedEdge &y) { return x.key < y.key; });
            return edges;
        }

        // Two triangles that traverse a shared edge in the same direction lie on top of each other (one faces the
        // wrong way or both cover the same patch). Remove both; the hole they leave is filled afterwards.
        std::size_t RemoveOverlappingPairs(LabeledMesh &mesh)
        {
            std::size_t removed = 0;
            for (;;)
            {
                const auto edges = SortedEdges(mesh.triangles);
                std::vector<std::uint8_t> drop(mesh.triangles.size(), 0);
                bool any = false;
                for (std::size_t begin = 0; begin < edges.size();)
                {
                    std::size_t end = begin + 1;
                    while (end < edges.size() && edges[end].key == edges[begin].key)
                    {
                        ++end;
                    }
                    if (end - begin == 2 && edges[begin].from == edges[begin + 1].from)
                    {
                        drop[edges[begin].triangle] = 1;
                        drop[edges[begin + 1].triangle] = 1;
                        any = true;
                    }
                    begin = end;
                }
                if (!any)
                {
                    return removed;
                }
                const auto before = mesh.triangles.size();
                FilterTriangles(mesh, [&](std::size_t index) { return drop[index] == 0; });
                removed += before - mesh.triangles.size();
            }
        }

        // Closes small holes. Every boundary edge a->b needs a new triangle containing b->a, so holes are traced
        // along the reversed boundary edges. A pinched vertex (two holes touching at a corner) has two outgoing
        // edges; the trace then splits off a simple loop whenever it revisits a vertex. Each loop gets a triangle fan
        // with the color of the surface next to it. Loops longer than maxEdges, and open chains, stay as they are.
        void FillHoles(LabeledMesh &mesh, std::size_t maxEdges, std::size_t &filled, std::size_t &leftOpen)
        {
            const auto edges = SortedEdges(mesh.triangles);
            std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> outgoing;
            std::unordered_map<std::uint64_t, std::uint16_t> labelOfHoleEdge;
            for (std::size_t begin = 0; begin < edges.size();)
            {
                std::size_t end = begin + 1;
                while (end < edges.size() && edges[end].key == edges[begin].key)
                {
                    ++end;
                }
                if (end - begin == 1)
                {
                    const auto &edge = edges[begin];
                    outgoing[edge.to].push_back(edge.from);
                    labelOfHoleEdge[(std::uint64_t{edge.to} << 32) | edge.from] = mesh.labels[edge.triangle];
                }
                begin = end;
            }

            const auto takeEdge = [&](std::uint32_t vertex, std::uint32_t &next)
            {
                const auto found = outgoing.find(vertex);
                if (found == outgoing.end() || found->second.empty())
                {
                    return false;
                }
                next = found->second.back();
                found->second.pop_back();
                return true;
            };

            const auto emitLoop = [&](const std::vector<std::uint32_t> &loop)
            {
                if (loop.size() < 3 || loop.size() > maxEdges)
                {
                    ++leftOpen;
                    return;
                }
                const auto label = labelOfHoleEdge[(std::uint64_t{loop[0]} << 32) | loop[1]];
                for (std::size_t i = 1; i + 1 < loop.size(); ++i)
                {
                    mesh.triangles.push_back({loop[0], loop[i], loop[i + 1]});
                    mesh.labels.push_back(label);
                }
                ++filled;
            };

            std::vector<std::uint32_t> starts;
            for (const auto &[vertex, targets] : outgoing)
            {
                starts.push_back(vertex);
            }
            std::sort(starts.begin(), starts.end());
            for (const auto start : starts)
            {
                std::vector<std::uint32_t> path{start};
                std::unordered_map<std::uint32_t, std::size_t> position{{start, 0}};
                std::uint32_t next = 0;
                while (takeEdge(path.back(), next))
                {
                    if (const auto found = position.find(next); found != position.end())
                    {
                        // Back at a vertex of the current path: path[found..] is a closed loop.
                        const std::vector<std::uint32_t> loop(path.begin() + static_cast<std::ptrdiff_t>(found->second),
                                                              path.end());
                        emitLoop(loop);
                        for (std::size_t i = found->second + 1; i < path.size(); ++i)
                        {
                            position.erase(path[i]);
                        }
                        path.resize(found->second + 1);
                        if (path.size() == 1 && outgoing[start].empty())
                        {
                            break;
                        }
                        continue;
                    }
                    position[next] = path.size();
                    path.push_back(next);
                }
                if (path.size() > 1)
                {
                    ++leftOpen; // an open chain of boundary edges
                }
            }
        }
    } // namespace

    EdgeStats CountEdges(const std::vector<Triangle> &triangles)
    {
        const auto edges = SortedEdges(triangles);
        EdgeStats stats;
        for (std::size_t begin = 0; begin < edges.size();)
        {
            std::size_t end = begin + 1;
            while (end < edges.size() && edges[end].key == edges[begin].key)
            {
                ++end;
            }
            ++stats.edges;
            if (end - begin == 1)
            {
                ++stats.boundaryEdges;
            }
            else if (end - begin > 2)
            {
                ++stats.nonManifoldEdges;
            }
            else if (edges[begin].from == edges[begin + 1].from)
            {
                ++stats.flippedEdges;
            }
            begin = end;
        }
        return stats;
    }

    void RepairMesh(LabeledMesh &mesh, const MeshRepairOptions &options, MeshRepairReport &report)
    {
        report.before = CountEdges(mesh.triangles);
        report.weldedVertices = WeldVertices(mesh);

        const auto beforeDegenerate = mesh.triangles.size();
        FilterTriangles(mesh, [&](std::size_t index)
                        {
                            const auto &t = mesh.triangles[index];
                            return t[0] != t[1] && t[1] != t[2] && t[2] != t[0];
                        });
        report.degenerateTriangles = beforeDegenerate - mesh.triangles.size();
        report.duplicateTriangles = RemoveDuplicateTriangles(mesh);

        // Shells: groups of triangles connected through shared vertices.
        std::vector<std::uint32_t> parent(mesh.positions.size());
        std::iota(parent.begin(), parent.end(), 0u);
        for (const auto &triangle : mesh.triangles)
        {
            const auto root = FindRoot(parent, triangle[0]);
            parent[FindRoot(parent, triangle[1])] = root;
            parent[FindRoot(parent, triangle[2])] = FindRoot(parent, root);
        }

        // Signed volume per shell (divergence theorem), measured around the bounding-box center for precision.
        const auto bounds = ComputeBounds(mesh.positions);
        const auto center = Scale(Add(bounds.min, bounds.max), 0.5);
        std::unordered_map<std::uint32_t, std::pair<double, std::size_t>> shells; // root -> (volume, triangles)
        std::vector<std::uint32_t> triangleShell(mesh.triangles.size());
        for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
        {
            const auto &t = mesh.triangles[index];
            const auto a = Sub(mesh.positions[t[0]], center);
            const auto b = Sub(mesh.positions[t[1]], center);
            const auto c = Sub(mesh.positions[t[2]], center);
            const auto root = FindRoot(parent, t[0]);
            triangleShell[index] = root;
            auto &shell = shells[root];
            shell.first += Dot(a, Cross(b, c)) / 6.0;
            ++shell.second;
        }
        report.shells = shells.size();

        double largest = 0.0;
        for (const auto &[root, shell] : shells)
        {
            largest = (std::max)(largest, std::abs(shell.first));
        }
        std::unordered_map<std::uint32_t, bool> keepShell;
        for (const auto &[root, shell] : shells)
        {
            const bool keep = std::abs(shell.first) >= options.minShellFraction * largest;
            keepShell[root] = keep;
            if (keep)
            {
                report.volume += shell.first;
            }
            else
            {
                report.droppedShells.push_back({shell.second, shell.first});
            }
        }
        FilterTriangles(mesh, [&](std::size_t index) { return keepShell[triangleShell[index]]; });
        report.overlappingTriangles = RemoveOverlappingPairs(mesh);
        FillHoles(mesh, options.maxHoleEdges, report.holesFilled, report.holesLeftOpen);

        if (report.volume < 0.0)
        {
            // The whole mesh is inside out: flip every triangle.
            for (auto &triangle : mesh.triangles)
            {
                std::swap(triangle[1], triangle[2]);
            }
            report.volume = -report.volume;
            report.flippedInsideOut = true;
        }

        RemoveUnusedVertices(mesh);
        report.after = CountEdges(mesh.triangles);
    }

} // namespace mfa::split
