#pragma once

#include "BlinnPhongPipeline.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

// CPU-side mesh ready for BlinnPhongPipeline: one shared vertex/index buffer, split into parts.
// A part is one 3MF object instance (or one color of it, when its triangles have different colors), one painted color
// region of a Bambu/Orca project, or a whole glTF file. Each part is drawn as its own instance.
struct ViewerMesh
{
    struct Part
    {
        std::string name{};
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
        glm::vec3 boundsMin{};      // In the file's units (mm for 3MF)
        glm::vec3 boundsMax{};
        double volume = 0.0;        // Enclosed volume in file units cubed; only meaningful for closed meshes
        bool hasVolume = true;      // False for a color region, which is an open piece of a surface
        bool hasColor = false;      // The file gives this part a color (3MF object-level color or base material)
        glm::vec3 color{1.0f};      // Linear 0..1 sRGB values, valid when hasColor
    };

    std::vector<mfa::BlinnPhongPipeline::Vertex> vertices{};
    std::vector<uint32_t> indices{};
    std::vector<Part> parts{};

    glm::vec3 boundsMin{};
    glm::vec3 boundsMax{};

    // Maps file coordinates to the viewer's Y-up world (3MF is Z-up, glTF is Y-up).
    glm::mat4 toViewerSpace{1.0f};

    std::string format{};           // "3MF", "glTF", "GLB"
    std::string units{};            // "mm" for 3MF (converted), "file units" for glTF
    std::string colorSource{};      // "Bambu/Orca paint", "3MF colors" or "" when the file has no colors
    size_t colorCount = 0;          // Distinct colors shown
    double volume = 0.0;            // Enclosed volume of the whole model, file units cubed
    uint64_t sourceVertexCount = 0;   // Unique vertices in the file (before flat-shading splits them)
    uint64_t triangleCount = 0;
};

struct MeshLoadResult
{
    bool success = false;
    std::string error{};
    ViewerMesh mesh{};
};

// Loads .3mf, .gltf or .glb. Never throws; failures are reported in MeshLoadResult::error.
[[nodiscard]]
MeshLoadResult LoadViewerMesh(std::string const & path);

[[nodiscard]]
bool IsSupportedMeshFile(std::string const & path);
