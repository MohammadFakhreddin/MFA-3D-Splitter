#include "SplitJob.hpp"

#include "split/SceneReader.hpp"
#include "split/Split.hpp"

#include <exception>
#include <filesystem>
#include <thread>

//======================================================================================================================

std::shared_ptr<SplitJob> SplitJob::Start(std::string inputPath, std::string outputPath, SplitSettings settings)
{
    auto job = std::make_shared<SplitJob>();
    job->_start = std::chrono::steady_clock::now();
    job->SetStage("Starting the split...");
    std::thread(
        [job, inputPath = std::move(inputPath), outputPath = std::move(outputPath), settings]() -> void
        {
            job->Run(inputPath, outputPath, settings);
        })
        .detach();
    return job;
}

//======================================================================================================================

std::shared_ptr<SplitJob> SplitJob::StartRelayout(std::shared_ptr<mfa::split::SplitResult> result,
                                                  mfa::split::LayoutOptions options)
{
    auto job = std::make_shared<SplitJob>();
    job->_start = std::chrono::steady_clock::now();
    job->SetStage(options.layFlat ? "Laying the parts flat..." : "Placing the parts...");
    std::thread([job, result = std::move(result), options]() -> void { job->RunRelayout(result, options); }).detach();
    return job;
}

//======================================================================================================================

bool SplitJob::IsDone() const
{
    return _done.load(std::memory_order_acquire);
}

//======================================================================================================================

std::string SplitJob::Stage() const
{
    std::lock_guard lock{_mutex};
    return _stage;
}

//======================================================================================================================

double SplitJob::ElapsedSeconds() const
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - _start).count();
}

//======================================================================================================================

SplitOutcome SplitJob::TakeOutcome()
{
    std::lock_guard lock{_mutex};
    return std::move(_outcome);
}

//======================================================================================================================

void SplitJob::SetStage(std::string stage)
{
    std::lock_guard lock{_mutex};
    _stage = std::move(stage);
}

//======================================================================================================================

void SplitJob::Run(std::string const & inputPath, std::string const & outputPath, SplitSettings const & settings)
{
    SplitOutcome outcome{};
    try
    {
        mfa::split::SplitOptions options{};
        options.input = std::filesystem::u8path(inputPath);
        options.output = std::filesystem::u8path(outputPath);
        options.resolution = settings.resolution;
        options.refine = settings.refine;
        options.partOptions.wallSmoothing = settings.wallSmoothing;
        options.layoutOptions.layFlat = settings.layFlat;
        options.jointOptions.clearance = settings.clearance;
        options.jointOptions.pegs = settings.pegs;
        // Called on this thread; the UI thread reads the latest line through Stage().
        options.log = [this](std::string const & message) -> void { SetStage(message); };

        auto const result = std::make_shared<mfa::split::SplitResult>(mfa::split::RunSplit(options));

        outcome.outputPath = mfa::split::ToUtf8(result->output);
        outcome.colorSource = result->colorInput.source;
        outcome.colorCount = result->palette.size();
        outcome.partCount = result->partSummaries.size();
        outcome.inputTriangles = result->inputTriangles;
        outcome.pegCount = result->joints.pegs.size();
        outcome.warnings = result->joints.warnings;
        outcome.warnings.insert(outcome.warnings.end(), result->layout.warnings.begin(), result->layout.warnings.end());
        outcome.result = result;
        outcome.layout = result->layout;
        outcome.partNames = mfa::split::PartNames(result->partSolids, result->palette);
        for (auto const & [stage, seconds] : result->stageSeconds)
        {
            outcome.splitSeconds += seconds;
        }

        SetStage("Reading the split model...");
        auto const loadStart = std::chrono::steady_clock::now();
        outcome.model = LoadViewerMesh(outcome.outputPath);
        outcome.loadSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - loadStart).count();
        outcome.success = outcome.model.success;
        if (outcome.success == false)
        {
            outcome.error = "The split finished but its 3MF could not be read: " + outcome.model.error;
        }
    }
    catch (std::exception const & e)
    {
        outcome.success = false;
        outcome.error = std::string("Split failed: ") + e.what();
    }
    catch (...)
    {
        outcome.success = false;
        outcome.error = "Split failed with an unknown error.";
    }

    Finish(std::move(outcome));
}

//======================================================================================================================

void SplitJob::RunRelayout(std::shared_ptr<mfa::split::SplitResult> result, mfa::split::LayoutOptions const & options)
{
    SplitOutcome outcome{};
    outcome.relayout = true;
    outcome.result = result; // kept even when this layout fails
    try
    {
        auto const start = std::chrono::steady_clock::now();
        mfa::split::Relayout(*result, options);
        outcome.success = true;
        outcome.outputPath = mfa::split::ToUtf8(result->output);
        outcome.layout = result->layout;
        outcome.partNames = mfa::split::PartNames(result->partSolids, result->palette);
        outcome.colorCount = result->palette.size();
        outcome.partCount = result->partSummaries.size();
        outcome.splitSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }
    catch (std::exception const & e)
    {
        outcome.success = false;
        outcome.error = std::string("Layout failed: ") + e.what();
    }
    catch (...)
    {
        outcome.success = false;
        outcome.error = "Layout failed with an unknown error.";
    }
    Finish(std::move(outcome));
}

//======================================================================================================================

void SplitJob::Finish(SplitOutcome outcome)
{
    {
        std::lock_guard lock{_mutex};
        _outcome = std::move(outcome);
    }
    _done.store(true, std::memory_order_release);
}

//======================================================================================================================
