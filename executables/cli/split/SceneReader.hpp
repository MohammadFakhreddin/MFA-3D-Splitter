#pragma once

#include "Geometry.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace mfa::split
{
    // An affine transform in the 3MF convention: points are row vectors, p' = p * linear + translation.
    // m[0..2] is the 3x3 linear part and m[3] is the translation, the same layout as Lib3MF::sTransform::m_Fields.
    struct Transform
    {
        std::array<std::array<double, 3>, 4> m{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 0}}};

        static Transform UniformScale(double scale);
        [[nodiscard]] Vec3 Apply(const Vec3 &point) const;
        // Negative when the transform mirrors, which turns every triangle inside out.
        [[nodiscard]] double Determinant() const;
    };

    // The transform that applies `first`, then `second`: p * first * second.
    // A vertex inside a component inside a build item is placed with Then(component, buildItem).
    Transform Then(const Transform &first, const Transform &second);

    // One mesh resource, stored once no matter how many times the build places it.
    struct Mesh
    {
        std::uint32_t resourceId = 0; // lib3mf UniqueResourceID (unique across model parts)
        std::string name;
        std::vector<std::array<float, 3>> positions; // local coordinates, in the file's unit
        std::vector<Triangle> triangles;
        std::vector<std::optional<Rgb>> triangleColors; // standard 3MF colors; empty optional = uncolored
    };

    // One placement of a mesh on the build plate.
    struct Instance
    {
        std::size_t meshIndex = 0;
        std::size_t buildItemIndex = 0;
        Transform localToWorldMm; // component transforms, then the build transform, then unit -> mm
        bool mirrored = false;    // Determinant() < 0: flip winding when emitting triangles
    };

    struct Scene
    {
        std::vector<Mesh> meshes;
        std::vector<Instance> instances;
        std::size_t buildItemCount = 0;
        std::size_t skippedObjectCount = 0;
    };

    // Every instance baked into one indexed mesh in world millimetres.
    struct WorldMesh
    {
        std::vector<Vec3> positions;
        std::vector<Triangle> triangles;
        std::vector<std::uint32_t> triangleInstance; // index into Scene::instances
        std::vector<std::uint32_t> triangleSource;   // triangle index inside that instance's Mesh
    };

    std::string ToUtf8(const std::filesystem::path &path);

    Scene LoadScene(const std::filesystem::path &path);
    WorldMesh FlattenToWorld(const Scene &scene);

} // namespace mfa::split
