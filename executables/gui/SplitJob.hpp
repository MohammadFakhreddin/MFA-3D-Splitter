#pragma once

#include "MeshLoader.hpp"

#include "split/Layout.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace mfa::split
{
    struct SplitResult;
}

// The split settings the interface exposes; everything else uses mfa::split::SplitOptions' defaults (the cli's).
struct SplitSettings
{
    int resolution = 256;       // Voxels along the longest side (16 - 512)
    double wallSmoothing = 1.5; // Voxels; 0 turns it off
    bool refine = true;         // Constrained random walk refinement of the color boundaries
    bool layFlat = false;       // Rest every part on its largest flat face on its plate
    double clearance = 0.0;     // mm between the assembled parts; 0 turns it off
    bool pegs = false;          // Square pegs and matching pockets between the parts
};

struct SplitOutcome
{
    bool success = false;
    std::string error{};
    bool relayout = false;      // A new layout of the previous split: only layout (and the file) changed

    std::string outputPath{};   // UTF-8; the written split 3MF
    MeshLoadResult model{};     // The split 3MF read back for display: one part per piece, with its color (not
                                // read again for a relayout)

    // Kept to lay the parts out again without splitting again. Only the job thread touches it while a job runs.
    std::shared_ptr<mfa::split::SplitResult> result{};
    mfa::split::Layout layout{};          // Where the parts are in the written 3MF
    std::vector<std::string> partNames{}; // Per layout entry: the part's name in the 3MF (RRGGBB_partN)

    std::string colorSource{};  // "Bambu/Orca paint" or "3MF colors"
    size_t colorCount = 0;
    size_t partCount = 0;
    size_t pegCount = 0;
    std::vector<std::string> warnings{}; // Pegs that do not fit, parts that cannot be pushed in, layout problems
    size_t inputTriangles = 0;
    double splitSeconds = 0.0;
    double loadSeconds = 0.0;
};

// Runs the cli's color split (mfa::split::RunSplit) on a background thread, then reads the result back with
// LoadViewerMesh. Nothing here touches the GPU or the webview; the app polls IsDone() and takes the outcome.
//
// The thread is detached and owns a reference to the job, so closing the window during a split is safe: the split
// cannot be cancelled, but the process exits without waiting for it.
class SplitJob
{
public:
    [[nodiscard]]
    static std::shared_ptr<SplitJob> Start(std::string inputPath, std::string outputPath, SplitSettings settings);

    // Plans a new layout for a finished split (outcome.result) and writes its 3MF again, in the same place.
    [[nodiscard]]
    static std::shared_ptr<SplitJob> StartRelayout(std::shared_ptr<mfa::split::SplitResult> result,
                                                   mfa::split::LayoutOptions options);

    [[nodiscard]]
    bool IsDone() const;

    // The latest progress line from the split ("Cutting parts...", "cutting color #C12E1F (2/4)").
    [[nodiscard]]
    std::string Stage() const;

    [[nodiscard]]
    double ElapsedSeconds() const;

    // Only valid once IsDone() returned true. Moves the outcome out.
    [[nodiscard]]
    SplitOutcome TakeOutcome();

private:
    void Run(std::string const & inputPath, std::string const & outputPath, SplitSettings const & settings);

    void RunRelayout(std::shared_ptr<mfa::split::SplitResult> result, mfa::split::LayoutOptions const & options);

    void Finish(SplitOutcome outcome);

    void SetStage(std::string stage);

    std::chrono::steady_clock::time_point _start{};
    mutable std::mutex _mutex{};
    std::string _stage{};
    SplitOutcome _outcome{};
    std::atomic<bool> _done{false};
};
