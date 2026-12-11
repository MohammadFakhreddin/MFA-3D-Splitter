#include "RandomWalk.hpp"

#include "SparseSolver.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <utility>
#include <vector>

// How the paper maps onto this file
// ---------------------------------
// The mesh is a graph: vertices are nodes, triangle edges are links with a weight w_ij (how easily a random walker
// steps across). For each color k, x_i^k is the probability that a walker starting at vertex i first reaches a
// vertex already known to be color k. Those probabilities minimize the Dirichlet energy
//
//     E(x) = sum_ij w_ij (x_i - x_j)^2  +  sum_i lambda_i (x_i - b_i)^2                       (paper eq. 4)
//
// where the second term is the paper's soft constraint: on the original color boundary we pull x_i toward b_i (the
// share of the vertex's triangles that were color k), so the refined boundary stays near what was painted.
// Setting dE/dx = 0 for the unknown vertices U, with the known (seed) vertices S fixed, gives one sparse linear system
// per color:
//
//     (D + Lambda - W)_UU x_U = W_US s^k + Lambda b^k
//
// D is the weighted degree, W the weights, s^k is 1 on seeds of color k and 0 on other seeds. The matrix is
// symmetric positive definite, so conjugate gradients solve it. Each vertex takes the color with the largest
// probability (paper section 6, multi-label cutting).
//
// Edge weights follow eq. 5 and 6: a distance d_ij = w1 |v_i - v_j| + w2 |n_i - n_j| + w3 f(kappa_ij), with
// f = kappa on convex edges and 5|kappa| on concave ones, and w_ij = exp(-d_ij^2). Concave creases get a large
// distance and a tiny weight, so walkers rarely cross them and the boundary settles into them.

namespace mfa::split
{
    namespace
    {
        constexpr std::uint16_t NoLabel = (std::numeric_limits<std::uint16_t>::max)();
        constexpr std::uint32_t NoIndex = (std::numeric_limits<std::uint32_t>::max)();
        constexpr double MinimumWeight = 1e-8; // keeps every unknown connected, so the system stays definite

        std::uint64_t EdgeKey(std::uint32_t a, std::uint32_t b)
        {
            return (std::uint64_t{(std::min)(a, b)} << 32) | (std::max)(a, b);
        }

        struct Graph
        {
            std::vector<std::uint64_t> edges;  // unique, as EdgeKey
            std::vector<std::uint32_t> start;  // per vertex, into neighbor/edgeOf; size V + 1
            std::vector<std::uint32_t> neighbor;
            std::vector<std::uint32_t> edgeOf;
        };

        Graph BuildGraph(const LabeledMesh &mesh)
        {
            Graph graph;
            graph.edges.reserve(mesh.triangles.size() * 3);
            for (const auto &triangle : mesh.triangles)
            {
                for (int corner = 0; corner < 3; ++corner)
                {
                    graph.edges.push_back(EdgeKey(triangle[corner], triangle[(corner + 1) % 3]));
                }
            }
            std::sort(graph.edges.begin(), graph.edges.end());
            graph.edges.erase(std::unique(graph.edges.begin(), graph.edges.end()), graph.edges.end());

            const auto vertexCount = mesh.positions.size();
            graph.start.assign(vertexCount + 1, 0);
            for (const auto key : graph.edges)
            {
                ++graph.start[(key >> 32) + 1];
                ++graph.start[(key & 0xFFFFFFFFu) + 1];
            }
            std::partial_sum(graph.start.begin(), graph.start.end(), graph.start.begin());
            graph.neighbor.resize(graph.edges.size() * 2);
            graph.edgeOf.resize(graph.edges.size() * 2);
            std::vector<std::uint32_t> fill(graph.start.begin(), graph.start.end() - 1);
            for (std::uint32_t edge = 0; edge < graph.edges.size(); ++edge)
            {
                const auto a = static_cast<std::uint32_t>(graph.edges[edge] >> 32);
                const auto b = static_cast<std::uint32_t>(graph.edges[edge] & 0xFFFFFFFFu);
                graph.neighbor[fill[a]] = b;
                graph.edgeOf[fill[a]++] = edge;
                graph.neighbor[fill[b]] = a;
                graph.edgeOf[fill[b]++] = edge;
            }
            return graph;
        }

        // Area-weighted vertex normals.
        std::vector<Vec3> VertexNormals(const LabeledMesh &mesh)
        {
            std::vector<Vec3> normals(mesh.positions.size(), Vec3{0, 0, 0});
            for (const auto &triangle : mesh.triangles)
            {
                const auto areaVector = AreaVector(mesh.positions, triangle);
                for (const auto vertex : triangle)
                {
                    normals[vertex] = Add(normals[vertex], areaVector);
                }
            }
            for (auto &normal : normals)
            {
                const auto length = Length(normal);
                normal = length > 0.0 ? Scale(normal, 1.0 / length) : Vec3{0, 0, 0};
            }
            return normals;
        }

        // Paper eq. 5 and 6, on a copy of the mesh scaled so its bounding-box diagonal is 1.
        std::vector<double> EdgeWeights(const LabeledMesh &mesh, const Graph &graph, const std::vector<Vec3> &normals,
                                        const RefineOptions &options)
        {
            const auto bounds = ComputeBounds(mesh.positions);
            const double diagonal = Length(bounds.Size());
            const double toUnit = diagonal > 0.0 ? 1.0 / diagonal : 1.0;

            std::vector<std::array<float, 3>> terms(graph.edges.size());
            std::array<double, 3> mean{0.0, 0.0, 0.0};
            for (std::size_t edge = 0; edge < graph.edges.size(); ++edge)
            {
                const auto i = static_cast<std::uint32_t>(graph.edges[edge] >> 32);
                const auto j = static_cast<std::uint32_t>(graph.edges[edge] & 0xFFFFFFFFu);
                const auto delta = Scale(Sub(mesh.positions[i], mesh.positions[j]), toUnit);
                const auto normalDelta = Sub(normals[i], normals[j]);
                const double length = Length(delta);
                // Normal curvature along the edge, averaged from both ends (Meyer et al.):
                // kappa = (n_i - n_j) . (v_i - v_j) / |v_i - v_j|^2, positive on convex edges, negative on concave.
                const double kappa = length > 0.0 ? Dot(normalDelta, delta) / (length * length) : 0.0;
                const double curvature = kappa >= 0.0 ? kappa : -options.concaveFactor * kappa;
                terms[edge] = {static_cast<float>(length), static_cast<float>(Length(normalDelta)),
                               static_cast<float>(curvature)};
                mean[0] += length;
                mean[1] += terms[edge][1];
                mean[2] += curvature;
            }

            // Scale each term so their averages have the ratio 1 : 10 : 100 and the average distance is 1.
            std::array<double, 3> factor{0.0, 0.0, 0.0};
            double ratioSum = 0.0;
            for (int term = 0; term < 3; ++term)
            {
                mean[term] /= (std::max)(std::size_t{1}, graph.edges.size());
                if (mean[term] > 0.0)
                {
                    ratioSum += options.termRatio[term];
                }
            }
            for (int term = 0; term < 3; ++term)
            {
                if (mean[term] > 0.0 && ratioSum > 0.0)
                {
                    factor[term] = options.termRatio[term] / (ratioSum * mean[term]);
                }
            }

            std::vector<double> weights(graph.edges.size());
            for (std::size_t edge = 0; edge < graph.edges.size(); ++edge)
            {
                const double distance =
                    factor[0] * terms[edge][0] + factor[1] * terms[edge][1] + factor[2] * terms[edge][2];
                weights[edge] = (std::max)(std::exp(-distance * distance), MinimumWeight);
            }
            return weights;
        }

        struct Link
        {
            std::uint32_t a, b; // two triangles sharing an edge
            double length;      // of that edge
        };

        std::vector<Link> TriangleLinks(const LabeledMesh &mesh)
        {
            struct HalfEdge
            {
                std::uint64_t key;
                std::uint32_t triangle;
            };
            std::vector<HalfEdge> halfEdges;
            halfEdges.reserve(mesh.triangles.size() * 3);
            for (std::uint32_t index = 0; index < mesh.triangles.size(); ++index)
            {
                const auto &t = mesh.triangles[index];
                for (int corner = 0; corner < 3; ++corner)
                {
                    halfEdges.push_back({EdgeKey(t[corner], t[(corner + 1) % 3]), index});
                }
            }
            std::sort(halfEdges.begin(), halfEdges.end(),
                      [](const HalfEdge &a, const HalfEdge &b) { return a.key < b.key; });

            std::vector<Link> links;
            for (std::size_t begin = 0; begin < halfEdges.size();)
            {
                std::size_t end = begin + 1;
                while (end < halfEdges.size() && halfEdges[end].key == halfEdges[begin].key)
                {
                    ++end;
                }
                const auto key = halfEdges[begin].key;
                const double length = Length(Sub(mesh.positions[key >> 32], mesh.positions[key & 0xFFFFFFFFu]));
                for (std::size_t i = begin + 1; i < end; ++i)
                {
                    links.push_back({halfEdges[i - 1].triangle, halfEdges[i].triangle, length});
                }
                begin = end;
            }
            return links;
        }

        // For each triangle, a representative triangle of its region: the edge-connected triangles of one color.
        std::vector<std::uint32_t> ColorRegions(const LabeledMesh &mesh, const std::vector<Link> &links)
        {
            std::vector<std::uint32_t> parent(mesh.triangles.size());
            std::iota(parent.begin(), parent.end(), 0u);
            const auto find = [&](std::uint32_t node)
            {
                while (parent[node] != node)
                {
                    parent[node] = parent[parent[node]];
                    node = parent[node];
                }
                return node;
            };
            for (const auto &link : links)
            {
                if (mesh.labels[link.a] == mesh.labels[link.b])
                {
                    parent[find(link.a)] = find(link.b);
                }
            }
            for (std::uint32_t index = 0; index < parent.size(); ++index)
            {
                parent[index] = find(index);
            }
            return parent;
        }

        // Merges same-color regions smaller than minArea into the neighboring color they share the most edge length
        // with.
        std::size_t MergeSmallIslands(LabeledMesh &mesh, double minArea)
        {
            const auto links = TriangleLinks(mesh);
            const auto region = ColorRegions(mesh, links);

            std::unordered_map<std::uint32_t, double> area;
            for (std::uint32_t index = 0; index < mesh.triangles.size(); ++index)
            {
                area[region[index]] += TriangleArea(mesh.positions, mesh.triangles[index]);
            }

            // For each small region, the shared border length per neighboring label.
            std::unordered_map<std::uint32_t, std::unordered_map<std::uint16_t, double>> border;
            for (const auto &link : links)
            {
                if (mesh.labels[link.a] == mesh.labels[link.b])
                {
                    continue;
                }
                if (area[region[link.a]] < minArea)
                {
                    border[region[link.a]][mesh.labels[link.b]] += link.length;
                }
                if (area[region[link.b]] < minArea)
                {
                    border[region[link.b]][mesh.labels[link.a]] += link.length;
                }
            }

            std::unordered_map<std::uint32_t, std::uint16_t> newLabel;
            for (const auto &[root, lengths] : border)
            {
                const auto best = std::max_element(lengths.begin(), lengths.end(),
                                                   [](const auto &a, const auto &b) { return a.second < b.second; });
                newLabel[root] = best->first;
            }
            for (std::uint32_t index = 0; index < mesh.triangles.size(); ++index)
            {
                if (const auto found = newLabel.find(region[index]); found != newLabel.end())
                {
                    mesh.labels[index] = found->second;
                }
            }
            return newLabel.size();
        }
    } // namespace

    void RefineLabels(LabeledMesh &mesh, const RefineOptions &options, RefineReport &report)
    {
        const auto vertexCount = mesh.positions.size();
        report.vertices = vertexCount;
        if (mesh.palette.size() < 2 || mesh.triangles.empty())
        {
            return;
        }

        const auto graph = BuildGraph(mesh);
        report.edges = graph.edges.size();
        const auto weights = EdgeWeights(mesh, graph, VertexNormals(mesh), options);

        std::vector<double> degree(vertexCount, 0.0);
        for (std::size_t vertex = 0; vertex < vertexCount; ++vertex)
        {
            for (auto slot = graph.start[vertex]; slot < graph.start[vertex + 1]; ++slot)
            {
                degree[vertex] += weights[graph.edgeOf[slot]];
            }
        }

        // A vertex is a boundary vertex when its triangles carry more than one color.
        std::vector<std::uint16_t> vertexLabel(vertexCount, NoLabel);
        std::vector<std::uint8_t> boundary(vertexCount, 0);
        for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
        {
            for (const auto vertex : mesh.triangles[index])
            {
                if (vertexLabel[vertex] == NoLabel)
                {
                    vertexLabel[vertex] = mesh.labels[index];
                }
                else if (vertexLabel[vertex] != mesh.labels[index])
                {
                    boundary[vertex] = 1;
                }
            }
        }

        // Unknowns: every vertex within `band` edges of a boundary vertex. Everything else is a seed whose k-ring
        // carries a single color.
        std::vector<int> hops(vertexCount, -1);
        std::vector<std::uint32_t> queue;
        for (std::uint32_t vertex = 0; vertex < vertexCount; ++vertex)
        {
            if (boundary[vertex])
            {
                hops[vertex] = 0;
                queue.push_back(vertex);
                ++report.boundaryVertices;
            }
        }
        for (std::size_t head = 0; head < queue.size(); ++head)
        {
            const auto vertex = queue[head];
            if (hops[vertex] >= options.band)
            {
                continue;
            }
            for (auto slot = graph.start[vertex]; slot < graph.start[vertex + 1]; ++slot)
            {
                const auto next = graph.neighbor[slot];
                if (hops[next] < 0)
                {
                    hops[next] = hops[vertex] + 1;
                    queue.push_back(next);
                }
            }
        }
        const std::vector<std::uint32_t> unknowns = std::move(queue);
        report.unknownVertices = unknowns.size();
        if (unknowns.empty())
        {
            return;
        }
        std::vector<std::uint32_t> unknownIndex(vertexCount, NoIndex);
        for (std::uint32_t row = 0; row < unknowns.size(); ++row)
        {
            unknownIndex[unknowns[row]] = row;
        }

        // Soft-constraint targets b on boundary vertices: the area share of each color around the vertex.
        std::vector<std::vector<std::pair<std::uint16_t, double>>> targets(unknowns.size());
        for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
        {
            const double area = TriangleArea(mesh.positions, mesh.triangles[index]);
            for (const auto vertex : mesh.triangles[index])
            {
                if (!boundary[vertex])
                {
                    continue;
                }
                auto &target = targets[unknownIndex[vertex]];
                auto found = std::find_if(target.begin(), target.end(),
                                          [&](const auto &entry) { return entry.first == mesh.labels[index]; });
                if (found == target.end())
                {
                    target.emplace_back(mesh.labels[index], area);
                }
                else
                {
                    found->second += area;
                }
            }
        }
        for (auto &target : targets)
        {
            double total = 0.0;
            for (const auto &entry : target)
            {
                total += entry.second;
            }
            for (auto &entry : target)
            {
                entry.second = total > 0.0 ? entry.second / total : 1.0 / static_cast<double>(target.size());
            }
        }
        const auto targetFor = [&](std::uint32_t row, std::uint16_t label)
        {
            for (const auto &entry : targets[row])
            {
                if (entry.first == label)
                {
                    return entry.second;
                }
            }
            return 0.0;
        };

        // Which colors take part: those of seeds next to the band and those around boundary vertices.
        std::vector<std::uint8_t> involved(mesh.palette.size(), 0);
        for (std::uint32_t row = 0; row < unknowns.size(); ++row)
        {
            const auto vertex = unknowns[row];
            for (auto slot = graph.start[vertex]; slot < graph.start[vertex + 1]; ++slot)
            {
                const auto next = graph.neighbor[slot];
                if (unknownIndex[next] == NoIndex && vertexLabel[next] != NoLabel)
                {
                    involved[vertexLabel[next]] = 1;
                }
            }
            for (const auto &entry : targets[row])
            {
                involved[entry.first] = 1;
            }
        }

        // The system matrix (D + Lambda - W) restricted to the unknowns, diagonal entry first in each row.
        std::vector<double> lambda(unknowns.size(), 0.0);
        CsrMatrix matrix;
        matrix.rowStart.reserve(unknowns.size() + 1);
        matrix.rowStart.push_back(0);
        for (std::uint32_t row = 0; row < unknowns.size(); ++row)
        {
            const auto vertex = unknowns[row];
            lambda[row] = boundary[vertex] ? options.softWeight * degree[vertex] : 0.0;
            matrix.columns.push_back(row);
            matrix.values.push_back(degree[vertex] + lambda[row]);
            for (auto slot = graph.start[vertex]; slot < graph.start[vertex + 1]; ++slot)
            {
                const auto column = unknownIndex[graph.neighbor[slot]];
                if (column != NoIndex)
                {
                    matrix.columns.push_back(column);
                    matrix.values.push_back(-weights[graph.edgeOf[slot]]);
                }
            }
            matrix.rowStart.push_back(static_cast<std::uint32_t>(matrix.columns.size()));
        }

        // One solve per color; each unknown keeps the color with the highest probability.
        std::vector<double> bestProbability(unknowns.size(), -std::numeric_limits<double>::infinity());
        std::vector<std::uint16_t> bestLabel(unknowns.size(), NoLabel);
        std::vector<double> rhs(unknowns.size()), x(unknowns.size());
        for (std::uint16_t label = 0; label < mesh.palette.size(); ++label)
        {
            if (!involved[label])
            {
                continue;
            }
            ++report.labelsSolved;
            for (std::uint32_t row = 0; row < unknowns.size(); ++row)
            {
                const auto vertex = unknowns[row];
                double value = 0.0;
                for (auto slot = graph.start[vertex]; slot < graph.start[vertex + 1]; ++slot)
                {
                    const auto next = graph.neighbor[slot];
                    if (unknownIndex[next] == NoIndex && vertexLabel[next] == label)
                    {
                        value += weights[graph.edgeOf[slot]]; // W_US s^k
                    }
                }
                const double target = boundary[vertex] ? targetFor(row, label) : (vertexLabel[vertex] == label ? 1.0 : 0.0);
                rhs[row] = value + lambda[row] * target;
                x[row] = target; // the original coloring is a good first guess
            }
            const auto result = SolveConjugateGradient(matrix, rhs, x, options.tolerance, options.maxIterations);
            report.maxIterations = (std::max)(report.maxIterations, result.iterations);
            report.worstResidual = (std::max)(report.worstResidual, result.relativeResidual);
            for (std::uint32_t row = 0; row < unknowns.size(); ++row)
            {
                if (x[row] > bestProbability[row])
                {
                    bestProbability[row] = x[row];
                    bestLabel[row] = label;
                }
            }
        }

        std::vector<std::uint16_t> finalLabel = vertexLabel;
        for (std::uint32_t row = 0; row < unknowns.size(); ++row)
        {
            if (bestLabel[row] != NoLabel)
            {
                finalLabel[unknowns[row]] = bestLabel[row];
            }
        }

        // A region with no seed of its own color (thinner than the band, or on a coarse mesh where every vertex is
        // near a boundary) gives the walk nothing to anchor that color; it would only shrink. Keep such regions.
        const auto region = ColorRegions(mesh, TriangleLinks(mesh));
        std::unordered_map<std::uint32_t, bool> anchored;
        for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
        {
            for (const auto vertex : mesh.triangles[index])
            {
                if (unknownIndex[vertex] == NoIndex && vertexLabel[vertex] == mesh.labels[index])
                {
                    anchored[region[index]] = true;
                }
            }
        }

        // A triangle takes the color most of its corners agree on; with three different colors it keeps its own.
        for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
        {
            if (!anchored[region[index]])
            {
                ++report.protectedTriangles;
                continue;
            }
            const auto &t = mesh.triangles[index];
            const auto a = finalLabel[t[0]], b = finalLabel[t[1]], c = finalLabel[t[2]];
            std::uint16_t label = mesh.labels[index];
            if (a == b || a == c)
            {
                label = a;
            }
            else if (b == c)
            {
                label = b;
            }
            if (label != mesh.labels[index] && label != NoLabel)
            {
                mesh.labels[index] = label;
                ++report.changedTriangles;
            }
        }

        report.islandsMerged = MergeSmallIslands(mesh, options.minRegionArea);
    }

} // namespace mfa::split
