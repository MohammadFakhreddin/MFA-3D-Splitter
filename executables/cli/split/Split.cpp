#include "Split.hpp"

#include "ThreeMfWriter.hpp"

#include <chrono>

namespace mfa::split
{
    namespace
    {
        class StageTimer
        {
        public:
            StageTimer(SplitResult &result, const LogFunction &log) : mResult(result), mLog(log) {}

            void Start(const std::string &name)
            {
                mName = name;
                mStart = std::chrono::steady_clock::now();
                if (mLog)
                {
                    mLog(name + "...");
                }
            }

            void Stop()
            {
                const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - mStart;
                mResult.stageSeconds.emplace_back(mName, elapsed.count());
            }

        private:
            SplitResult &mResult;
            const LogFunction &mLog;
            std::string mName;
            std::chrono::steady_clock::time_point mStart;
        };
    } // namespace

    SplitResult RunSplit(const SplitOptions &options)
    {
        SplitResult result;
        StageTimer timer(result, options.log);
        result.output = options.output.empty()
                             ? std::filesystem::path("build") / "split" /
                                   (options.input.stem().u8string() + u8"_split.3mf")
                             : options.output;
        const auto debugDirectory = result.output.parent_path() / "debug";
        const auto writeDebug = [&](const char *fileName, const LabeledMesh &labeled)
        {
            const auto path = debugDirectory / fileName;
            WriteLabeledSurface(path, labeled);
            result.debugFiles.push_back(path);
        };

        timer.Start("Reading colors");
        auto mesh = LoadLabeledMesh(options.input, options.mergeDeltaE, result.colorInput, options.maxColors);
        result.inputTriangles = mesh.triangles.size();
        result.palette = mesh.palette;
        timer.Stop();

        timer.Start("Repairing the mesh");
        RepairMesh(mesh, options.repairOptions, result.repair);
        timer.Stop();

        if (options.debug)
        {
            writeDebug("labels_input.3mf", mesh);
        }

        if (options.refine)
        {
            timer.Start("Refining color boundaries (constrained random walks)");
            RefineLabels(mesh, options.refineOptions, result.refine);
            timer.Stop();
            if (options.debug)
            {
                writeDebug("labels_refined.3mf", mesh);
            }
        }

        timer.Start("Building the volume");
        const auto grid = BuildVolume(mesh, options.resolution, result.volume);
        timer.Stop();

        timer.Start("Cutting parts");
        auto parts = ExtractParts(mesh, grid, options.partOptions, result.parts, options.log);
        timer.Stop();

        if (options.jointOptions.IsEnabled())
        {
            timer.Start("Fitting the parts together");
            AddJoints(parts, grid, result.parts.surfaceId, PartNames(parts, result.palette), options.jointOptions,
                      result.joints, options.log);
            timer.Stop();
        }

        for (const auto &part : parts)
        {
            result.partSummaries.push_back({part.label, part.volume, part.solid.NumTri(), part.surfaceArea});
        }
        result.partSolids = std::move(parts);
        const auto stem = options.input.stem().u8string();
        result.name = std::string(stem.begin(), stem.end());
        result.projectSettings = ReadPackageFile(options.input, "Metadata/project_settings.config");

        timer.Start(options.layoutOptions.mode == LayoutMode::Plates
                        ? (options.layoutOptions.layFlat ? "Laying the parts flat on plates" : "Placing the parts on plates")
                        : "Placing the parts");
        result.layout =
            PlanLayout(result.partSolids, result.palette, ReadBedArea(result.projectSettings), options.layoutOptions);
        timer.Stop();

        timer.Start("Writing the 3MF");
        WriteSplitModel(result.output, result.partSolids, result.palette, result.name, result.projectSettings, result.layout);
        timer.Stop();
        return result;
    }

    void Relayout(SplitResult &result, const LayoutOptions &options)
    {
        auto layout = PlanLayout(result.partSolids, result.palette, ReadBedArea(result.projectSettings), options);
        WriteSplitModel(result.output, result.partSolids, result.palette, result.name, result.projectSettings, layout);
        result.layout = std::move(layout);
    }

} // namespace mfa::split
