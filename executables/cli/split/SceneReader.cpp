#include "SceneReader.hpp"

#include <lib3mf_implicit.hpp>

#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace mfa::split
{
    Transform Transform::UniformScale(double scale)
    {
        Transform result;
        result.m[0][0] = result.m[1][1] = result.m[2][2] = scale;
        return result;
    }

    Vec3 Transform::Apply(const Vec3 &point) const
    {
        Vec3 result = m[3];
        for (int column = 0; column < 3; ++column)
        {
            for (int k = 0; k < 3; ++k)
            {
                result[column] += point[k] * m[k][column];
            }
        }
        return result;
    }

    double Transform::Determinant() const
    {
        return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
               m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    }

    Transform Then(const Transform &first, const Transform &second)
    {
        Transform result;
        for (int row = 0; row < 4; ++row)
        {
            for (int column = 0; column < 3; ++column)
            {
                double value = row == 3 ? second.m[3][column] : 0.0;
                for (int k = 0; k < 3; ++k)
                {
                    value += first.m[row][k] * second.m[k][column];
                }
                result.m[row][column] = value;
            }
        }
        return result;
    }

    std::string ToUtf8(const std::filesystem::path &path)
    {
        const auto utf8 = path.u8string();
        return {utf8.begin(), utf8.end()};
    }

    namespace
    {
        constexpr int MaxComponentDepth = 32;

        Transform FromLib3mf(const Lib3MF::sTransform &transform)
        {
            Transform result;
            for (int row = 0; row < 4; ++row)
            {
                for (int column = 0; column < 3; ++column)
                {
                    result.m[row][column] = transform.m_Fields[row][column];
                }
            }
            return result;
        }

        double UnitToMillimeters(Lib3MF::eModelUnit unit)
        {
            switch (unit)
            {
            case Lib3MF::eModelUnit::MicroMeter:
                return 0.001;
            case Lib3MF::eModelUnit::MilliMeter:
                return 1.0;
            case Lib3MF::eModelUnit::CentiMeter:
                return 10.0;
            case Lib3MF::eModelUnit::Inch:
                return 25.4;
            case Lib3MF::eModelUnit::Foot:
                return 304.8;
            case Lib3MF::eModelUnit::Meter:
                return 1000.0;
            }
            throw std::runtime_error("Unknown 3MF model unit");
        }

        // Resolves (resource, property) pairs to a display color. Many triangles share a few pairs, so cache them.
        class ColorResolver
        {
        public:
            explicit ColorResolver(Lib3MF::PModel model) : mModel(std::move(model)) {}

            std::optional<Rgb> Resolve(std::uint32_t resourceId, std::uint32_t propertyId)
            {
                const auto key = (static_cast<std::uint64_t>(resourceId) << 32) | propertyId;
                if (const auto found = mCache.find(key); found != mCache.end())
                {
                    return found->second;
                }
                const auto color = Lookup(resourceId, propertyId);
                mCache.emplace(key, color);
                return color;
            }

        private:
            std::optional<Rgb> Lookup(std::uint32_t resourceId, std::uint32_t propertyId)
            {
                try
                {
                    Lib3MF::sColor color{};
                    switch (mModel->GetPropertyTypeByID(resourceId))
                    {
                    case Lib3MF::ePropertyType::Colors:
                        color = mModel->GetColorGroupByID(resourceId)->GetColor(propertyId);
                        break;
                    case Lib3MF::ePropertyType::BaseMaterial:
                        color = mModel->GetBaseMaterialGroupByID(resourceId)->GetDisplayColor(propertyId);
                        break;
                    default:
                        // Textures, composites and multiproperties are not supported yet: treat as uncolored.
                        return std::nullopt;
                    }
                    return Rgb{color.m_Red, color.m_Green, color.m_Blue};
                }
                catch (const Lib3MF::ELib3MFException &)
                {
                    return std::nullopt; // dangling property reference
                }
            }

            Lib3MF::PModel mModel;
            std::unordered_map<std::uint64_t, std::optional<Rgb>> mCache;
        };

        // The three corners may carry different colors (a gradient). Use the majority corner, else their average.
        std::optional<Rgb> CombineCorners(const std::array<std::optional<Rgb>, 3> &corners)
        {
            if (corners[0] && (corners[0] == corners[1] || corners[0] == corners[2]))
            {
                return corners[0];
            }
            if (corners[1] && corners[1] == corners[2])
            {
                return corners[1];
            }
            int sum[3] = {0, 0, 0};
            int count = 0;
            for (const auto &corner : corners)
            {
                if (corner)
                {
                    sum[0] += corner->r;
                    sum[1] += corner->g;
                    sum[2] += corner->b;
                    ++count;
                }
            }
            if (count == 0)
            {
                return std::nullopt;
            }
            return Rgb{static_cast<std::uint8_t>(sum[0] / count), static_cast<std::uint8_t>(sum[1] / count),
                       static_cast<std::uint8_t>(sum[2] / count)};
        }

        Mesh ReadMesh(const Lib3MF::PMeshObject &meshObject, ColorResolver &colors)
        {
            Mesh mesh;
            mesh.resourceId = meshObject->GetUniqueResourceID();
            mesh.name = meshObject->GetName();

            std::vector<Lib3MF::sPosition> vertices;
            std::vector<Lib3MF::sTriangle> triangles;
            meshObject->GetVertices(vertices);
            meshObject->GetTriangleIndices(triangles);

            mesh.positions.reserve(vertices.size());
            for (const auto &vertex : vertices)
            {
                mesh.positions.push_back({vertex.m_Coordinates[0], vertex.m_Coordinates[1], vertex.m_Coordinates[2]});
            }
            mesh.triangles.reserve(triangles.size());
            for (const auto &triangle : triangles)
            {
                mesh.triangles.push_back({triangle.m_Indices[0], triangle.m_Indices[1], triangle.m_Indices[2]});
            }

            Lib3MF_uint32 objectResource = 0;
            Lib3MF_uint32 objectProperty = 0;
            const bool hasObjectProperty = meshObject->GetObjectLevelProperty(objectResource, objectProperty);

            std::vector<Lib3MF::sTriangleProperties> properties;
            meshObject->GetAllTriangleProperties(properties);
            mesh.triangleColors.resize(mesh.triangles.size());
            for (std::size_t index = 0; index < properties.size() && index < mesh.triangles.size(); ++index)
            {
                const auto &property = properties[index];
                if (property.m_ResourceID == 0)
                {
                    if (hasObjectProperty)
                    {
                        mesh.triangleColors[index] = colors.Resolve(objectResource, objectProperty);
                    }
                    continue;
                }
                mesh.triangleColors[index] = CombineCorners({colors.Resolve(property.m_ResourceID, property.m_PropertyIDs[0]),
                                                             colors.Resolve(property.m_ResourceID, property.m_PropertyIDs[1]),
                                                             colors.Resolve(property.m_ResourceID, property.m_PropertyIDs[2])});
            }
            return mesh;
        }

        class SceneBuilder
        {
        public:
            explicit SceneBuilder(Lib3MF::PModel model) : mModel(model), mColors(std::move(model)) {}

            Scene Build()
            {
                const auto unitToMm = Transform::UniformScale(UnitToMillimeters(mModel->GetUnit()));
                const auto items = mModel->GetBuildItems();
                while (items->MoveNext())
                {
                    const auto item = items->GetCurrent();
                    const auto itemTransform =
                        item->HasObjectTransform() ? FromLib3mf(item->GetObjectTransform()) : Transform{};
                    // Unit scaling goes last: translations are in file units too.
                    AddObject(item->GetObjectResource(), Then(itemTransform, unitToMm), mScene.buildItemCount, 0);
                    ++mScene.buildItemCount;
                }
                return std::move(mScene);
            }

        private:
            void AddObject(const Lib3MF::PObject &object, const Transform &objectToWorld, std::size_t buildItemIndex,
                           int depth)
            {
                if (depth > MaxComponentDepth)
                {
                    throw std::runtime_error("3MF components are nested deeper than " +
                                             std::to_string(MaxComponentDepth) +
                                             " levels (the file may contain a cycle)");
                }

                // Fetch typed objects by their *unique* ID: the id="..." in the XML is only unique within one model
                // part, and Bambu/Orca put each mesh in its own part.
                const auto id = object->GetUniqueResourceID();
                if (object->IsMeshObject())
                {
                    Instance instance;
                    instance.meshIndex = MeshIndexFor(id);
                    instance.buildItemIndex = buildItemIndex;
                    instance.localToWorldMm = objectToWorld;
                    instance.mirrored = objectToWorld.Determinant() < 0.0;
                    mScene.instances.push_back(instance);
                    return;
                }
                if (object->IsComponentsObject())
                {
                    const auto components = mModel->GetComponentsObjectByID(id);
                    const auto count = components->GetComponentCount();
                    for (Lib3MF_uint32 index = 0; index < count; ++index)
                    {
                        const auto component = components->GetComponent(index);
                        const auto componentTransform =
                            component->HasTransform() ? FromLib3mf(component->GetTransform()) : Transform{};
                        // The inner transform is applied first: p * component * (everything above it).
                        AddObject(component->GetObjectResource(), Then(componentTransform, objectToWorld),
                                  buildItemIndex, depth + 1);
                    }
                    return;
                }
                ++mScene.skippedObjectCount;
            }

            std::size_t MeshIndexFor(std::uint32_t uniqueResourceId)
            {
                if (const auto found = mMeshIndexByResourceId.find(uniqueResourceId);
                    found != mMeshIndexByResourceId.end())
                {
                    return found->second;
                }
                mScene.meshes.push_back(ReadMesh(mModel->GetMeshObjectByID(uniqueResourceId), mColors));
                const auto index = mScene.meshes.size() - 1;
                mMeshIndexByResourceId.emplace(uniqueResourceId, index);
                return index;
            }

            Lib3MF::PModel mModel;
            ColorResolver mColors;
            Scene mScene;
            std::unordered_map<std::uint32_t, std::size_t> mMeshIndexByResourceId;
        };
    } // namespace

    Scene LoadScene(const std::filesystem::path &path)
    {
        if (!std::filesystem::is_regular_file(path))
        {
            throw std::runtime_error("File not found: " + ToUtf8(path));
        }
        // The wrapper must outlive every lib3mf object created through it; locals are destroyed in reverse order.
        const auto wrapper = Lib3MF::CWrapper::loadLibrary();
        const auto model = wrapper->CreateModel();
        const auto reader = model->QueryReader("3mf");
        reader->ReadFromFile(ToUtf8(path));
        return SceneBuilder(model).Build();
    }

    WorldMesh FlattenToWorld(const Scene &scene)
    {
        std::size_t vertexCount = 0;
        std::size_t triangleCount = 0;
        for (const auto &instance : scene.instances)
        {
            vertexCount += scene.meshes[instance.meshIndex].positions.size();
            triangleCount += scene.meshes[instance.meshIndex].triangles.size();
        }
        if (vertexCount > (std::numeric_limits<std::uint32_t>::max)() ||
            triangleCount > (std::numeric_limits<std::uint32_t>::max)())
        {
            throw std::runtime_error("Scene is too large for 32-bit indices");
        }

        WorldMesh world;
        world.positions.reserve(vertexCount);
        world.triangles.reserve(triangleCount);
        world.triangleInstance.reserve(triangleCount);
        world.triangleSource.reserve(triangleCount);

        for (std::size_t instanceIndex = 0; instanceIndex < scene.instances.size(); ++instanceIndex)
        {
            const auto &instance = scene.instances[instanceIndex];
            const auto &mesh = scene.meshes[instance.meshIndex];
            const auto base = static_cast<std::uint32_t>(world.positions.size());

            for (const auto &position : mesh.positions)
            {
                world.positions.push_back(instance.localToWorldMm.Apply({position[0], position[1], position[2]}));
            }
            for (std::size_t index = 0; index < mesh.triangles.size(); ++index)
            {
                const auto &triangle = mesh.triangles[index];
                if (instance.mirrored)
                {
                    // Swapping two corners restores counter-clockwise winding (outward normals).
                    world.triangles.push_back({base + triangle[0], base + triangle[2], base + triangle[1]});
                }
                else
                {
                    world.triangles.push_back({base + triangle[0], base + triangle[1], base + triangle[2]});
                }
                world.triangleInstance.push_back(static_cast<std::uint32_t>(instanceIndex));
                world.triangleSource.push_back(static_cast<std::uint32_t>(index));
            }
        }
        return world;
    }

} // namespace mfa::split
