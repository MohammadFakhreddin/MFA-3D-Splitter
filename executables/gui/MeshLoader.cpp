#include "MeshLoader.hpp"

#include "BedrockLog.hpp"
#include "ImportGLTF.hpp"
#include "color_slices.h"
#include "split/ColorInput.hpp"
#include "split/Split.hpp"

#include <lib3mf_implicit.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <cstdio>

namespace
{
    using Vertex = mfa::BlinnPhongPipeline::Vertex;

    //------------------------------------------------------------------------------------------------------------------

    std::string LowerExtension(std::string const & path)
    {
        auto extension = std::filesystem::path(path).extension().string();
        std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return extension;
    }

    //------------------------------------------------------------------------------------------------------------------

    struct Bounds
    {
        glm::vec3 min{std::numeric_limits<float>::max()};
        glm::vec3 max{std::numeric_limits<float>::lowest()};

        void Add(glm::vec3 const & point)
        {
            min = glm::min(min, point);
            max = glm::max(max, point);
        }

        [[nodiscard]] bool IsValid() const { return min.x <= max.x; }
    };

    // Signed volume of the tetrahedron (origin, a, b, c); summed over a closed mesh it gives the enclosed volume.
    double SignedVolume(glm::vec3 const & a, glm::vec3 const & b, glm::vec3 const & c)
    {
        glm::dvec3 const da{a};
        return glm::dot(da, glm::cross(glm::dvec3{b}, glm::dvec3{c})) / 6.0;
    }

    //------------------------------------------------------------------------------------------------------------------
    // 3MF
    //------------------------------------------------------------------------------------------------------------------

    // lib3mf transforms are 4x3 row-vector matrices: p' = p * M, rows 0..2 are the linear part, row 3 the translation.
    using Transform3MF = Lib3MF::sTransform;

    Transform3MF Identity3MF()
    {
        Transform3MF t{};
        t.m_Fields[0][0] = 1.0f;
        t.m_Fields[1][1] = 1.0f;
        t.m_Fields[2][2] = 1.0f;
        return t;
    }

    // Applies `first`, then `second`.
    Transform3MF Compose3MF(Transform3MF const & first, Transform3MF const & second)
    {
        Transform3MF r{};
        for (int row = 0; row < 4; ++row)
        {
            for (int col = 0; col < 3; ++col)
            {
                float value = row == 3 ? second.m_Fields[3][col] : 0.0f;
                for (int k = 0; k < 3; ++k)
                {
                    value += first.m_Fields[row][k] * second.m_Fields[k][col];
                }
                r.m_Fields[row][col] = value;
            }
        }
        return r;
    }

    glm::vec3 Apply3MF(Transform3MF const & t, Lib3MF::sPosition const & p)
    {
        glm::vec3 r{};
        for (int col = 0; col < 3; ++col)
        {
            r[col] = p.m_Coordinates[0] * t.m_Fields[0][col] + p.m_Coordinates[1] * t.m_Fields[1][col] +
                p.m_Coordinates[2] * t.m_Fields[2][col] + t.m_Fields[3][col];
        }
        return r;
    }

    float Determinant3MF(Transform3MF const & t)
    {
        auto const & m = t.m_Fields;
        return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
            m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    }

    float UnitToMillimeters(Lib3MF::eModelUnit const unit)
    {
        switch (unit)
        {
        case Lib3MF::eModelUnit::MicroMeter: return 0.001f;
        case Lib3MF::eModelUnit::MilliMeter: return 1.0f;
        case Lib3MF::eModelUnit::CentiMeter: return 10.0f;
        case Lib3MF::eModelUnit::Inch: return 25.4f;
        case Lib3MF::eModelUnit::Foot: return 304.8f;
        case Lib3MF::eModelUnit::Meter: return 1000.0f;
        }
        return 1.0f;
    }

    // A packed 0xRRGGBB color, or NoColor.
    constexpr uint32_t NoColor = 0xFFFFFFFFu;

    uint32_t PackColor(uint8_t r, uint8_t g, uint8_t b)
    {
        return (uint32_t{r} << 16) | (uint32_t{g} << 8) | b;
    }

    glm::vec3 UnpackColor(uint32_t const packed)
    {
        return glm::vec3{(packed >> 16) & 0xFF, (packed >> 8) & 0xFF, packed & 0xFF} / 255.0f;
    }

    std::string HexDigits(uint32_t const packed)
    {
        std::array<char, 8> buffer{};
        std::snprintf(buffer.data(), buffer.size(), "%06X", packed & 0xFFFFFFu);
        return buffer.data();
    }

    // Appends one triangle with flat shading: three vertices of its own with the face normal.
    void EmitFlatTriangle(ViewerMesh & mesh, glm::vec3 const & a, glm::vec3 const & b, glm::vec3 const & c, Bounds & bounds,
                          double & volume)
    {
        volume += SignedVolume(a, b, c);
        auto normal = glm::cross(b - a, c - a);
        auto const length = glm::length(normal);
        normal = length > 0.0f ? normal / length : glm::vec3{0.0f, 0.0f, 1.0f};
        for (auto const * p : {&a, &b, &c})
        {
            mesh.indices.emplace_back(static_cast<uint32_t>(mesh.vertices.size()));
            mesh.vertices.emplace_back(Vertex{.position = *p, .normal = normal, .albedoUV = {}});
            bounds.Add(*p);
        }
    }

    struct ThreeMfLoader
    {
        Lib3MF::PModel model{};
        ViewerMesh & mesh;
        float unitScale = 1.0f;
        std::map<std::pair<Lib3MF_uint32, Lib3MF_uint32>, uint32_t> colorCache{};
        std::set<uint32_t> usedColors{};

        // A color group entry or a base material's display color; NoColor for anything else (textures, composites).
        uint32_t ResolveColor(Lib3MF_uint32 const resourceId, Lib3MF_uint32 const propertyId)
        {
            auto const key = std::make_pair(resourceId, propertyId);
            auto const cached = colorCache.find(key);
            if (cached != colorCache.end())
            {
                return cached->second;
            }
            uint32_t packed = NoColor;
            try
            {
                Lib3MF::sColor value{};
                bool found = true;
                switch (model->GetPropertyTypeByID(resourceId))
                {
                case Lib3MF::ePropertyType::Colors:
                    value = model->GetColorGroupByID(resourceId)->GetColor(propertyId);
                    break;
                case Lib3MF::ePropertyType::BaseMaterial:
                    value = model->GetBaseMaterialGroupByID(resourceId)->GetDisplayColor(propertyId);
                    break;
                default:
                    found = false;
                    break;
                }
                if (found)
                {
                    packed = PackColor(value.m_Red, value.m_Green, value.m_Blue);
                }
            }
            catch (Lib3MF::ELib3MFException const &)
            {
                packed = NoColor; // A dangling property reference: treat the triangle as uncolored.
            }
            colorCache.emplace(key, packed);
            return packed;
        }

        // Appends one mesh object, placed by `transform`. Its triangles are grouped by color (triangle color, else the
        // object-level color): one part for a single-colored object, one part per color otherwise.
        void AddMeshObject(Lib3MF::PMeshObject const & meshObject, Transform3MF const & transform, std::string name)
        {
            std::vector<Lib3MF::sPosition> positions{};
            std::vector<Lib3MF::sTriangle> triangles{};
            meshObject->GetVertices(positions);
            meshObject->GetTriangleIndices(triangles);
            if (triangles.empty())
            {
                return;
            }

            std::vector<Lib3MF::sTriangleProperties> properties{};
            meshObject->GetAllTriangleProperties(properties);
            if (properties.size() != triangles.size())
            {
                properties.clear();
            }
            Lib3MF_uint32 objectResource = 0;
            Lib3MF_uint32 objectProperty = 0;
            auto const objectColor = meshObject->GetObjectLevelProperty(objectResource, objectProperty)
                ? ResolveColor(objectResource, objectProperty)
                : NoColor;

            // Group the triangles by color, keeping the order in which colors first appear.
            std::vector<uint32_t> colorOrder{};
            std::unordered_map<uint32_t, std::vector<uint32_t>> trianglesByColor{};
            for (uint32_t t = 0; t < triangles.size(); ++t)
            {
                auto color = objectColor;
                if (properties.empty() == false && properties[t].m_ResourceID != 0)
                {
                    auto const triangleColor = ResolveColor(properties[t].m_ResourceID, properties[t].m_PropertyIDs[0]);
                    color = triangleColor != NoColor ? triangleColor : objectColor;
                }
                auto & group = trianglesByColor[color];
                if (group.empty())
                {
                    colorOrder.emplace_back(color);
                }
                group.emplace_back(t);
            }

            // A mirroring transform flips the winding; flip it back so face normals point outwards.
            bool const mirrored = Determinant3MF(transform) < 0.0f;
            std::vector<glm::vec3> world(positions.size());
            for (size_t i = 0; i < positions.size(); ++i)
            {
                world[i] = Apply3MF(transform, positions[i]) * unitScale;
            }

            auto const baseName = name.empty() ? "Object " + std::to_string(mesh.parts.size() + 1) : std::move(name);
            bool const split = colorOrder.size() > 1;
            double objectVolume = 0.0;
            for (auto const color : colorOrder)
            {
                ViewerMesh::Part part{};
                part.name = split && color != NoColor ? baseName + " " + HexDigits(color) : baseName;
                part.firstIndex = static_cast<uint32_t>(mesh.indices.size());
                part.hasColor = color != NoColor;
                part.color = part.hasColor ? UnpackColor(color) : glm::vec3{1.0f};
                if (part.hasColor)
                {
                    usedColors.insert(color);
                }

                Bounds bounds{};
                double volume = 0.0;
                for (auto const t : trianglesByColor[color])
                {
                    auto i0 = triangles[t].m_Indices[0];
                    auto i1 = triangles[t].m_Indices[1];
                    auto i2 = triangles[t].m_Indices[2];
                    if (mirrored)
                    {
                        std::swap(i1, i2);
                    }
                    if (i0 >= world.size() || i1 >= world.size() || i2 >= world.size())
                    {
                        continue;
                    }
                    EmitFlatTriangle(mesh, world[i0], world[i1], world[i2], bounds, volume);
                }

                part.indexCount = static_cast<uint32_t>(mesh.indices.size()) - part.firstIndex;
                if (part.indexCount == 0)
                {
                    continue;
                }
                part.boundsMin = bounds.min;
                part.boundsMax = bounds.max;
                // One color of an object is an open piece of its surface, so only whole objects have a volume.
                part.hasVolume = split == false;
                part.volume = std::abs(volume);
                objectVolume += volume;
                mesh.triangleCount += part.indexCount / 3;
                mesh.parts.emplace_back(std::move(part));
            }
            mesh.volume += std::abs(objectVolume);
            mesh.sourceVertexCount += positions.size();
        }

        void AddObject(Lib3MF::PObject const & object, Transform3MF const & transform, int depth)
        {
            if (depth > 32)
            {
                MFA_LOG_WARN("3MF component nesting is too deep; skipping");
                return;
            }
            auto const id = object->GetUniqueResourceID();
            if (object->IsMeshObject())
            {
                AddMeshObject(model->GetMeshObjectByID(id), transform, object->GetName());
            }
            else if (object->IsComponentsObject())
            {
                auto const components = model->GetComponentsObjectByID(id);
                auto const count = components->GetComponentCount();
                for (Lib3MF_uint32 i = 0; i < count; ++i)
                {
                    auto const component = components->GetComponent(i);
                    auto const local = component->HasTransform() ? component->GetTransform() : Identity3MF();
                    AddObject(component->GetObjectResource(), Compose3MF(local, transform), depth + 1);
                }
            }
        }
    };

    // 3MF is Z-up. Swapping Y and Z gives the viewer's Y-up world, and as a reflection it also converts the
    // right-handed file coordinates to the engine's left-handed convention, so the model is not mirrored.
    glm::mat4 const ThreeMfToViewer{
        glm::vec4{1.0f, 0.0f, 0.0f, 0.0f},
        glm::vec4{0.0f, 0.0f, 1.0f, 0.0f},
        glm::vec4{0.0f, 1.0f, 0.0f, 0.0f},
        glm::vec4{0.0f, 0.0f, 0.0f, 1.0f},
    };

    // A Bambu Studio / Orca Slicer project with painted colors, read by the color split's own reader
    // (mfa::split::LoadLabeledMesh) so the viewer shows exactly the colors the split will use, merged the same way.
    // One part per color. Returns nullopt for files that are not painted, which then load per object.
    std::optional<MeshLoadResult> LoadPainted3MF(std::string const & path)
    {
        if (has_bambu_project_settings(path.c_str()) == false)
        {
            return std::nullopt;
        }

        mfa::split::ColorInputReport report{};
        auto const labeled =
            mfa::split::LoadLabeledMesh(std::filesystem::u8path(path), mfa::split::SplitOptions{}.mergeDeltaE, report);
        bool const painted = report.source == "Bambu/Orca paint" &&
            (report.paintTreeTriangles > 0 || labeled.palette.size() > 1);
        if (painted == false)
        {
            return std::nullopt; // A slicer project without paint: its objects are more useful than one flat color.
        }

        MeshLoadResult result{};
        auto & mesh = result.mesh;
        mesh.format = "3MF (painted)";
        mesh.units = "mm";
        mesh.colorSource = report.source;
        mesh.colorCount = labeled.palette.size();
        mesh.sourceVertexCount = labeled.positions.size();
        mesh.toViewerSpace = ThreeMfToViewer;

        std::vector<std::vector<uint32_t>> trianglesByLabel(labeled.palette.size());
        for (uint32_t t = 0; t < labeled.triangles.size(); ++t)
        {
            trianglesByLabel[labeled.labels[t]].emplace_back(t);
        }

        auto const position = [&labeled](uint32_t const index) -> glm::vec3
        {
            auto const & p = labeled.positions[index];
            return glm::vec3{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])};
        };
        double totalVolume = 0.0;
        mesh.vertices.reserve(labeled.triangles.size() * 3);
        mesh.indices.reserve(labeled.triangles.size() * 3);
        for (size_t label = 0; label < labeled.palette.size(); ++label)
        {
            auto const & rgb = labeled.palette[label];
            auto const packed = PackColor(rgb.r, rgb.g, rgb.b);
            ViewerMesh::Part part{};
            part.name = "Paint " + HexDigits(packed);
            part.firstIndex = static_cast<uint32_t>(mesh.indices.size());
            part.hasColor = true;
            part.color = UnpackColor(packed);
            part.hasVolume = false;

            Bounds bounds{};
            double volume = 0.0;
            for (auto const t : trianglesByLabel[label])
            {
                auto const & triangle = labeled.triangles[t];
                EmitFlatTriangle(mesh, position(triangle[0]), position(triangle[1]), position(triangle[2]), bounds, volume);
            }
            part.indexCount = static_cast<uint32_t>(mesh.indices.size()) - part.firstIndex;
            if (part.indexCount == 0)
            {
                continue;
            }
            part.boundsMin = bounds.min;
            part.boundsMax = bounds.max;
            totalVolume += volume;
            mesh.triangleCount += part.indexCount / 3;
            mesh.parts.emplace_back(std::move(part));
        }
        // The color regions together are the closed surface, so their signed volumes add up to the model's.
        mesh.volume = std::abs(totalVolume);

        result.success = mesh.parts.empty() == false;
        if (result.success == false)
        {
            result.error = "The painted 3MF file has no triangles.";
        }
        return result;
    }

    MeshLoadResult Load3MF(std::string const & path)
    {
        MeshLoadResult result{};
        auto & mesh = result.mesh;
        mesh.format = "3MF";
        mesh.units = "mm";

        auto const wrapper = Lib3MF::CWrapper::loadLibrary();
        auto const model = wrapper->CreateModel();
        auto const reader = model->QueryReader("3mf");
        reader->SetStrictModeActive(false);
        reader->ReadFromFile(path);

        ThreeMfLoader loader{.model = model, .mesh = mesh, .unitScale = UnitToMillimeters(model->GetUnit())};

        auto const buildItems = model->GetBuildItems();
        while (buildItems->MoveNext())
        {
            auto const item = buildItems->GetCurrent();
            auto const transform = item->HasObjectTransform() ? item->GetObjectTransform() : Identity3MF();
            loader.AddObject(item->GetObjectResource(), transform, 0);
        }
        mesh.colorCount = loader.usedColors.size();
        mesh.colorSource = mesh.colorCount > 0 ? "3MF colors" : "";
        mesh.toViewerSpace = ThreeMfToViewer;

        result.success = mesh.parts.empty() == false;
        if (result.success == false)
        {
            result.error = "The 3MF file has no printable mesh in its build.";
        }
        return result;
    }

    //------------------------------------------------------------------------------------------------------------------
    // glTF / GLB
    //------------------------------------------------------------------------------------------------------------------

    void FlattenWithFaceNormals(std::vector<Vertex> & vertices, std::vector<uint32_t> & indices)
    {
        std::vector<Vertex> flat{};
        flat.reserve(indices.size());
        for (size_t i = 0; i + 2 < indices.size(); i += 3)
        {
            auto a = vertices[indices[i]];
            auto b = vertices[indices[i + 1]];
            auto c = vertices[indices[i + 2]];
            auto normal = glm::cross(b.position - a.position, c.position - a.position);
            auto const length = glm::length(normal);
            normal = length > 0.0f ? normal / length : glm::vec3{0.0f, 1.0f, 0.0f};
            a.normal = normal;
            b.normal = normal;
            c.normal = normal;
            flat.insert(flat.end(), {a, b, c});
        }
        vertices = std::move(flat);
        indices.resize(vertices.size());
        for (uint32_t i = 0; i < indices.size(); ++i)
        {
            indices[i] = i;
        }
    }

    MeshLoadResult LoadGLTF(std::string const & path, std::string const & extension)
    {
        MeshLoadResult result{};
        auto & mesh = result.mesh;
        mesh.format = extension == ".glb" ? "GLB" : "glTF";
        mesh.units = "file units";

        auto const gltfModel = mfa::Importer::GLTF_Model(path);
        if (gltfModel == nullptr || gltfModel->mesh == nullptr)
        {
            result.error = "Could not read the glTF file (see the log for details).";
            return result;
        }

        auto & gltfMesh = *gltfModel->mesh;
        if (gltfMesh.IsOptimized() == false)
        {
            gltfMesh.Optimize();
        }

        auto const vertexCount = gltfMesh.GetVertexCount();
        auto const indexCount = gltfMesh.GetIndexCount();
        if (vertexCount == 0 || indexCount < 3)
        {
            result.error = "The glTF file has no triangles.";
            return result;
        }

        auto const * vertices = gltfMesh.GetVertexData()->As<mfa::AS::GLTF::Vertex>();
        auto const * indices = gltfMesh.GetIndexData()->As<mfa::AS::GLTF::Index>();

        Bounds bounds{};
        bool hasNormals = false;
        mesh.vertices.reserve(vertexCount);
        for (uint32_t i = 0; i < vertexCount; ++i)
        {
            mesh.vertices.emplace_back(Vertex{
                .position = vertices[i].position, .normal = vertices[i].normal, .albedoUV = vertices[i].baseColorUV});
            bounds.Add(vertices[i].position);
            hasNormals = hasNormals || glm::dot(vertices[i].normal, vertices[i].normal) > 0.0f;
        }
        mesh.indices.reserve(indexCount);
        for (uint32_t i = 0; i + 2 < indexCount; i += 3)
        {
            if (indices[i] < vertexCount && indices[i + 1] < vertexCount && indices[i + 2] < vertexCount)
            {
                mesh.indices.insert(mesh.indices.end(), {indices[i], indices[i + 1], indices[i + 2]});
            }
        }
        double volume = 0.0;
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
        {
            volume += SignedVolume(
                mesh.vertices[mesh.indices[i]].position, mesh.vertices[mesh.indices[i + 1]].position,
                mesh.vertices[mesh.indices[i + 2]].position);
        }
        if (hasNormals == false)
        {
            // The glTF spec requires flat normals when a primitive has none: give every triangle its own vertices.
            FlattenWithFaceNormals(mesh.vertices, mesh.indices);
        }

        mesh.parts.emplace_back(ViewerMesh::Part{
            .name = std::filesystem::path(path).stem().string(),
            .firstIndex = 0,
            .indexCount = static_cast<uint32_t>(mesh.indices.size()),
            .boundsMin = bounds.min,
            .boundsMax = bounds.max,
            .volume = std::abs(volume),
        });
        mesh.volume = std::abs(volume);
        mesh.sourceVertexCount = vertexCount;
        mesh.triangleCount = mesh.indices.size() / 3;

        // glTF is right-handed and Y-up; mirroring Z converts it to the engine's left-handed convention.
        mesh.toViewerSpace = glm::mat4{
            glm::vec4{1.0f, 0.0f, 0.0f, 0.0f},
            glm::vec4{0.0f, 1.0f, 0.0f, 0.0f},
            glm::vec4{0.0f, 0.0f, -1.0f, 0.0f},
            glm::vec4{0.0f, 0.0f, 0.0f, 1.0f},
        };

        result.success = true;
        return result;
    }
} // namespace

//======================================================================================================================

bool IsSupportedMeshFile(std::string const & path)
{
    auto const extension = LowerExtension(path);
    return extension == ".3mf" || extension == ".gltf" || extension == ".glb";
}

//======================================================================================================================

MeshLoadResult LoadViewerMesh(std::string const & path)
{
    MeshLoadResult result{};
    if (std::filesystem::exists(std::filesystem::u8path(path)) == false)
    {
        result.error = "File not found: " + path;
        return result;
    }

    auto const extension = LowerExtension(path);
    try
    {
        if (extension == ".3mf")
        {
            auto painted = LoadPainted3MF(path);
            result = painted.has_value() ? std::move(*painted) : Load3MF(path);
        }
        else if (extension == ".gltf" || extension == ".glb")
        {
            result = LoadGLTF(path, extension);
        }
        else
        {
            result.error = "Unsupported file type '" + extension + "'. Use .3mf, .gltf or .glb.";
            return result;
        }
    }
    catch (Lib3MF::ELib3MFException const & e)
    {
        result = MeshLoadResult{};
        result.error = std::string("3MF error: ") + e.what();
        return result;
    }
    catch (std::exception const & e)
    {
        result = MeshLoadResult{};
        result.error = std::string("Failed to load: ") + e.what();
        return result;
    }

    if (result.success)
    {
        Bounds bounds{};
        for (auto const & part : result.mesh.parts)
        {
            bounds.Add(part.boundsMin);
            bounds.Add(part.boundsMax);
        }
        result.mesh.boundsMin = bounds.min;
        result.mesh.boundsMax = bounds.max;
    }
    return result;
}

//======================================================================================================================
