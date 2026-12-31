// Splits small two-color models, adds clearance and pegs, and measures the results on the exact solids.
#include "split/Joints.hpp"
#include "split/Layout.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using namespace mfa::split;

    int failures = 0;

    void Check(bool ok, const std::string &what, double value)
    {
        std::cout << (ok ? "  ok    " : "  FAIL  ") << what << " (" << value << ")\n";
        failures += ok ? 0 : 1;
    }

    // A box centered on the origin with n[axis] cells along each axis, optionally blown up to a ball.
    LabeledMesh MakeModel(const Vec3 &size, const std::array<int, 3> &n, double ballRadius,
                          const std::function<bool(const Vec3 &)> &isRed)
    {
        LabeledMesh mesh;
        mesh.palette = {{255, 255, 255}, {200, 0, 0}};
        std::map<std::array<int, 3>, std::uint32_t> known;
        const auto vertex = [&](const std::array<int, 3> &key)
        {
            const auto [found, added] = known.try_emplace(key, static_cast<std::uint32_t>(mesh.positions.size()));
            if (added)
            {
                Vec3 p{};
                for (int axis = 0; axis < 3; ++axis)
                {
                    p[axis] = size[axis] * (double(key[axis]) / n[axis] - 0.5);
                }
                mesh.positions.push_back(ballRadius > 0.0 ? Scale(p, ballRadius / Length(p)) : p);
            }
            return found->second;
        };
        for (int axis = 0; axis < 3; ++axis)
        {
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            for (int side = 0; side < 2; ++side)
            {
                for (int i = 0; i < n[u]; ++i)
                {
                    for (int j = 0; j < n[v]; ++j)
                    {
                        const auto corner = [&](int di, int dj)
                        {
                            std::array<int, 3> key{};
                            key[axis] = side * n[axis];
                            key[u] = i + di;
                            key[v] = j + dj;
                            return vertex(key);
                        };
                        auto a = corner(0, 0), b = corner(1, 0), c = corner(1, 1), d = corner(0, 1);
                        if (side == 0)
                        {
                            std::swap(b, d);
                        }
                        for (const Triangle &triangle : {Triangle{a, b, c}, Triangle{a, c, d}})
                        {
                            const auto center = Scale(Add(Add(mesh.positions[triangle[0]], mesh.positions[triangle[1]]),
                                                          mesh.positions[triangle[2]]), 1.0 / 3.0);
                            mesh.triangles.push_back(triangle);
                            mesh.labels.push_back(isRed(center) ? 1 : 0);
                        }
                    }
                }
            }
        }
        return mesh;
    }

    struct Outcome
    {
        std::vector<Part> before, after;
        JointReport report;
    };

    Outcome Run(const LabeledMesh &mesh, const JointOptions &options)
    {
        VolumeReport volume;
        const auto grid = BuildVolume(mesh, 96, volume);
        PartReport partReport;
        Outcome outcome;
        outcome.before = ExtractParts(mesh, grid, PartOptions{}, partReport, {});
        outcome.after = outcome.before;
        AddJoints(outcome.after, grid, partReport.surfaceId, PartNames(outcome.before, mesh.palette), options,
                  outcome.report, {});
        for (const auto &warning : outcome.report.warnings)
        {
            std::cout << "  warning: " << warning << '\n';
        }
        return outcome;
    }

    double Overlap(const manifold::Manifold &a, const manifold::Manifold &b) { return (a ^ b).Volume(); }

    // The parts are sound, keep the gap, and slide apart along the planned direction without touching.
    void CheckFit(const Outcome &outcome, double clearance)
    {
        Check(outcome.after.size() == 2, "two parts", double(outcome.after.size()));
        for (std::size_t i = 0; i < outcome.after.size(); ++i)
        {
            const auto &solid = outcome.after[i].solid;
            Check(solid.Status() == manifold::Manifold::Error::NoError, "part is a valid solid", double(i));
            Check(solid.Decompose().size() == 1, "part is in one piece", double(solid.Decompose().size()));
            const auto was = outcome.before[i].solid.BoundingBox();
            const auto now = solid.BoundingBox();
            Check(was.Contains(now) || !outcome.report.pegs.empty(), "part did not grow", double(i));
        }
        const auto &step = outcome.report.steps.at(0);
        const auto &moving = outcome.after[step.part].solid;
        const auto &fixed = outcome.after[1 - step.part].solid;
        const double gap = moving.MinGap(fixed, 1.0);
        Check(std::abs(gap - clearance) < 0.15 * clearance, "gap between the parts, mm", gap);
        Check(!step.blocked, "there is a way out", step.blockedShare);
        for (const double distance : {0.0, 0.5, 1.5, 3.0, 4.5, 8.0})
        {
            const auto d = Scale(step.direction, distance);
            const double overlap = Overlap(moving.Translate({d[0], d[1], d[2]}), fixed);
            Check(overlap < 1e-6, "no contact after sliding " + std::to_string(distance) + " mm, mm^3", overlap);
        }
    }

    const Vec3 BarSize{60, 20, 20};
    const std::array<int, 3> BarCells{60, 20, 20};
    const auto RightHalf = [](const Vec3 &p) { return p[0] > 0.0; };

    void TestOff()
    {
        const auto outcome = Run(MakeModel(BarSize, BarCells, 0, RightHalf), {});
        Check(!outcome.report.ran, "nothing ran", 0);
        for (std::size_t i = 0; i < outcome.after.size(); ++i)
        {
            Check(outcome.after[i].volume == outcome.before[i].volume &&
                      outcome.after[i].solid.NumTri() == outcome.before[i].solid.NumTri(),
                  "part unchanged", double(i));
        }
    }

    void TestGap()
    {
        for (const double clearance : {0.15, 0.2})
        {
            JointOptions options;
            options.clearance = clearance;
            const auto outcome = Run(MakeModel(BarSize, BarCells, 0, RightHalf), options);
            CheckFit(outcome, clearance);
            Check(std::abs(outcome.report.removedVolume - 400.0 * clearance) < 20.0 * clearance,
                  "removed wall area x gap, mm^3", outcome.report.removedVolume);
            const auto a = outcome.after[0].solid.BoundingBox(), b = outcome.after[1].solid.BoundingBox();
            Check((std::min)(a.min.x, b.min.x) == -30.0 && (std::max)(a.max.x, b.max.x) == 30.0,
                  "outer surface did not move", (std::max)(a.max.x, b.max.x));
        }
    }

    void TestPegs()
    {
        JointOptions options;
        options.clearance = 0.2;
        options.pegs = true;
        const auto outcome = Run(MakeModel(BarSize, BarCells, 0, RightHalf), options);
        Check(outcome.report.pegs.size() == 2, "two pegs", double(outcome.report.pegs.size()));
        Check(outcome.report.warnings.empty(), "no warnings", double(outcome.report.warnings.size()));
        CheckFit(outcome, 0.2);
        const double sideways = Overlap(outcome.after[0].solid.Translate({0, 1.0, 0}), outcome.after[1].solid);
        Check(sideways > 5.0, "the pegs stop the parts from sliding sideways, mm^3", sideways);
    }

    void TestCurved()
    {
        JointOptions options;
        options.clearance = 0.2;
        options.pegs = true;
        const auto outcome =
            Run(MakeModel({2, 2, 2}, {40, 40, 40}, 25, [](const Vec3 &p) { return p[2] > 8.0; }), options);
        Check(!outcome.report.pegs.empty(), "pegs", double(outcome.report.pegs.size()));
        CheckFit(outcome, 0.2);
    }

    void TestLocked()
    {
        // A band around a ball: the ball is one piece through the middle, so the band cannot come off.
        JointOptions options;
        options.clearance = 0.2;
        options.pegs = true;
        const auto outcome =
            Run(MakeModel({2, 2, 2}, {40, 40, 40}, 25, [](const Vec3 &p) { return std::abs(p[2]) < 4.0; }), options);
        Check(outcome.report.steps.size() == 1 && outcome.report.steps[0].blocked, "found to be locked", 1);
        Check(outcome.report.pegs.empty(), "no pegs", double(outcome.report.pegs.size()));
        Check(outcome.report.warnings.size() == 2, "warned", double(outcome.report.warnings.size()));
    }

    void TestSmall()
    {
        JointOptions options;
        options.clearance = 0.2;
        options.pegs = true;
        const auto thin = Run(MakeModel({30, 4, 4}, {60, 8, 8}, 0, RightHalf), options);
        Check(thin.report.pegs.empty() && thin.report.warnings.size() == 1, "4 mm bar: a warning, no peg",
              double(thin.report.warnings.size()));
        const auto smaller = Run(MakeModel({30, 6, 6}, {60, 12, 12}, 0, RightHalf), options);
        Check(smaller.report.pegs.size() == 1 && smaller.report.pegs[0].size < 4.0 &&
                  smaller.report.warnings.size() == 1,
              "6 mm bar: one smaller peg and a warning", double(smaller.report.pegs.size()));
    }
} // namespace

int main(int argc, char **argv)
{
    const std::map<std::string_view, void (*)()> cases{{"off", TestOff},       {"gap", TestGap},
                                                      {"pegs", TestPegs},     {"curved", TestCurved},
                                                      {"locked", TestLocked}, {"small", TestSmall}};
    for (const auto &[name, run] : cases)
    {
        if (argc < 2 || name == argv[1])
        {
            std::cout << name << '\n';
            run();
        }
    }
    return failures == 0 ? 0 : 1;
}
