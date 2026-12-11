#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace mfa::split
{
    using Vec3 = std::array<double, 3>;
    using Triangle = std::array<std::uint32_t, 3>;

    inline Vec3 Add(const Vec3 &a, const Vec3 &b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
    inline Vec3 Sub(const Vec3 &a, const Vec3 &b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
    inline Vec3 Scale(const Vec3 &a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
    inline double Dot(const Vec3 &a, const Vec3 &b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
    inline Vec3 Cross(const Vec3 &a, const Vec3 &b)
    {
        return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    }
    inline double Length(const Vec3 &a) { return std::sqrt(Dot(a, a)); }

    struct Rgb
    {
        std::uint8_t r = 0;
        std::uint8_t g = 0;
        std::uint8_t b = 0;

        bool operator==(const Rgb &) const = default;
    };

    // "#RRGGBB"
    std::string ToHex(Rgb color);

    // A triangle mesh in world millimetres where every triangle carries a color label (an index into palette).
    struct LabeledMesh
    {
        std::vector<Vec3> positions;
        std::vector<Triangle> triangles;
        std::vector<std::uint16_t> labels; // one per triangle
        std::vector<Rgb> palette;
    };

    struct Bounds
    {
        Vec3 min{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                 std::numeric_limits<double>::infinity()};
        Vec3 max{-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                 -std::numeric_limits<double>::infinity()};

        void Add(const Vec3 &point)
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                min[axis] = point[axis] < min[axis] ? point[axis] : min[axis];
                max[axis] = point[axis] > max[axis] ? point[axis] : max[axis];
            }
        }
        [[nodiscard]] bool IsEmpty() const { return min[0] > max[0]; }
        [[nodiscard]] Vec3 Size() const { return Sub(max, min); }
    };

    Bounds ComputeBounds(const std::vector<Vec3> &positions);

    // Twice the area vector (unnormalized normal) of a triangle.
    inline Vec3 AreaVector(const std::vector<Vec3> &positions, const Triangle &triangle)
    {
        const auto &a = positions[triangle[0]];
        return Cross(Sub(positions[triangle[1]], a), Sub(positions[triangle[2]], a));
    }

    inline double TriangleArea(const std::vector<Vec3> &positions, const Triangle &triangle)
    {
        return 0.5 * Length(AreaVector(positions, triangle));
    }

} // namespace mfa::split
