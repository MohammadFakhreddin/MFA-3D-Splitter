#include "ThreeMfWriter.hpp"

#include "Layout.hpp"
#include "SceneReader.hpp"

#include <lib3mf_implicit.hpp>
#include <zip.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>

namespace mfa::split
{
    namespace
    {
        std::string HexDigits(Rgb color) { return ToHex(color).substr(1); }

        std::string EscapeXml(const std::string &text)
        {
            std::string out;
            for (const char c : text)
            {
                switch (c)
                {
                case '&': out += "&amp;"; break;
                case '<': out += "&lt;"; break;
                case '>': out += "&gt;"; break;
                case '"': out += "&quot;"; break;
                case '\'': out += "&apos;"; break;
                default: out += c;
                }
            }
            return out;
        }

        void AppendFloat(std::string &out, double value)
        {
            char buffer[32];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), static_cast<float>(value));
            out.append(buffer, result.ptr);
        }

        void AppendUnsigned(std::string &out, std::uint64_t value)
        {
            char buffer[24];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
            out.append(buffer, result.ptr);
        }

        // Fixed-suffix UUIDs in the style the slicers write: unique within the file, which is all they need.
        std::string Uuid(std::uint32_t id, const char *suffix)
        {
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%08x-%s", static_cast<unsigned>(id), suffix);
            return buffer;
        }

        // A file from the source package, or nullopt when the source is not a zip or lacks the file.
        std::optional<std::string> ReadFromPackage(const std::filesystem::path &package, const char *entry)
        {
            int error = 0;
            zip_t *archive = zip_open(ToUtf8(package).c_str(), ZIP_RDONLY, &error);
            if (!archive)
            {
                return std::nullopt;
            }
            std::optional<std::string> content;
            zip_stat_t stat;
            zip_stat_init(&stat);
            if (zip_stat(archive, entry, 0, &stat) == 0 && (stat.valid & ZIP_STAT_SIZE))
            {
                if (zip_file_t *file = zip_fopen(archive, entry, 0))
                {
                    std::string data(static_cast<std::size_t>(stat.size), '\0');
                    if (zip_fread(file, data.data(), stat.size) == static_cast<zip_int64_t>(stat.size))
                    {
                        content = std::move(data);
                    }
                    zip_fclose(file);
                }
            }
            zip_discard(archive);
            return content;
        }

        // The "#RRGGBB[AA]" strings of a JSON array value, e.g. "filament_colour": ["#00AE42FF", ...].
        std::vector<Rgb> JsonColorArray(const std::string &json, const std::string &key)
        {
            std::vector<Rgb> colors;
            const auto keyAt = json.find("\"" + key + "\"");
            if (keyAt == std::string::npos)
            {
                return colors;
            }
            const auto open = json.find('[', keyAt);
            const auto close = json.find(']', open);
            if (open == std::string::npos || close == std::string::npos)
            {
                return colors;
            }
            for (auto at = json.find('#', open); at != std::string::npos && at < close; at = json.find('#', at + 1))
            {
                if (at + 7 > json.size())
                {
                    break;
                }
                const auto channel = [&](std::size_t offset)
                { return static_cast<std::uint8_t>(std::stoul(json.substr(at + offset, 2), nullptr, 16)); };
                colors.push_back({channel(1), channel(3), channel(5)});
            }
            return colors;
        }

        std::size_t NearestColor(const std::vector<Rgb> &colors, Rgb color)
        {
            std::size_t best = 0;
            double bestDistance = 1e300;
            for (std::size_t index = 0; index < colors.size(); ++index)
            {
                const double dr = double(colors[index].r) - color.r, dg = double(colors[index].g) - color.g,
                             db = double(colors[index].b) - color.b;
                const double distance = dr * dr + dg * dg + db * db;
                if (distance < bestDistance)
                {
                    bestDistance = distance;
                    best = index;
                }
            }
            return best;
        }

        constexpr auto XmlHeader = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
        constexpr auto ModelOpen =
            "<model unit=\"millimeter\" xml:lang=\"en-US\" "
            "xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" "
            "xmlns:BambuStudio=\"http://schemas.bambulab.com/package/2021\" "
            "xmlns:m=\"http://schemas.microsoft.com/3dmanufacturing/material/2015/02\" "
            "xmlns:p=\"http://schemas.microsoft.com/3dmanufacturing/production/2015/06\" requiredextensions=\"p\">\n";
        constexpr auto ObjectsPath = "3D/Objects/object_1.model";
    } // namespace

    std::optional<std::string> ReadPackageFile(const std::filesystem::path &package, const char *entry)
    {
        return ReadFromPackage(package, entry);
    }

    void WriteSplitModel(const std::filesystem::path &path, const std::vector<Part> &parts,
                         const std::vector<Rgb> &palette, const std::string &name,
                         const std::optional<std::string> &projectSettings, const Layout &layout)
    {
        if (path.has_parent_path())
        {
            std::filesystem::create_directories(path.parent_path());
        }
        if (layout.placements.size() != parts.size())
        {
            throw std::runtime_error("The layout does not match the parts");
        }
        const bool plates = layout.mode == LayoutMode::Plates;

        // Filaments: the source project's when it has them, else one per palette color.
        const auto filaments = projectSettings ? JsonColorArray(*projectSettings, "filament_colour") : std::vector<Rgb>{};
        const auto filamentOf = [&](std::uint16_t label) -> std::size_t
        { return filaments.empty() ? label + 1u : NearestColor(filaments, palette[label]) + 1u; };

        // Each piece mesh is stored around its own center (as the slicers do) and placed by a transform:
        //   assembled: one center for all pieces, the assembly's, so the pieces keep their relative positions;
        //   plates: each piece turned by its placement and centered on its own bounding box.
        const auto count = static_cast<std::uint32_t>(parts.size());
        std::vector<manifold::MeshGL64> meshes;
        meshes.reserve(parts.size());
        std::vector<Vec3> centers(parts.size(), Vec3{0, 0, 0});
        Bounds all;
        for (std::size_t index = 0; index < parts.size(); ++index)
        {
            meshes.push_back(parts[index].solid.GetMeshGL64());
            const auto &mesh = meshes.back();
            const auto &placement = layout.placements[index];
            Bounds bounds;
            for (std::size_t vertex = 0; vertex < mesh.NumVert(); ++vertex)
            {
                const Vec3 point{mesh.vertProperties[vertex * mesh.numProp + 0],
                                 mesh.vertProperties[vertex * mesh.numProp + 1],
                                 mesh.vertProperties[vertex * mesh.numProp + 2]};
                bounds.Add(plates ? Sub(Apply(placement, point), placement.translation) : point);
            }
            if (!bounds.IsEmpty())
            {
                centers[index] = Scale(Add(bounds.min, bounds.max), 0.5);
                all.Add(bounds.min);
                all.Add(bounds.max);
            }
        }
        const Vec3 assemblyCenter = all.IsEmpty() ? Vec3{0, 0, 0} : Scale(Add(all.min, all.max), 0.5);
        if (!plates)
        {
            std::fill(centers.begin(), centers.end(), assemblyCenter);
        }

        // Ids: pieces 1..N and the color group N + 1 (in the objects file); the assembly N + 2 (assembled) or one
        // object per piece N + 2 .. 2N + 1 (plates) in the root file.
        const std::uint32_t colorGroupId = count + 1, firstRootId = count + 2;
        std::map<std::uint16_t, std::uint32_t> colorIndex;
        std::string colorGroup = "  <m:colorgroup id=\"" + std::to_string(colorGroupId) + "\">\n";
        for (const auto &part : parts)
        {
            if (colorIndex.emplace(part.label, static_cast<std::uint32_t>(colorIndex.size())).second)
            {
                colorGroup += "   <m:color color=\"" + ToHex(palette[part.label]) + "FF\"/>\n";
            }
        }
        colorGroup += "  </m:colorgroup>\n";
        const auto partNames = PartNames(parts, palette);

        // 3D/Objects/object_1.model: the piece meshes.
        std::string objects = std::string(XmlHeader) + ModelOpen +
                              " <metadata name=\"BambuStudio:3mfVersion\">1</metadata>\n <resources>\n" + colorGroup;
        for (std::uint32_t index = 0; index < count; ++index)
        {
            const auto &mesh = meshes[index];
            const auto &placement = layout.placements[index];
            const auto &center = centers[index];
            objects += "  <object id=\"" + std::to_string(index + 1) + "\" p:UUID=\"" +
                       Uuid((index + 1) << 16, "81cb-4c03-9d28-80fed5dfa1dc") + "\" type=\"model\" name=\"" +
                       partNames[index] + "\" pid=\"" + std::to_string(colorGroupId) + "\" pindex=\"" +
                       std::to_string(colorIndex[parts[index].label]) + "\">\n   <mesh>\n    <vertices>\n";
            for (std::size_t vertex = 0; vertex < mesh.NumVert(); ++vertex)
            {
                Vec3 point{mesh.vertProperties[vertex * mesh.numProp + 0], mesh.vertProperties[vertex * mesh.numProp + 1],
                           mesh.vertProperties[vertex * mesh.numProp + 2]};
                if (plates)
                {
                    point = Sub(Apply(placement, point), placement.translation);
                }
                objects += "     <vertex x=\"";
                AppendFloat(objects, point[0] - center[0]);
                objects += "\" y=\"";
                AppendFloat(objects, point[1] - center[1]);
                objects += "\" z=\"";
                AppendFloat(objects, point[2] - center[2]);
                objects += "\"/>\n";
            }
            objects += "    </vertices>\n    <triangles>\n";
            for (std::size_t triangle = 0; triangle < mesh.NumTri(); ++triangle)
            {
                objects += "     <triangle v1=\"";
                AppendUnsigned(objects, mesh.triVerts[triangle * 3 + 0]);
                objects += "\" v2=\"";
                AppendUnsigned(objects, mesh.triVerts[triangle * 3 + 1]);
                objects += "\" v3=\"";
                AppendUnsigned(objects, mesh.triVerts[triangle * 3 + 2]);
                objects += "\"/>\n";
            }
            objects += "    </triangles>\n   </mesh>\n  </object>\n";
        }
        objects += " </resources>\n <build/>\n</model>\n";

        // 3MF transforms list the 3 x 3 matrix column by column, then the translation.
        const auto transform = [](const std::array<double, 9> &rotation, const Vec3 &translation)
        {
            std::string text;
            for (int column = 0; column < 3; ++column)
            {
                for (int row = 0; row < 3; ++row)
                {
                    if (!text.empty())
                    {
                        text += ' ';
                    }
                    AppendFloat(text, rotation[row * 3 + column]);
                }
            }
            for (int axis = 0; axis < 3; ++axis)
            {
                text += ' ';
                AppendFloat(text, translation[axis]);
            }
            return text;
        };
        constexpr std::array<double, 9> Identity{1, 0, 0, 0, 1, 0, 0, 0, 1};
        const auto component = [&](std::uint32_t index)
        {
            return "    <component p:path=\"/" + std::string(ObjectsPath) + "\" objectid=\"" +
                   std::to_string(index + 1) + "\" p:UUID=\"" + Uuid((index + 1) << 16, "b206-40ff-9872-83e8017abed1") +
                   "\" transform=\"1 0 0 0 1 0 0 0 1 0 0 0\"/>\n";
        };
        const auto item = [&](std::uint32_t objectId, const std::string &where)
        {
            return "  <item objectid=\"" + std::to_string(objectId) + "\" p:UUID=\"" +
                   Uuid(objectId, "b1ec-4553-aec9-835e5b724bb4") + "\" transform=\"" + where + "\" printable=\"1\"/>\n";
        };
        // Where a piece goes when printed (its build item), and where it sits in the model (the assembly view):
        // the stored mesh is placed rotation * (in) + translation - center, so it goes back by the inverse turn.
        const auto printedAt = [&](std::uint32_t index)
        { return transform(Identity, Add(centers[index], plates ? layout.placements[index].translation : Vec3{0, 0, 0})); };
        const auto assembledAt = [&](std::uint32_t index)
        {
            if (!plates)
            {
                return transform(Identity, centers[index]);
            }
            const auto &rotation = layout.placements[index].rotation;
            const std::array<double, 9> inverse{rotation[0], rotation[3], rotation[6], rotation[1], rotation[4],
                                                rotation[7], rotation[2], rotation[5], rotation[8]};
            const auto &center = centers[index];
            return transform(inverse, {inverse[0] * center[0] + inverse[1] * center[1] + inverse[2] * center[2],
                                       inverse[3] * center[0] + inverse[4] * center[1] + inverse[5] * center[2],
                                       inverse[6] * center[0] + inverse[7] * center[1] + inverse[8] * center[2]});
        };

        // 3D/3dmodel.model: the assembly (or one object per piece) and the build items.
        const auto escapedName = EscapeXml(name);
        std::string root = std::string(XmlHeader) + ModelOpen +
                           " <metadata name=\"Application\">BambuStudio-02.06.00.51</metadata>\n"
                           " <metadata name=\"BambuStudio:3mfVersion\">1</metadata>\n"
                           " <metadata name=\"Title\">" + escapedName + "</metadata>\n <resources>\n";
        std::vector<std::uint32_t> rootIds;
        if (plates)
        {
            for (std::uint32_t index = 0; index < count; ++index)
            {
                rootIds.push_back(firstRootId + index);
                root += "  <object id=\"" + std::to_string(rootIds.back()) + "\" p:UUID=\"" +
                        Uuid(rootIds.back(), "61cb-4c03-9d28-80fed5dfa1dc") + "\" type=\"model\" name=\"" +
                        partNames[index] + "\">\n   <components>\n" + component(index) + "   </components>\n  </object>\n";
            }
        }
        else
        {
            rootIds.push_back(firstRootId);
            root += "  <object id=\"" + std::to_string(firstRootId) + "\" p:UUID=\"" +
                    Uuid(firstRootId, "61cb-4c03-9d28-80fed5dfa1dc") + "\" type=\"model\" name=\"" + escapedName +
                    "\">\n   <components>\n";
            for (std::uint32_t index = 0; index < count; ++index)
            {
                root += component(index);
            }
            root += "   </components>\n  </object>\n";
        }
        root += " </resources>\n <build p:UUID=\"" + Uuid(1, "22b5-4d84-8835-1976022ea369") + "\">\n";
        for (std::uint32_t index = 0; index < rootIds.size(); ++index)
        {
            root += item(rootIds[index], printedAt(index));
        }
        root += " </build>\n</model>\n";

        // Metadata/model_settings.config: the slicer's objects, their parts and filaments, the plates and the
        // assembly view.
        std::string settings = std::string(XmlHeader) + "<config>\n";
        const auto partSettings = [&](std::uint32_t index)
        {
            return "    <part id=\"" + std::to_string(index + 1) +
                   "\" subtype=\"normal_part\">\n      <metadata key=\"name\" value=\"" + partNames[index] +
                   "\"/>\n      <metadata key=\"matrix\" value=\"1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1\"/>\n"
                   "      <metadata key=\"extruder\" value=\"" +
                   std::to_string(filamentOf(parts[index].label)) + "\"/>\n    </part>\n";
        };
        if (plates)
        {
            for (std::uint32_t index = 0; index < count; ++index)
            {
                settings += "  <object id=\"" + std::to_string(rootIds[index]) +
                            "\">\n    <metadata key=\"name\" value=\"" + partNames[index] +
                            "\"/>\n    <metadata key=\"extruder\" value=\"" +
                            std::to_string(filamentOf(parts[index].label)) + "\"/>\n" + partSettings(index) +
                            "  </object>\n";
            }
        }
        else
        {
            settings += "  <object id=\"" + std::to_string(firstRootId) + "\">\n    <metadata key=\"name\" value=\"" +
                        escapedName + "\"/>\n    <metadata key=\"extruder\" value=\"1\"/>\n";
            for (std::uint32_t index = 0; index < count; ++index)
            {
                settings += partSettings(index);
            }
            settings += "  </object>\n";
        }
        const auto instance = [&](std::uint32_t objectId)
        {
            return "    <model_instance>\n      <metadata key=\"object_id\" value=\"" + std::to_string(objectId) +
                   "\"/>\n      <metadata key=\"instance_id\" value=\"0\"/>\n      <metadata key=\"identify_id\" value=\"" +
                   std::to_string(objectId * 10) + "\"/>\n    </model_instance>\n";
        };
        for (std::size_t plateIndex = 0; plateIndex < layout.plates.size(); ++plateIndex)
        {
            const auto &plate = layout.plates[plateIndex];
            std::string plateName;
            if (plates)
            {
                plateName = ToHex(palette[plate.label]);
                if (plate.colorPlates > 1)
                {
                    plateName += " (" + std::to_string(plate.colorPlate + 1) + " of " + std::to_string(plate.colorPlates) + ")";
                }
            }
            settings += "  <plate>\n    <metadata key=\"plater_id\" value=\"" + std::to_string(plateIndex + 1) +
                        "\"/>\n    <metadata key=\"plater_name\" value=\"" + plateName +
                        "\"/>\n    <metadata key=\"locked\" value=\"false\"/>\n";
            if (plates)
            {
                for (const auto part : plate.parts)
                {
                    settings += instance(rootIds[part]);
                }
            }
            else
            {
                settings += instance(firstRootId);
            }
            settings += "  </plate>\n";
        }
        settings += "  <assemble>\n";
        for (std::uint32_t index = 0; index < rootIds.size(); ++index)
        {
            settings += "   <assemble_item object_id=\"" + std::to_string(rootIds[index]) +
                        "\" instance_id=\"0\" transform=\"" + (plates ? assembledAt(index) : printedAt(index)) +
                        "\" offset=\"0 0 0\" />\n";
        }
        settings += "  </assemble>\n</config>\n";

        const std::string contentTypes =
            std::string(XmlHeader) +
            "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n"
            " <Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>\n"
            " <Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/>\n"
            " <Default Extension=\"png\" ContentType=\"image/png\"/>\n"
            " <Default Extension=\"config\" ContentType=\"text/xml\"/>\n"
            "</Types>\n";
        const auto relationship = [](const std::string &target)
        {
            return std::string(XmlHeader) +
                   "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
                   " <Relationship Target=\"" + target +
                   "\" Id=\"rel-1\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>\n"
                   "</Relationships>\n";
        };
        const std::string packageRels = relationship("/3D/3dmodel.model");
        const std::string modelRels = relationship("/" + std::string(ObjectsPath));

        // Write the package. libzip reads the buffers on close, so they live until then.
        const auto file = ToUtf8(path);
        int error = 0;
        zip_t *archive = zip_open(file.c_str(), ZIP_CREATE | ZIP_TRUNCATE, &error);
        if (!archive)
        {
            throw std::runtime_error("Could not create " + file);
        }
        const auto add = [&](const char *entry, const std::string &data)
        {
            zip_source_t *source = zip_source_buffer(archive, data.data(), data.size(), 0);
            const zip_int64_t index =
                source ? zip_file_add(archive, entry, source, ZIP_FL_OVERWRITE | ZIP_FL_ENC_UTF_8) : -1;
            // Fast deflate: the meshes are hundreds of MB of text, and the default level is several times slower
            // for a few percent smaller files.
            if (index < 0 || zip_set_file_compression(archive, static_cast<zip_uint64_t>(index), ZIP_CM_DEFLATE, 1) < 0)
            {
                if (source && index < 0)
                {
                    zip_source_free(source);
                }
                const std::string message = zip_strerror(archive);
                zip_discard(archive);
                throw std::runtime_error("Could not add " + std::string(entry) + " to " + file + ": " + message);
            }
        };
        add("[Content_Types].xml", contentTypes);
        add("_rels/.rels", packageRels);
        add("3D/3dmodel.model", root);
        add("3D/_rels/3dmodel.model.rels", modelRels);
        add(ObjectsPath, objects);
        add("Metadata/model_settings.config", settings);
        if (projectSettings)
        {
            add("Metadata/project_settings.config", *projectSettings);
        }
        if (zip_close(archive) < 0)
        {
            const std::string message = zip_strerror(archive);
            zip_discard(archive);
            throw std::runtime_error("Could not write " + file + ": " + message);
        }
    }

    void WriteLabeledSurface(const std::filesystem::path &path, const LabeledMesh &mesh)
    {
        if (path.has_parent_path())
        {
            std::filesystem::create_directories(path.parent_path());
        }
        const auto wrapper = Lib3MF::CWrapper::loadLibrary();
        const auto model = wrapper->CreateModel();
        const auto colors = model->AddColorGroup();
        std::vector<Lib3MF_uint32> colorIds;
        for (const auto &color : mesh.palette)
        {
            colorIds.push_back(colors->AddColor(wrapper->RGBAToColor(color.r, color.g, color.b, 255)));
        }

        std::vector<Lib3MF::sPosition> vertices(mesh.positions.size());
        for (std::size_t vertex = 0; vertex < vertices.size(); ++vertex)
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                vertices[vertex].m_Coordinates[axis] = static_cast<Lib3MF_single>(mesh.positions[vertex][axis]);
            }
        }
        std::vector<Lib3MF::sTriangle> triangles(mesh.triangles.size());
        std::vector<Lib3MF::sTriangleProperties> properties(mesh.triangles.size());
        const auto resourceId = colors->GetUniqueResourceID();
        for (std::size_t triangle = 0; triangle < triangles.size(); ++triangle)
        {
            const auto colorId = colorIds[mesh.labels[triangle]];
            properties[triangle].m_ResourceID = resourceId;
            for (int corner = 0; corner < 3; ++corner)
            {
                triangles[triangle].m_Indices[corner] = mesh.triangles[triangle][corner];
                properties[triangle].m_PropertyIDs[corner] = colorId;
            }
        }

        const auto object = model->AddMeshObject();
        object->SetName("labels");
        object->SetGeometry(vertices, triangles);
        object->SetObjectLevelProperty(resourceId, colorIds.empty() ? 0 : colorIds.front());
        object->SetAllTriangleProperties(properties);
        model->AddBuildItem(object.get(), wrapper->GetIdentityTransform());
        model->QueryWriter("3mf")->WriteToFile(ToUtf8(path));
    }

} // namespace mfa::split
