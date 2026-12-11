#include "Geometry.hpp"

#include <cstdio>

namespace mfa::split
{
    std::string ToHex(Rgb color)
    {
        char text[8];
        std::snprintf(text, sizeof(text), "#%02X%02X%02X", color.r, color.g, color.b);
        return text;
    }

    Bounds ComputeBounds(const std::vector<Vec3> &positions)
    {
        Bounds bounds;
        for (const auto &position : positions)
        {
            bounds.Add(position);
        }
        return bounds;
    }

} // namespace mfa::split
