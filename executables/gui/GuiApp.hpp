#pragma once

#include "BlinnPhongPipeline.hpp"
#include "BufferTracker.hpp"
#include "MeshLoader.hpp"
#include "RenderTypes.hpp"
#include "SplitJob.hpp"
#include "Time.hpp"
#include "WebViewContainer.hpp"
#include "camera/ArcballCamera.hpp"
#include "render_pass/DisplayRenderPass.hpp"
#include "render_resource/DepthRenderResource.hpp"
#include "render_resource/MSAA_RenderResource.hpp"
#include "render_resource/SwapChainRenderResource.hpp"
#include "renderer/BorderRenderer.hpp"
#include "renderer/SolidFillRenderer.hpp"
#include "renderer/TextOverlayPipeline.hpp"

#include <SDL_events.h>

#include <chrono>
#include <future>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

// ArcballCamera with a way to place it explicitly (UpdateRotation is protected in the engine class).
class ViewerCamera : public mfa::ArcballCamera
{
public:
    using ArcballCamera::ArcballCamera;

    // Looks at `target` from `direction` (pointing from the target to the camera) at `distance`.
    void Frame(glm::vec3 const & target, glm::vec3 const & direction, float distance);

    // Unit vector from the target to the camera.
    [[nodiscard]]
    glm::vec3 ViewDirection();
};

// Mesh inspector: a Blinn-Phong 3D view with an HTML/CSS interface drawn by the engine webview on top.
// It can also run the color split (the cli's mfa::split::RunSplit) and inspect the resulting parts one by one.
class GuiApp
{
public:
    // scriptFile: optional test script (see RunScriptStep); empty for normal use.
    explicit GuiApp(std::string initialFile = {}, std::string const & scriptFile = {});

    ~GuiApp();

    void Run();

private:

    // The loaded mesh on the GPU.
    struct SceneGpu
    {
        std::shared_ptr<mfa::RT::BufferGroup> vertexBuffer{};
        std::shared_ptr<mfa::RT::BufferGroup> indexBuffer{};
        std::shared_ptr<mfa::RT::BufferGroup> instanceBuffer{};
        std::shared_ptr<mfa::RT::BufferGroup> materialBuffer{};
        mfa::RT::DescriptorSetGroup materialDescriptorSet{};
    };

    // What the File and Geometry sections show about the current model.
    struct ModelInfo
    {
        std::string path{};             // UTF-8
        std::string format{};
        std::string units{};            // "mm" or "file units"
        uint64_t sourceVertexCount = 0;
        uint64_t triangleCount = 0;
        glm::vec3 boundsMin{};
        glm::vec3 boundsMax{};
        double volume = 0.0;
        std::string colorSource{};      // "Bambu/Orca paint", "3MF colors" or empty
        size_t colorCount = 0;
        double loadSeconds = 0.0;
        bool isSplitResult = false;     // Produced by the split in this session
    };

    struct PartView
    {
        ViewerMesh::Part part{};
        glm::vec3 color{};              // From the file, or the fallback palette
        bool visible = true;
    };

    struct SplitSummary
    {
        bool valid = false;
        std::string outputPath{};       // UTF-8, in the temp folder until saved
        std::string sourcePath{};       // UTF-8, the file that was split
        std::string colorSource{};
        size_t colorCount = 0;
        size_t partCount = 0;
        size_t pegCount = 0;
        std::vector<std::string> warnings{};
        double seconds = 0.0;
    };

    void Update(float deltaTime);

    void Render(mfa::RT::CommandRecordState & recordState);

    void Resize();

    void ReloadUI();

    void HandleEvent(SDL_Event const & event);

    void HandleKey(SDL_Keycode key);

    void PrepareWebView();

    void AddFont(char const * name, char const * relativePath);

    void PrepareScenePipeline();

    void BindUI();

    // Model loading -----------------------------------------------------------------------------------------------

    void OpenFileDialog();

    // Starts loading on a background thread; PollLoad shows the result when it is ready.
    void LoadFile(std::string const & path);

    void PollLoad();

    void ShowModel(ViewerMesh const & mesh, ModelInfo info);

    void UploadScene(ViewerMesh const & mesh);

    // Part colors, their dimmed copies, then the plate colors (see RebuildInstances); again when the plates change.
    void UploadMaterials();

    // Per-part placement (explode, isolate) and material (dim the unselected parts) into a new instance buffer.
    void RebuildInstances();

    // Split ---------------------------------------------------------------------------------------------------------

    void StartSplit();

    void PollSplit();

    void SaveSplitAs();

    [[nodiscard]]
    bool IsSplitRunning() const;

    [[nodiscard]]
    bool IsLoading() const;

    // A load or a split is running: no other file can be opened or split meanwhile.
    [[nodiscard]]
    bool IsBusy() const;

    // Part inspection -----------------------------------------------------------------------------------------------

    void SelectPart(int index);

    void StepSelection(int step);

    void TogglePartVisibility(int index);

    void ToggleIsolate();

    void ShowAllParts();

    void SetExplodeStep(int step);

    // Plates ------------------------------------------------------------------------------------------------------
    enum class ViewMode
    {
        Assembled, // the parts where they are in the model
        Plates,    // the parts where the split 3MF prints them, on their plates
    };

    // Takes the split's layout: where every shown part is in the model and on its plate. fileHasLayout: the shown
    // geometry was read from a file written with this layout (a fresh split), not with an earlier one (a relayout).
    void ApplyLayout(mfa::split::Layout layout, std::vector<std::string> const & partNames, bool fileHasLayout);
    // The shown model is a split laid out on plates (so the Plates view exists).
    [[nodiscard]]
    bool HasPlates() const;
    // The plates are drawn: plates view, no part isolated.
    [[nodiscard]]
    bool ShowsPlates() const;
    void SetViewMode(ViewMode mode);
    // Turns "Lay flat" on or off; a shown split is laid out again (in the background) and its 3MF rewritten.
    void ToggleLayFlat();
    // Loaded part coordinates -> the current view's (model or plate) coordinates.
    [[nodiscard]]
    glm::mat4 PartMatrix(size_t index) const;

    // Interface -------------------------------------------------------------------------------------------------

    // Writes the whole interface from the app state. Cheap when nothing changed: unchanged text, classes and
    // attributes do not rebuild the document.
    void RefreshUI();

    void SetStatus(std::string const & text, char const * kind);

    void SetClass(char const * id, char const * className, bool enabled);

    // Frames the whole model (or the isolated part). keepDirection keeps the current orbit angle.
    void FrameView(bool keepDirection);

    void ResetView();

    // Keeps GPU resources alive until no frame in flight can still use them.
    template<typename T>
    static void ReleaseLater(std::shared_ptr<T> resource);

    [[nodiscard]]
    litehtml::position WindowClip() const;

    // Screenshot (F12, or the script's "shot") ---------------------------------------------------------------------

    void RequestScreenshot(std::string path);

    // Records the copy of the presented image into a host buffer; called after the display pass.
    void RecordScreenshotCopy(mfa::RT::CommandRecordState & recordState);

    // Waits for the copy and writes the PNG; called after present.
    void WriteScreenshot();

    // Test script --------------------------------------------------------------------------------------------------

    // Runs script commands, one per frame, through the same paths as the user: "click <element id>" moves the mouse
    // to the element's center and clicks it, "key <right|left|i|h|esc|f5>", "open <path>", "wait <frames>",
    // "waitsplit", "shot <png path>", "dump" (logs the inspection state), "quit". Lines starting with # are ignored.
    void RunScriptStep();

    void ClickElement(std::string const & id);

    void LogState() const;

    std::string _initialFile{};

    std::unique_ptr<mfa::Time> _time{};
    std::shared_ptr<mfa::SwapChainRenderResource> _swapChainResource{};
    std::shared_ptr<mfa::DepthRenderResource> _depthResource{};
    std::shared_ptr<mfa::MSSAA_RenderResource> _msaaResource{};
    std::shared_ptr<mfa::DisplayRenderPass> _displayRenderPass{};
    std::shared_ptr<mfa::RT::SamplerGroup> _sampler{};

    // Webview
    std::shared_ptr<mfa::TextOverlayPipeline> _fontPipeline{};
    std::unordered_map<std::string, std::shared_ptr<mfa::CustomFontRenderer>> _fontMap{};
    std::shared_ptr<mfa::SolidFillRenderer> _solidFillRenderer{};
    std::shared_ptr<mfa::BorderRenderer> _borderRenderer{};
    std::shared_ptr<mfa::ImageRenderer> _imageRenderer{};
    std::unique_ptr<WebViewContainer> _webView{};

    // 3D scene
    std::unique_ptr<mfa::BlinnPhongPipeline> _meshPipeline{};
    std::unique_ptr<ViewerCamera> _camera{};
    std::unique_ptr<mfa::HostVisibleBufferTracker> _cameraBufferTracker{};
    std::unique_ptr<mfa::LocalBufferTracker> _lightBufferTracker{};
    mfa::RT::DescriptorSetGroup _cameraDescriptorSet{};
    mfa::RT::DescriptorSetGroup _lightDescriptorSet{};
    std::shared_ptr<mfa::RT::GpuTexture> _placeholderTexture{};
    std::shared_ptr<SceneGpu> _scene{};
    // A unit box, scaled into each plate (and the rim around it) in the plates view.
    std::shared_ptr<mfa::RT::BufferGroup> _plateVertexBuffer{};
    std::shared_ptr<mfa::RT::BufferGroup> _plateIndexBuffer{};
    uint32_t _plateIndexCount = 0;

    // Current model
    bool _hasModel = false;
    ModelInfo _model{};
    std::vector<PartView> _parts{};
    glm::mat4 _toViewerSpace{1.0f};     // File coordinates -> Y-up viewer world (before centering and scaling)

    // Inspection state
    int _selected = -1;                 // Index into _parts, -1 = none
    bool _isolate = false;              // Show only the selected part, centered and scaled to fill the view
    int _explodeStep = 0;               // Index into ExplodeSteps
    bool _instancesDirty = false;

    // Background load
    std::future<MeshLoadResult> _loadFuture{};
    std::string _loadPath{};
    std::chrono::steady_clock::time_point _loadStart{};

    // Split
    SplitSettings _splitSettings{};
    std::shared_ptr<SplitJob> _splitJob{};
    std::string _splitSourcePath{};     // The last 3MF opened by the user: what "Split by color" splits
    SplitSummary _splitSummary{};
    bool _splitJobIsRelayout = false;   // The running job only lays the parts out again
    // The last split's parts, kept for laying them out again. Only the job thread uses it while a job runs.
    std::shared_ptr<mfa::split::SplitResult> _splitResult{};

    // Plates (valid while the shown model is a split: see HasPlates)
    ViewMode _viewMode = ViewMode::Assembled;
    mfa::split::Layout _layout{};
    std::vector<glm::mat4> _fileToModel{};  // Per part: loaded file coordinates -> model coordinates
    std::vector<glm::mat4> _modelToPlate{}; // Per part: model coordinates -> its place on its plate (current layout)
    std::vector<glm::vec3> _plateColors{};  // Per plate: the color of its parts

    // Screenshot
    std::string _screenshotPath{};                              // Requested, not yet recorded
    std::shared_ptr<mfa::RT::BufferAndMemory> _screenshotBuffer{}; // Recorded, written after present
    std::string _screenshotPendingPath{};
    VkExtent2D _screenshotExtent{};
    VkFormat _screenshotFormat = VK_FORMAT_UNDEFINED;

    // Test script
    std::vector<std::string> _script{};
    size_t _scriptLine = 0;
    int _scriptWaitFrames = 0;
    bool _scriptWaitsForSplit = false;

    std::string _statusText{};
    std::chrono::steady_clock::time_point _statusHoldUntil{};   // The split progress does not overwrite it before
    int _mouseX = 0;
    int _mouseY = 0;
    bool _shouldQuit = false;
};
