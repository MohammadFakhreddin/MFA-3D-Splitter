#include "GuiApp.hpp"

#include "BedrockFile.hpp"
#include "BedrockLog.hpp"
#include "BedrockPath.hpp"
#include "ImportTexture.hpp"
#include "LogicalDevice.hpp"
#include "RenderBackend.hpp"
#include "renderer/ImagePipeline.hpp"
#include "renderer/ImageRenderer.hpp"

#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string_view>
#include <system_error>


#if defined(_WIN32)
#include <SDL_syswm.h>
#include <commdlg.h>
#include <windows.h>

#else
#include <sys/wait.h>
#endif

using namespace mfa;

namespace
{
    // Colors for parts whose file gives them none.
    constexpr std::array<glm::vec3, 8> PartPalette{
        glm::vec3{0x4c, 0x9b, 0xe8} / 255.0f, glm::vec3{0xf2, 0xa5, 0x41} / 255.0f,
        glm::vec3{0x6c, 0xc9, 0x87} / 255.0f, glm::vec3{0xe5, 0x64, 0x6e} / 255.0f,
        glm::vec3{0xa9, 0x8a, 0xe0} / 255.0f, glm::vec3{0x4f, 0xc3, 0xc3} / 255.0f,
        glm::vec3{0xe8, 0xd2, 0x5a} / 255.0f, glm::vec3{0xd9, 0x7f, 0xb8} / 255.0f,
    };
    constexpr int PartRowCount = 16; // Rows #part-0 ... #part-15 in index.html

    // Explode distance as a fraction of each part's offset from the model center.
    constexpr std::array<float, 7> ExplodeSteps{0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f};
    constexpr std::array<int, 7> ResolutionSteps{64, 128, 192, 256, 320, 384, 512};
    constexpr std::array<double, 6> SmoothingSteps{0.0, 0.5, 1.0, 1.5, 2.0, 3.0};
    constexpr std::array<double, 8> ClearanceSteps{0.0, 0.1, 0.15, 0.2, 0.25, 0.3, 0.4, 0.5};
    constexpr size_t WarningRowCount = 4; // #warning-0 .. in index.html

#if defined(_WIN32) == false
    // Asks for a file with zenity (GNOME's dialog tool, in every distribution). Returns false when zenity is missing;
    // `path` stays empty when the dialog is cancelled. A non-empty `suggested` makes it a save dialog.
    bool AskForFile(std::string const &title, std::string const &suggested, std::string &path)
    {
        auto const quote = [](std::string const &text) -> std::string
        {
            std::string quoted = "'";
            for (char const c : text)
            {
                quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
            }
            return quoted + "'";
        };
        std::string command = "zenity --file-selection --title=" + quote(title);
        if (suggested.empty())
        {
            command += " --file-filter='Meshes | *.3mf *.gltf *.glb' --file-filter='All files | *'";
        }
        else
        {
            command += " --save --confirm-overwrite --filename=" + quote(suggested);
        }
        auto *const pipe = popen((command + " 2>/dev/null").c_str(), "r");
        if (pipe == nullptr)
        {
            return false;
        }
        std::array<char, 4096> buffer{};
        while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr)
        {
            path += buffer.data();
        }
        int const status = pclose(pipe);
        if (path.empty() == false && path.back() == '\n')
        {
            path.pop_back();
        }
        return WIFEXITED(status) && WEXITSTATUS(status) != 127; // 127: the shell found no zenity
    }
#endif

    // Unselected parts while one is selected: mostly background gray, little highlight.
    glm::vec3 const DimColor{0.20f, 0.21f, 0.24f};
    constexpr float DimAmount = 0.75f;

    // The loaded model is scaled so its largest dimension is this many world units. ArcballCamera zooms in fixed
    // one-unit steps between distances 1 and 20, so a fixed view size keeps zoom and orbit speed usable for any file.
    // The engine's 40 degree field of view is horizontal (about 23 degrees vertically at 16:9), hence the distance.
    constexpr float ModelViewSize = 2.0f;
    constexpr float DefaultCameraDistance = 12.0f;
    constexpr float PlatesCameraDistance = 6.0f;
    glm::vec3 const DefaultViewDirection = glm::normalize(glm::vec3{0.8f, 0.6f, -1.0f});

    glm::vec4 const ClearColor{0.11f, 0.12f, 0.14f, 1.0f};

    // Plates view: each plate's printable area is a slab tinted toward the color printed on it, on a darker rim.
    // In file millimeters (Z up); the slab's top sits just under the parts, which stand on z = 0.
    glm::vec3 const PlateColor{0.30f, 0.31f, 0.34f};
    constexpr float PlateTint = 0.25f;
    glm::vec3 const PlateRimColor{0.17f, 0.18f, 0.20f};
    constexpr float PlateRim = 4.0f;
    constexpr float PlateThickness = 2.0f;
    constexpr float PlateTop = -0.4f;

    // The box [0, 1] x [0, 1] x [-1, 0] with flat normals: a plate once scaled to its size and thickness.
    void MakePlateBox(std::vector<BlinnPhongPipeline::Vertex> &vertices, std::vector<uint32_t> &indices)
    {
        struct Face
        {
            glm::vec3 normal;
            glm::vec3 origin;
            glm::vec3 u;
            glm::vec3 v;
        };
        std::array<Face, 6> const faces{
            Face{{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {0, 1, 0}},   Face{{0, 0, -1}, {0, 0, -1}, {0, 1, 0}, {1, 0, 0}},
            Face{{1, 0, 0}, {1, 0, -1}, {0, 1, 0}, {0, 0, 1}},  Face{{-1, 0, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}},
            Face{{0, 1, 0}, {0, 1, -1}, {0, 0, 1}, {1, 0, 0}},  Face{{0, -1, 0}, {0, 0, -1}, {1, 0, 0}, {0, 0, 1}},
        };
        for (auto const &face : faces)
        {
            auto const base = static_cast<uint32_t>(vertices.size());
            for (auto const &corner : std::array<glm::vec2, 4>{glm::vec2{0, 0}, {1, 0}, {1, 1}, {0, 1}})
            {
                vertices.push_back(BlinnPhongPipeline::Vertex{
                    .position = face.origin + corner.x * face.u + corner.y * face.v,
                    .normal = face.normal,
                    .albedoUV = corner,
                });
            }
            for (uint32_t const index : {0u, 1u, 2u, 0u, 2u, 3u})
            {
                indices.push_back(base + index);
            }
        }
    }

    // A layout placement (row-major rotation, translation) as a column-major matrix.
    glm::mat4 PlacementMatrix(mfa::split::Placement const &placement)
    {
        glm::mat4 matrix{1.0f};
        for (int row = 0; row < 3; ++row)
        {
            for (int column = 0; column < 3; ++column)
            {
                matrix[column][row] = static_cast<float>(placement.rotation[static_cast<size_t>(row * 3 + column)]);
            }
            matrix[3][row] = static_cast<float>(placement.translation[static_cast<size_t>(row)]);
        }
        return matrix;
    }

    // The bounding box of a box under a transform (of its 8 corners).
    void TransformBounds(glm::mat4 const &matrix, glm::vec3 const &min, glm::vec3 const &max, glm::vec3 &outMin,
                         glm::vec3 &outMax)
    {
        outMin = glm::vec3{std::numeric_limits<float>::max()};
        outMax = glm::vec3{std::numeric_limits<float>::lowest()};
        for (int corner = 0; corner < 8; ++corner)
        {
            glm::vec3 const point{(corner & 1) ? max.x : min.x, (corner & 2) ? max.y : min.y,
                                  (corner & 4) ? max.z : min.z};
            auto const moved = glm::vec3{matrix * glm::vec4{point, 1.0f}};
            outMin = glm::min(outMin, moved);
            outMax = glm::max(outMax, moved);
        }
    }

    std::string FormatCount(uint64_t value)
    {
        auto digits = std::to_string(value);
        for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3)
        {
            digits.insert(static_cast<size_t>(i), ",");
        }
        return digits;
    }

    std::string FormatFloat(char const *format, double value)
    {
        std::array<char, 64> buffer{};
        std::snprintf(buffer.data(), buffer.size(), format, value);
        return buffer.data();
    }

    std::string FormatSize(glm::vec3 const &size, std::string const &units)
    {
        std::array<char, 96> buffer{};
        std::snprintf(buffer.data(), buffer.size(), "%.1f x %.1f x %.1f", size.x, size.y, size.z);
        return units == "mm" ? std::string(buffer.data()) + " mm" : std::string(buffer.data());
    }

    std::string FormatVolume(double volume, std::string const &units)
    {
        return units == "mm" ? FormatFloat("%.1f mm^3", volume) : FormatFloat("%.3f", volume);
    }

    std::string FormatSeconds(double seconds)
    {
        if (seconds < 60.0)
        {
            return FormatFloat("%.1f s", seconds);
        }
        auto const whole = static_cast<int>(seconds + 0.5);
        return std::to_string(whole / 60) + " min " + std::to_string(whole % 60) + " s";
    }

    std::string ToHexColor(glm::vec3 const &color)
    {
        auto const channel = [](float value) -> int
        { return static_cast<int>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f); };
        std::array<char, 16> buffer{};
        std::snprintf(buffer.data(), buffer.size(), "#%02X%02X%02X", channel(color.r), channel(color.g),
                      channel(color.b));
        return buffer.data();
    }

    // The webview font atlas covers single-byte characters only; keep displayed text ASCII.
    std::string ToAscii(std::string const &text)
    {
        std::string result{};
        result.reserve(text.size());
        for (unsigned char c : text)
        {
            result += (c >= 32 && c < 127) ? static_cast<char>(c) : '?';
        }
        return result;
    }

    std::string Ellipsize(std::string const &text, size_t maxLength)
    {
        if (text.size() <= maxLength)
        {
            return text;
        }
        return text.substr(0, maxLength - 3) + "...";
    }

    std::string FileNameOf(std::string const &utf8Path)
    {
        auto const name = std::filesystem::u8path(utf8Path).filename().u8string();
        return ToAscii(std::string(name.begin(), name.end()));
    }

    std::string StemOf(std::string const &utf8Path)
    {
        auto const stem = std::filesystem::u8path(utf8Path).stem().u8string();
        return std::string(stem.begin(), stem.end());
    }

    std::string LowerExtensionOf(std::string const &utf8Path)
    {
        auto extension = std::filesystem::u8path(utf8Path).extension().string();
        std::ranges::transform(extension, extension.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return extension;
    }

    glm::vec3 CenterOf(ViewerMesh::Part const &part) { return (part.boundsMin + part.boundsMax) * 0.5f; }

    void ScheduleUpload(std::shared_ptr<LocalBufferTracker> const &bufferTracker)
    {
        auto remaining = std::make_shared<int>(static_cast<int>(bufferTracker->LocalBuffer().buffers.size()) +
                                               LogicalDevice::GetMaxFramePerFlight());
        LogicalDevice::AddRenderTask(
            [bufferTracker, remaining](RT::CommandRecordState &recordState) -> bool
            {
                bufferTracker->Update(recordState);
                (*remaining)--;
                return *remaining > 0;
            });
    }

    template <typename T>
    std::shared_ptr<RT::BufferGroup> CreateLocalBuffer(std::vector<T> const &data, VkBufferUsageFlags usage)
    {
        auto const device = LogicalDevice::GetVkDevice();
        auto const physicalDevice = LogicalDevice::GetPhysicalDevice();
        auto const size = sizeof(T) * data.size();
        std::shared_ptr<RT::BufferGroup> buffer =
            RB::CreateBufferGroup(device, physicalDevice, size, 1, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        ScheduleUpload(std::make_shared<LocalBufferTracker>(
            buffer, RB::CreateStageBuffer(device, physicalDevice, size, 1), Alias(data.data(), data.size())));
        return buffer;
    }

#if defined(_WIN32)
    HWND MainWindowHandle()
    {
        SDL_SysWMinfo wmInfo{};
        SDL_VERSION(&wmInfo.version);
        if (SDL_GetWindowWMInfo(LogicalDevice::GetWindow(), &wmInfo) == SDL_TRUE)
        {
            return wmInfo.info.win.window;
        }
        return nullptr;
    }

    std::string WideToUtf8(wchar_t const *text)
    {
        auto const length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
        std::string result(static_cast<size_t>(std::max(length - 1, 0)), '\0');
        WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length, nullptr, nullptr);
        return result;
    }
#endif
} // namespace

//======================================================================================================================

void ViewerCamera::Frame(glm::vec3 const &target, glm::vec3 const &direction, float const distance)
{
    _target = target;
    SetLocalPosition(target + glm::normalize(direction) * distance);
    UpdateRotation(glm::normalize(direction));
}

//======================================================================================================================

glm::vec3 ViewerCamera::ViewDirection()
{
    auto const offset = _transform.GetLocalPosition() - _target;
    auto const length = glm::length(offset);
    return length > 1e-6f ? offset / length : DefaultViewDirection;
}

//======================================================================================================================

GuiApp::GuiApp(std::string initialFile, std::string const &scriptFile) : _initialFile(std::move(initialFile))
{
    if (scriptFile.empty() == false)
    {
        std::ifstream file{std::filesystem::u8path(scriptFile)};
        if (file.is_open() == false)
        {
            MFA_LOG_WARN("Could not open the script %s", scriptFile.c_str());
        }
        for (std::string line; std::getline(file, line);)
        {
            while (line.empty() == false && (line.back() == '\r' || line.back() == ' '))
            {
                line.pop_back();
            }
            if (line.empty() == false && line[0] != '#')
            {
                _script.emplace_back(std::move(line));
            }
        }
        MFA_LOG_INFO("Running %zu script commands from %s", _script.size(), scriptFile.c_str());
    }

    LogicalDevice::ResizeEventSignal2.Register([this]() -> void { Resize(); });

    _swapChainResource = std::make_shared<SwapChainRenderResource>();
    _depthResource = std::make_shared<DepthRenderResource>();
    _msaaResource = std::make_shared<MSSAA_RenderResource>();
    _displayRenderPass = std::make_shared<DisplayRenderPass>(_swapChainResource, _depthResource, _msaaResource);

    _sampler = RB::CreateSampler(LogicalDevice::GetVkDevice(), RB::CreateSamplerParams{});

    PrepareScenePipeline();
    PrepareWebView();
    RefreshUI();
}

//======================================================================================================================

GuiApp::~GuiApp() = default;

//======================================================================================================================

void GuiApp::Run()
{
    _time = Time::Instantiate(120, 30);

    if (_initialFile.empty() == false)
    {
        LoadFile(_initialFile);
    }

    SDL_Event event;
    while (_shouldQuit == false)
    {
        while (SDL_PollEvent(&event) != 0)
        {
            HandleEvent(event);
        }

        LogicalDevice::Update();

        Update(Time::DeltaTimeSec());

        auto recordState = LogicalDevice::AcquireRecordState(_swapChainResource->GetSwapChainImages().swapChain);
        if (recordState.isValid == true)
        {
            Render(recordState);
            LogicalDevice::SubmitQueues(recordState);
            LogicalDevice::Present(recordState, _swapChainResource->GetSwapChainImages().swapChain);
            if (_screenshotBuffer != nullptr)
            {
                WriteScreenshot();
            }
        }

        _time->Update();
    }

    _time.reset();
    LogicalDevice::DeviceWaitIdle();
}

//======================================================================================================================

void GuiApp::Update(float const deltaTime)
{
    RunScriptStep();
    PollLoad();
    PollSplit();

    if (_instancesDirty)
    {
        RebuildInstances();
    }

    _webView->Update();

    _camera->Update(deltaTime);
    if (_camera->IsDirty())
    {
        BlinnPhongPipeline::Camera const cameraData{
            .viewProjection = _camera->ViewProjection(),
            .position = _camera->GlobalPosition(),
        };
        _cameraBufferTracker->SetData(Alias{cameraData});

        // Headlight: the light follows the camera, slightly above and to the left, so the side facing the viewer is
        // always lit and the specular highlight shows the surface shape.
        auto const toTarget = glm::normalize(-_camera->GlobalPosition());
        // The engine camera's Up() points down the screen (it uses -Y as up), so +Up() moves the light source up.
        auto const lightDirection = glm::normalize(toTarget + 0.45f * _camera->Up() + 0.3f * _camera->Right());
        BlinnPhongPipeline::LightSource const light{
            .direction = lightDirection,
            .ambientStrength = 0.22f,
            .color = glm::vec3{1.0f},
        };
        _lightBufferTracker->SetData(Alias{light});
    }
}

//======================================================================================================================

void GuiApp::Render(RT::CommandRecordState &recordState)
{
    LogicalDevice::BeginCommandBuffer(recordState, RT::CommandBufferType::Graphic);

    _cameraBufferTracker->Update(recordState);
    _lightBufferTracker->Update(recordState);
    _webView->UpdateBuffer(recordState);

    _displayRenderPass->Begin(recordState, ClearColor);

    if (_scene != nullptr && _scene->instanceBuffer != nullptr)
    {
        _meshPipeline->BindPipeline(recordState);
        _meshPipeline->BindCameraDescriptorSet(recordState, _cameraDescriptorSet);
        _meshPipeline->BindLightDescriptorSet(recordState, _lightDescriptorSet);
        _meshPipeline->BindMaterialDescriptorSet(recordState, _scene->materialDescriptorSet);

        RB::BindVertexBuffer(recordState, *_scene->vertexBuffer->buffers[0], 0, 0);
        RB::BindVertexBuffer(recordState, *_scene->instanceBuffer->buffers[0], 1, 0);
        RB::BindIndexBuffer(recordState, *_scene->indexBuffer->buffers[0], 0);

        for (uint32_t partIndex = 0; partIndex < _parts.size(); ++partIndex)
        {
            bool const isSelected = static_cast<int>(partIndex) == _selected;
            bool const shown = _isolate ? isSelected : _parts[partIndex].visible;
            if (shown == false)
            {
                continue;
            }
            auto const &part = _parts[partIndex].part;
            // Instance partIndex holds this part's placement and material (see RebuildInstances).
            RB::DrawIndexed(recordState, part.indexCount, 1, part.firstIndex, 0, partIndex);
        }

        // Plates view: after the parts, each plate's rim and surface (instances follow the parts').
        if (ShowsPlates() && _plateIndexCount > 0)
        {
            RB::BindVertexBuffer(recordState, *_plateVertexBuffer->buffers[0], 0, 0);
            RB::BindIndexBuffer(recordState, *_plateIndexBuffer->buffers[0], 0);
            auto const first = static_cast<uint32_t>(_parts.size());
            auto const count = static_cast<uint32_t>(_layout.plates.size() * 2);
            for (uint32_t instance = 0; instance < count; ++instance)
            {
                RB::DrawIndexed(recordState, _plateIndexCount, 1, 0, 0, first + instance);
            }
        }
    }

    // The HTML interface is drawn last, on top of the 3D view (its pipelines do not depth test).
    _webView->DisplayPass(recordState);

    _displayRenderPass->End(recordState);

    RecordScreenshotCopy(recordState);

    LogicalDevice::EndCommandBuffer(recordState);
}

//======================================================================================================================

void GuiApp::Resize()
{
    _camera->SetProjectionDirty();
    _webView->OnResize(WindowClip());
}

//======================================================================================================================

void GuiApp::ReloadUI()
{
    LogicalDevice::DeviceWaitIdle();
    _webView->OnReload(WindowClip());
    // The reload re-parsed the HTML, so everything the app wrote into it has to be written again.
    RefreshUI();
    SetStatus("UI reloaded.", "ok");
}

//======================================================================================================================

void GuiApp::HandleEvent(SDL_Event const &event)
{
    switch (event.type)
    {
    case SDL_QUIT:
        _shouldQuit = true;
        break;

    case SDL_MOUSEMOTION:
        _mouseX = event.motion.x;
        _mouseY = event.motion.y;
        _webView->OnMouseMove(_mouseX, _mouseY);
        break;

    case SDL_MOUSEBUTTONDOWN:
        if (event.button.button == SDL_BUTTON_LEFT)
        {
            _webView->OnMouseDown(event.button.x, event.button.y);
        }
        break;

    case SDL_MOUSEBUTTONUP:
        if (event.button.button == SDL_BUTTON_LEFT)
        {
            _webView->OnMouseUp(event.button.x, event.button.y);
        }
        break;

    case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_LEAVE)
        {
            _webView->OnMouseLeave();
        }
        break;

    case SDL_KEYDOWN:
        HandleKey(event.key.keysym.sym);
        break;

    case SDL_DROPFILE:
        if (event.drop.file != nullptr)
        {
            std::string const path = event.drop.file;
            SDL_free(event.drop.file);
            LoadFile(path);
        }
        break;

    default:
        break;
    }
}

//======================================================================================================================

void GuiApp::HandleKey(SDL_Keycode const key)
{
    switch (key)
    {
    case SDLK_F5:
        ReloadUI();
        break;
    case SDLK_F12:
        {
            auto const stamp =
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                    .count();
            RequestScreenshot("MfaGui_" + std::to_string(stamp) + ".png");
            break;
        }
    case SDLK_RIGHT:
    case SDLK_DOWN:
        StepSelection(+1);
        break;
    case SDLK_LEFT:
    case SDLK_UP:
        StepSelection(-1);
        break;
    case SDLK_i:
        ToggleIsolate();
        break;
    case SDLK_h:
        TogglePartVisibility(_selected);
        break;
    case SDLK_p:
        SetViewMode(_viewMode == ViewMode::Plates ? ViewMode::Assembled : ViewMode::Plates);
        break;
    case SDLK_ESCAPE:
        SelectPart(-1);
        break;
    default:
        break;
    }
}

//======================================================================================================================

void GuiApp::PrepareWebView()
{
    RB::CreateSamplerParams fontSamplerParams{};
    fontSamplerParams.magFilter = VK_FILTER_LINEAR;
    fontSamplerParams.minFilter = VK_FILTER_LINEAR;
    fontSamplerParams.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    fontSamplerParams.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    fontSamplerParams.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    fontSamplerParams.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    fontSamplerParams.mipLodBias = 0.0f;
    fontSamplerParams.compareOp = VK_COMPARE_OP_NEVER;
    fontSamplerParams.minLod = 0.0f;
    fontSamplerParams.maxLod = 1.0f;
    fontSamplerParams.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    auto const fontSampler = RB::CreateSampler(LogicalDevice::GetVkDevice(), fontSamplerParams);
    MFA_ASSERT(fontSampler != nullptr);

    _fontPipeline = std::make_shared<TextOverlayPipeline>(_displayRenderPass, fontSampler);
    AddFont("PublicSans", "fonts/PublicSans/PublicSans-Regular.ttf");
    AddFont("PublicSansBold", "fonts/PublicSans/PublicSans-Bold.ttf");
    AddFont("JetBrainsMono", "fonts/JetBrains-Mono/JetBrainsMonoNL-Regular.ttf");

    _solidFillRenderer = std::make_shared<SolidFillRenderer>(std::make_shared<SolidFillPipeline>(_displayRenderPass));
    _borderRenderer = std::make_shared<BorderRenderer>(std::make_shared<BorderPipeline>(_displayRenderPass));
    _imageRenderer = std::make_shared<ImageRenderer>(std::make_shared<ImagePipeline>(_displayRenderPass, _sampler));

    WebViewContainer::Params params{
        .solidFillRenderer = _solidFillRenderer,
        .imageRenderer = _imageRenderer,
        .borderRenderer = _borderRenderer,
        // No caching: F5 must pick up edited HTML and CSS.
        .requestBlob = [](char const *address, bool) -> std::shared_ptr<Blob> { return File::Read(address); },
        .requestFont = [this](char const *font) -> std::shared_ptr<CustomFontRenderer>
        {
            auto const findResult = _fontMap.find(font);
            if (findResult != _fontMap.end())
            {
                return findResult->second;
            }
            return _fontMap.at("PublicSans");
        },
        // The interface uses no <img>; draw_image skips null textures.
        .requestImage = [](char const *) -> std::tuple<std::shared_ptr<RT::GpuTexture>, glm::vec2> { return {}; },
    };

    auto const htmlPath = Path::Get("ui/gui/index.html");
    _webView = std::make_unique<WebViewContainer>(htmlPath.c_str(), WindowClip(), params);
    BindUI();
}

//======================================================================================================================

void GuiApp::AddFont(char const *name, char const *relativePath)
{
    auto const path = Path::Get(relativePath);
    MFA_ASSERT(std::filesystem::exists(path) == true);
    auto const fontData = File::Read(path);
    _fontMap[name] =
        std::make_shared<CustomFontRenderer>(_fontPipeline, Alias{fontData->Ptr(), fontData->Len()}, 200.0f);
}

//======================================================================================================================

void GuiApp::PrepareScenePipeline()
{
    auto const device = LogicalDevice::GetVkDevice();
    auto const physicalDevice = LogicalDevice::GetPhysicalDevice();

    _meshPipeline = std::make_unique<BlinnPhongPipeline>(
        _displayRenderPass->GetVkRenderPass(),
        BlinnPhongPipeline::Params{
            .maxSets = 1000,
            // Files can have inconsistent winding (and 3MF instances can be mirrored), so draw both sides.
            .cullModeFlags = VK_CULL_MODE_NONE,
        });

    _camera = std::make_unique<ViewerCamera>(
        []() -> VkExtent2D
        {
            return VkExtent2D{static_cast<uint32_t>(LogicalDevice::GetWindowWidth()),
                              static_cast<uint32_t>(LogicalDevice::GetWindowHeight())};
        },
        // The camera only reacts while the mouse is over the 3D view, not over the HTML panels.
        [this]() -> bool { return _webView != nullptr && _webView->IsPointOverUI(_mouseX, _mouseY) == false; },
        glm::vec3{}, -Math::UpVec3);
    _camera->SetmaxDistance(20.0f);
    _camera->SetminDistance(1.0f);
    ResetView();

    auto cameraBuffer = RB::CreateHostVisibleUniformBuffer(device, physicalDevice, sizeof(BlinnPhongPipeline::Camera),
                                                           LogicalDevice::GetMaxFramePerFlight());
    _cameraBufferTracker = std::make_unique<HostVisibleBufferTracker>(cameraBuffer);
    _cameraDescriptorSet = _meshPipeline->CreateCameraDescriptorSets(_cameraBufferTracker->HostVisibleBuffer());

    auto lightBuffer = RB::CreateLocalUniformBuffer(device, physicalDevice, sizeof(BlinnPhongPipeline::LightSource),
                                                    LogicalDevice::GetMaxFramePerFlight());
    auto lightStageBuffer = RB::CreateStageBuffer(device, physicalDevice, sizeof(BlinnPhongPipeline::LightSource), 1);
    BlinnPhongPipeline::LightSource const light{
        .direction = glm::normalize(glm::vec3{-0.4f, -1.0f, 0.6f}), .ambientStrength = 0.22f, .color = glm::vec3{1.0f}};
    _lightBufferTracker = std::make_unique<LocalBufferTracker>(lightBuffer, lightStageBuffer, Alias{light});
    _lightDescriptorSet = _meshPipeline->CreateLightBufferDescriptorSets(_lightBufferTracker->LocalBuffer());

    // The material descriptor set needs a texture bound even though the materials sample none (albedoTexture = -1).
    auto const commandBuffer = RB::BeginSingleTimeCommand(device, *LogicalDevice::GetGraphicCommandPool());
    std::array<uint8_t, 1> const mipLevels{0};
    auto [texture, stageBuffer] =
        RB::CreateTexture(*Importer::ErrorTexture(), device, physicalDevice, commandBuffer,
                          static_cast<int>(mipLevels.size()), const_cast<uint8_t *>(mipLevels.data()));
    RB::EndAndSubmitSingleTimeCommand(device, *LogicalDevice::GetGraphicCommandPool(), LogicalDevice::GetGraphicQueue(),
                                      commandBuffer);
    _placeholderTexture = std::move(texture);

    std::vector<BlinnPhongPipeline::Vertex> plateVertices{};
    std::vector<uint32_t> plateIndices{};
    MakePlateBox(plateVertices, plateIndices);
    _plateVertexBuffer = CreateLocalBuffer(plateVertices, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    _plateIndexBuffer = CreateLocalBuffer(plateIndices, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    _plateIndexCount = static_cast<uint32_t>(plateIndices.size());
}

//======================================================================================================================

void GuiApp::BindUI()
{
    _webView->AddClickListener("btn-open", [this]() -> void { OpenFileDialog(); });
    _webView->AddClickListener("btn-reset", [this]() -> void { ResetView(); });

    // Split settings: steppers move through fixed steps.
    auto const stepResolution = [this](int const step) -> void
    {
        auto const current = std::ranges::find(ResolutionSteps, _splitSettings.resolution);
        auto index = current == ResolutionSteps.end() ? 3 : static_cast<int>(current - ResolutionSteps.begin());
        index = std::clamp(index + step, 0, static_cast<int>(ResolutionSteps.size()) - 1);
        _splitSettings.resolution = ResolutionSteps[index];
        RefreshUI();
    };
    auto const stepSmoothing = [this](int const step) -> void
    {
        auto const current = std::ranges::find(SmoothingSteps, _splitSettings.wallSmoothing);
        auto index = current == SmoothingSteps.end() ? 3 : static_cast<int>(current - SmoothingSteps.begin());
        index = std::clamp(index + step, 0, static_cast<int>(SmoothingSteps.size()) - 1);
        _splitSettings.wallSmoothing = SmoothingSteps[index];
        RefreshUI();
    };
    _webView->AddClickListener("btn-res-down", [stepResolution]() -> void { stepResolution(-1); });
    _webView->AddClickListener("btn-res-up", [stepResolution]() -> void { stepResolution(+1); });
    _webView->AddClickListener("btn-smooth-down", [stepSmoothing]() -> void { stepSmoothing(-1); });
    _webView->AddClickListener("btn-smooth-up", [stepSmoothing]() -> void { stepSmoothing(+1); });
    auto const stepClearance = [this](int const step) -> void
    {
        auto const current = std::ranges::find(ClearanceSteps, _splitSettings.clearance);
        auto index = current == ClearanceSteps.end() ? 0 : static_cast<int>(current - ClearanceSteps.begin());
        index = std::clamp(index + step, 0, static_cast<int>(ClearanceSteps.size()) - 1);
        _splitSettings.clearance = ClearanceSteps[index];
        RefreshUI();
    };
    _webView->AddClickListener("btn-clearance-down", [stepClearance]() -> void { stepClearance(-1); });
    _webView->AddClickListener("btn-clearance-up", [stepClearance]() -> void { stepClearance(+1); });
    _webView->AddClickListener("btn-pegs",
                               [this]() -> void
                               {
                                   _splitSettings.pegs = !_splitSettings.pegs;
                                   // Pegs need a gap to go in; start with one that suits most printers.
                                   if (_splitSettings.pegs && _splitSettings.clearance == 0.0)
                                   {
                                       _splitSettings.clearance = 0.2;
                                   }
                                   RefreshUI();
                               });
    _webView->AddClickListener("btn-refine",
                               [this]() -> void
                               {
                                   _splitSettings.refine = !_splitSettings.refine;
                                   RefreshUI();
                               });
    _webView->AddClickListener("btn-lay-flat", [this]() -> void { ToggleLayFlat(); });
    _webView->AddClickListener("btn-split", [this]() -> void { StartSplit(); });
    _webView->AddClickListener("btn-original",
                               [this]() -> void
                               {
                                   if (_splitSummary.valid)
                                   {
                                       LoadFile(_splitSummary.sourcePath);
                                   }
                               });
    _webView->AddClickListener("btn-save", [this]() -> void { SaveSplitAs(); });

    // Parts panel
    _webView->AddClickListener("btn-view-plates", [this]() -> void { SetViewMode(ViewMode::Plates); });
    _webView->AddClickListener("btn-view-assembled", [this]() -> void { SetViewMode(ViewMode::Assembled); });
    _webView->AddClickListener("btn-explode-down", [this]() -> void { SetExplodeStep(_explodeStep - 1); });
    _webView->AddClickListener("btn-explode-up", [this]() -> void { SetExplodeStep(_explodeStep + 1); });
    _webView->AddClickListener("btn-show-all", [this]() -> void { ShowAllParts(); });
    for (int row = 0; row < PartRowCount; ++row)
    {
        // The box is inside the row; the innermost element with a listener gets the click.
        _webView->AddClickListener("part-" + std::to_string(row),
                                   [this, row]() -> void { SelectPart(row == _selected ? -1 : row); });
        _webView->AddClickListener("part-vis-" + std::to_string(row),
                                   [this, row]() -> void { TogglePartVisibility(row); });
    }
    _webView->AddClickListener("btn-prev", [this]() -> void { StepSelection(-1); });
    _webView->AddClickListener("btn-next", [this]() -> void { StepSelection(+1); });
    _webView->AddClickListener("btn-isolate", [this]() -> void { ToggleIsolate(); });
    _webView->AddClickListener("btn-deselect", [this]() -> void { SelectPart(-1); });
}

//======================================================================================================================

void GuiApp::OpenFileDialog()
{
    if (IsBusy())
    {
        return;
    }
#if defined(_WIN32)
    std::array<wchar_t, 4096> fileName{};
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = MainWindowHandle();
    dialog.lpstrFilter = L"Meshes (*.3mf;*.gltf;*.glb)\0*.3mf;*.gltf;*.glb\0"
                         L"3MF (*.3mf)\0*.3mf\0"
                         L"glTF (*.gltf;*.glb)\0*.gltf;*.glb\0"
                         L"All files (*.*)\0*.*\0";
    dialog.lpstrFile = fileName.data();
    dialog.nMaxFile = static_cast<DWORD>(fileName.size());
    dialog.lpstrTitle = L"Open mesh";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&dialog) == FALSE)
    {
        return;
    }
    LoadFile(WideToUtf8(fileName.data()));
#else
    std::string path{};
    if (AskForFile("Open mesh", "", path) == false)
    {
        SetStatus("Install zenity for the file dialog, or drop a file on the window.", "error");
    }
    else if (path.empty() == false)
    {
        LoadFile(path);
    }
#endif
}

//======================================================================================================================

void GuiApp::LoadFile(std::string const &path)
{
    if (IsBusy())
    {
        SetStatus("Busy: wait for the current load or split to finish.", "error");
        // Keep this visible for a moment instead of the progress line.
        _statusHoldUntil = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        return;
    }
    if (IsSupportedMeshFile(path) == false)
    {
        SetStatus("Unsupported file: " + Ellipsize(FileNameOf(path), 40), "error");
        return;
    }

    MFA_LOG_INFO("Loading %s", path.c_str());
    _loadPath = path;
    _loadStart = std::chrono::steady_clock::now();
    // Large or painted files take seconds to read; the window stays responsive meanwhile.
    _loadFuture = std::async(std::launch::async, [path]() -> MeshLoadResult { return LoadViewerMesh(path); });
    SetStatus("Loading " + Ellipsize(FileNameOf(path), 40) + "...", "");
    RefreshUI();
}

//======================================================================================================================

void GuiApp::PollLoad()
{
    if (IsLoading() == false)
    {
        return;
    }
    auto const seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - _loadStart).count();
    if (_loadFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        if (std::chrono::steady_clock::now() >= _statusHoldUntil)
        {
            SetStatus("Loading " + Ellipsize(FileNameOf(_loadPath), 40) + "... (" +
                          std::to_string(static_cast<int>(seconds)) + " s)",
                      "");
        }
        return;
    }

    auto result = _loadFuture.get();
    auto const path = _loadPath;
    if (result.success == false)
    {
        MFA_LOG_WARN("Failed to load %s: %s", path.c_str(), result.error.c_str());
        SetStatus(Ellipsize(ToAscii(result.error), 120), "error");
        RefreshUI();
        return;
    }

    // Opening a 3MF makes it the split input. Re-opening the source of the last split ("Show original") keeps that
    // split's results; any other file clears them.
    if (LowerExtensionOf(path) == ".3mf")
    {
        _splitSourcePath = path;
    }
    else
    {
        _splitSourcePath.clear();
    }
    if (path != _splitSummary.sourcePath)
    {
        _splitSummary = SplitSummary{};
    }

    auto const &mesh = result.mesh;
    ShowModel(mesh,
              ModelInfo{
                  .path = path,
                  .format = mesh.format,
                  .units = mesh.units,
                  .sourceVertexCount = mesh.sourceVertexCount,
                  .triangleCount = mesh.triangleCount,
                  .boundsMin = mesh.boundsMin,
                  .boundsMax = mesh.boundsMax,
                  .volume = mesh.volume,
                  .colorSource = mesh.colorSource,
                  .colorCount = mesh.colorCount,
                  .loadSeconds = seconds,
                  .isSplitResult = false,
              });
    SetStatus("Loaded " + Ellipsize(FileNameOf(path), 40) + ".", "ok");
}

//======================================================================================================================

void GuiApp::ShowModel(ViewerMesh const &mesh, ModelInfo info)
{
    _parts.clear();
    _parts.reserve(mesh.parts.size());
    for (size_t i = 0; i < mesh.parts.size(); ++i)
    {
        auto const &part = mesh.parts[i];
        _parts.emplace_back(PartView{
            .part = part,
            .color = part.hasColor ? part.color : PartPalette[i % PartPalette.size()],
            .visible = true,
        });
    }
    _toViewerSpace = mesh.toViewerSpace;
    _model = std::move(info);
    _hasModel = true;
    _selected = -1;
    _isolate = false;
    _explodeStep = 0;
    // A split's layout comes with it (ApplyLayout, after this); any other model has none.
    _fileToModel.clear();
    _modelToPlate.clear();
    _plateColors.clear();
    _viewMode = ViewMode::Assembled;

    UploadScene(mesh);
    _instancesDirty = true;
    ResetView();
    RefreshUI();
}

//======================================================================================================================

void GuiApp::UploadScene(ViewerMesh const &mesh)
{
    auto scene = std::make_shared<SceneGpu>();
    scene->vertexBuffer = CreateLocalBuffer(mesh.vertices, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    scene->indexBuffer = CreateLocalBuffer(mesh.indices, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    // The materials come from UploadMaterials, the instance buffer from RebuildInstances.

    if (_scene != nullptr)
    {
        ReleaseLater(_scene);
    }
    _scene = std::move(scene);
    UploadMaterials();
}

//======================================================================================================================

void GuiApp::UploadMaterials()
{
    if (_scene == nullptr)
    {
        return;
    }

    // Materials 0..n-1 are the part colors; n..2n-1 are dimmed copies for unselected parts while one is selected.
    // With plates: 2n..2n+p-1 are the plate surfaces, 2n+p the rim around them.
    auto const partCount = _parts.size();
    auto const plateCount = HasPlates() ? _layout.plates.size() : size_t{0};
    std::vector<BlinnPhongPipeline::Material> materials(partCount * 2 + plateCount + 1);
    for (size_t i = 0; i < partCount; ++i)
    {
        materials[i] = BlinnPhongPipeline::Material{
            .albedo = glm::vec4{_parts[i].color, 1.0f},
            .specularStrength = 0.35f,
            .shininess = 48.0f,
            .albedoTexture = -1,
            .enableLighting = 1,
        };
        materials[partCount + i] = BlinnPhongPipeline::Material{
            .albedo = glm::vec4{glm::mix(_parts[i].color, DimColor, DimAmount), 1.0f},
            .specularStrength = 0.05f,
            .shininess = 16.0f,
            .albedoTexture = -1,
            .enableLighting = 1,
        };
    }
    for (size_t plate = 0; plate <= plateCount; ++plate)
    {
        auto const color = plate == plateCount
            ? PlateRimColor
            : glm::mix(PlateColor, plate < _plateColors.size() ? _plateColors[plate] : PlateColor, PlateTint);
        materials[partCount * 2 + plate] = BlinnPhongPipeline::Material{
            .albedo = glm::vec4{color, 1.0f},
            .specularStrength = 0.08f,
            .shininess = 16.0f,
            .albedoTexture = -1,
            .enableLighting = 1,
        };
    }

    if (_scene->materialBuffer != nullptr)
    {
        ReleaseLater(_scene->materialBuffer);
    }
    _scene->materialBuffer = CreateLocalBuffer(materials, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    _scene->materialDescriptorSet =
        _meshPipeline->CreateMaterialDescriptorSets(*_scene->materialBuffer, *_sampler, 1, _placeholderTexture.get());
}

//======================================================================================================================

void GuiApp::RebuildInstances()
{
    _instancesDirty = false;
    if (_scene == nullptr || _parts.empty())
    {
        return;
    }

    auto const fit = [this](glm::vec3 const &center, glm::vec3 const &size) -> glm::mat4
    {
        auto const largest = std::max({size.x, size.y, size.z, 1e-6f});
        return _toViewerSpace * glm::scale(glm::mat4{1.0f}, glm::vec3{ModelViewSize / largest}) *
            glm::translate(glm::mat4{1.0f}, -center);
    };

    // Every part where the view puts it (in the model or on its plate) and its bounds there.
    auto const partCount = static_cast<int32_t>(_parts.size());
    std::vector<glm::mat4> placements(_parts.size());
    std::vector<glm::vec3> boundsMin(_parts.size());
    std::vector<glm::vec3> boundsMax(_parts.size());
    glm::vec3 modelMin{std::numeric_limits<float>::max()};
    glm::vec3 modelMax{std::numeric_limits<float>::lowest()};
    for (size_t i = 0; i < _parts.size(); ++i)
    {
        placements[i] = PartMatrix(i);
        TransformBounds(placements[i], _parts[i].part.boundsMin, _parts[i].part.boundsMax, boundsMin[i],
                        boundsMax[i]);
        modelMin = glm::min(modelMin, boundsMin[i]);
        modelMax = glm::max(modelMax, boundsMax[i]);
    }

    // Explode (assembled view): every part moves away from the model center along the line through its own center.
    // The view is fitted to everything shown (the exploded model, or the plates) so it all stays on screen.
    bool const plates = ShowsPlates();
    auto const explode = plates ? 0.0f : ExplodeSteps[static_cast<size_t>(_explodeStep)];
    auto const modelCenter = (modelMin + modelMax) * 0.5f;
    std::vector<glm::vec3> offsets(_parts.size());
    glm::vec3 fitMin{std::numeric_limits<float>::max()};
    glm::vec3 fitMax{std::numeric_limits<float>::lowest()};
    for (size_t i = 0; i < _parts.size(); ++i)
    {
        offsets[i] = ((boundsMin[i] + boundsMax[i]) * 0.5f - modelCenter) * explode;
        fitMin = glm::min(fitMin, boundsMin[i] + offsets[i]);
        fitMax = glm::max(fitMax, boundsMax[i] + offsets[i]);
    }

    // Plates: the printable area of each, and a rim around it.
    std::vector<glm::mat4> plateSurfaces{};
    std::vector<glm::mat4> plateRims{};
    if (plates)
    {
        auto const &bed = _layout.bed;
        for (auto const &plate : _layout.plates)
        {
            glm::vec3 const corner{static_cast<float>(plate.origin[0] + bed.minX),
                                   static_cast<float>(plate.origin[1] + bed.minY), PlateTop};
            glm::vec3 const size{static_cast<float>(bed.width), static_cast<float>(bed.depth), PlateThickness};
            plateSurfaces.push_back(glm::translate(glm::mat4{1.0f}, corner) * glm::scale(glm::mat4{1.0f}, size));
            plateRims.push_back(
                glm::translate(glm::mat4{1.0f}, corner - glm::vec3{PlateRim, PlateRim, 0.5f}) *
                glm::scale(glm::mat4{1.0f}, size + glm::vec3{2.0f * PlateRim, 2.0f * PlateRim, 0.0f}));
            fitMin = glm::min(fitMin, corner - glm::vec3{PlateRim, PlateRim, PlateThickness});
            fitMax = glm::max(fitMax, corner + size + glm::vec3{PlateRim, PlateRim, 0.0f});
        }
    }
    auto const modelMatrix = fit((fitMin + fitMax) * 0.5f, fitMax - fitMin);

    std::vector<BlinnPhongPipeline::Instance> instances(_parts.size() + plateSurfaces.size() * 2);
    for (int32_t i = 0; i < partCount; ++i)
    {
        bool const dimmed = _selected >= 0 && _isolate == false && i != _selected;
        instances[i].material = dimmed ? partCount + i : i;
        if (_isolate && i == _selected)
        {
            // Isolated: the part alone, centered and scaled to fill the view like a whole model.
            instances[i].model =
                fit((boundsMin[i] + boundsMax[i]) * 0.5f, boundsMax[i] - boundsMin[i]) * placements[i];
        }
        else
        {
            instances[i].model = modelMatrix * glm::translate(glm::mat4{1.0f}, offsets[i]) * placements[i];
        }
    }
    // Instances n + 2k and n + 2k + 1: plate k's rim, then its surface (drawn in that order by Render).
    auto const plateCount = static_cast<int32_t>(plateSurfaces.size());
    for (int32_t plate = 0; plate < plateCount; ++plate)
    {
        auto &rim = instances[static_cast<size_t>(partCount + 2 * plate)];
        rim.model = modelMatrix * plateRims[static_cast<size_t>(plate)];
        rim.material = 2 * partCount + plateCount;
        auto &surface = instances[static_cast<size_t>(partCount + 2 * plate + 1)];
        surface.model = modelMatrix * plateSurfaces[static_cast<size_t>(plate)];
        surface.material = 2 * partCount + plate;
    }

    if (_scene->instanceBuffer != nullptr)
    {
        ReleaseLater(_scene->instanceBuffer);
    }
    _scene->instanceBuffer = CreateLocalBuffer(instances, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
}

//======================================================================================================================

template <typename T>
void GuiApp::ReleaseLater(std::shared_ptr<T> resource)
{
    auto remaining = std::make_shared<int>(LogicalDevice::GetMaxFramePerFlight() + 1);
    LogicalDevice::AddRenderTask(
        [resource = std::move(resource), remaining](RT::CommandRecordState &) -> bool
        {
            (*remaining)--;
            return *remaining > 0;
        });
}

//======================================================================================================================

bool GuiApp::IsSplitRunning() const { return _splitJob != nullptr; }

//======================================================================================================================

bool GuiApp::IsLoading() const { return _loadFuture.valid(); }

//======================================================================================================================

bool GuiApp::IsBusy() const { return IsSplitRunning() || IsLoading(); }

//======================================================================================================================

void GuiApp::StartSplit()
{
    if (IsBusy() || _splitSourcePath.empty())
    {
        return;
    }

    // The split is written to the temp folder; "Save split as..." copies it where the user wants it.
    std::error_code error{};
    auto const outputDirectory = std::filesystem::temp_directory_path(error) / "MfaGui";
    if (error)
    {
        SetStatus("No temp folder to write the split to: " + ToAscii(error.message()), "error");
        return;
    }
    auto const outputPath = outputDirectory / std::filesystem::u8path(StemOf(_splitSourcePath) + "_split.3mf");
    auto const outputUtf8 = outputPath.u8string();

    MFA_LOG_INFO("Splitting %s (resolution %d, smoothing %.1f, refine %s)", _splitSourcePath.c_str(),
                 _splitSettings.resolution, _splitSettings.wallSmoothing, _splitSettings.refine ? "on" : "off");
    _splitJob = SplitJob::Start(_splitSourcePath, std::string(outputUtf8.begin(), outputUtf8.end()), _splitSettings);
    RefreshUI();
}

//======================================================================================================================

void GuiApp::PollSplit()
{
    if (_splitJob == nullptr)
    {
        return;
    }
    if (_splitJob->IsDone() == false)
    {
        if (std::chrono::steady_clock::now() < _statusHoldUntil)
        {
            return;
        }
        // Text only changes once a second or on a new stage, so this rarely rebuilds the document.
        SetStatus(Ellipsize(ToAscii(_splitJob->Stage()), 60) + " (" +
                      std::to_string(static_cast<int>(_splitJob->ElapsedSeconds())) + " s)",
                  "");
        return;
    }

    auto outcome = _splitJob->TakeOutcome();
    auto const sourcePath = _splitSourcePath;
    _splitJob.reset();
    _splitJobIsRelayout = false;

    if (outcome.relayout)
    {
        // Only the layout changed: the shown geometry stays, the parts move to their new places.
        if (outcome.result != nullptr)
        {
            _splitResult = std::move(outcome.result);
        }
        if (outcome.success == false)
        {
            MFA_LOG_WARN("%s", outcome.error.c_str());
            SetStatus(Ellipsize(ToAscii(outcome.error), 160), "error");
            RefreshUI();
            return;
        }
        ApplyLayout(std::move(outcome.layout), outcome.partNames, false);
        SetViewMode(ViewMode::Plates);
        FrameView(true);
        auto const plateCount = _layout.plates.size();
        SetStatus(std::string(_layout.layFlat ? "Laid the parts flat on " : "Put the parts as modeled on ") +
                      std::to_string(plateCount) + (plateCount == 1 ? " plate" : " plates") + " and saved the 3MF (" +
                      FormatSeconds(outcome.splitSeconds) + ").",
                  "ok");
        return;
    }

    if (outcome.success == false)
    {
        MFA_LOG_WARN("%s", outcome.error.c_str());
        SetStatus(Ellipsize(ToAscii(outcome.error), 160), "error");
        RefreshUI();
        return;
    }

    MFA_LOG_INFO("Split %s into %zu parts (%zu colors) in %.1f s: %s", sourcePath.c_str(), outcome.partCount,
                 outcome.colorCount, outcome.splitSeconds, outcome.outputPath.c_str());

    _splitSummary = SplitSummary{
        .valid = true,
        .outputPath = outcome.outputPath,
        .sourcePath = sourcePath,
        .colorSource = outcome.colorSource,
        .colorCount = outcome.colorCount,
        .partCount = outcome.partCount,
        .pegCount = outcome.pegCount,
        .warnings = outcome.warnings,
        .seconds = outcome.splitSeconds,
    };

    auto const &mesh = outcome.model.mesh;
    ShowModel(mesh,
              ModelInfo{
                  .path = outcome.outputPath,
                  .format = "3MF (split)",
                  .units = mesh.units,
                  .sourceVertexCount = mesh.sourceVertexCount,
                  .triangleCount = mesh.triangleCount,
                  .boundsMin = mesh.boundsMin,
                  .boundsMax = mesh.boundsMax,
                  .volume = mesh.volume,
                  .colorSource = mesh.colorSource,
                  .colorCount = mesh.colorCount,
                  .loadSeconds = outcome.loadSeconds,
                  .isSplitResult = true,
              });
    _splitResult = std::move(outcome.result);
    ApplyLayout(std::move(outcome.layout), outcome.partNames, true);
    // Show the plates the 3MF prints on; the assembled view starts slightly exploded so the parts read as separate
    // pieces.
    SetExplodeStep(2);
    SetViewMode(ViewMode::Plates);
    auto const plateText = HasPlates() ? ", " + std::to_string(_layout.plates.size()) +
            (_layout.plates.size() == 1 ? " plate" : " plates")
                                       : std::string{};
    SetStatus("Split into " + std::to_string(outcome.partCount) + (outcome.partCount == 1 ? " part (" : " parts (") +
                  std::to_string(outcome.colorCount) + (outcome.colorCount == 1 ? " color" : " colors") + plateText +
                  ") in " + FormatSeconds(outcome.splitSeconds) + ".",
              "ok");
    for (auto const &warning : _layout.warnings)
    {
        MFA_LOG_WARN("Layout: %s", warning.c_str());
    }
}

//======================================================================================================================

void GuiApp::SaveSplitAs()
{
    // While a relayout runs the file is being rewritten.
    if (_splitSummary.valid == false || IsSplitRunning())
    {
        return;
    }
#if defined(_WIN32)
    // Suggest <source stem>_split.3mf next to the source file.
    auto const suggested = std::filesystem::u8path(_splitSummary.outputPath).filename().wstring();
    std::array<wchar_t, 4096> fileName{};
    std::copy_n(suggested.c_str(), std::min(suggested.size(), fileName.size() - 1), fileName.begin());
    auto const initialDirectory = std::filesystem::u8path(_splitSummary.sourcePath).parent_path().wstring();

    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = MainWindowHandle();
    dialog.lpstrFilter = L"3MF (*.3mf)\0*.3mf\0";
    dialog.lpstrDefExt = L"3mf";
    dialog.lpstrFile = fileName.data();
    dialog.nMaxFile = static_cast<DWORD>(fileName.size());
    dialog.lpstrInitialDir = initialDirectory.empty() ? nullptr : initialDirectory.c_str();
    dialog.lpstrTitle = L"Save split model";
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&dialog) == FALSE)
    {
        return;
    }

    // CopyFileW, not std::filesystem::copy_file: MinGW's libstdc++ refuses to replace an existing file even with
    // overwrite_existing ("File exists"), and the dialog has already asked whether to replace it.
    auto const source = std::filesystem::u8path(_splitSummary.outputPath).wstring();
    if (CopyFileW(source.c_str(), fileName.data(), FALSE) == FALSE)
    {
        auto const code = static_cast<int>(GetLastError());
        auto const reason = code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION
            ? std::string("the file is open in another program (close it in the slicer and save again)")
            : std::system_category().message(code);
        SetStatus("Could not save: " + ToAscii(reason), "error");
        return;
    }
    SetStatus("Saved " + Ellipsize(FileNameOf(WideToUtf8(fileName.data())), 40) + ".", "ok");
#else
    auto const source = std::filesystem::path(_splitSummary.outputPath);
    std::string path{};
    if (AskForFile("Save split model",
                   (std::filesystem::path(_splitSummary.sourcePath).parent_path() / source.filename()).string(),
                   path) == false)
    {
        SetStatus("The split is at " + ToAscii(_splitSummary.outputPath), "ok");
        return;
    }
    if (path.empty())
    {
        return;
    }
    if (std::filesystem::path(path).extension().empty())
    {
        path += ".3mf";
    }
    std::error_code error{};
    std::filesystem::copy_file(source, path, std::filesystem::copy_options::overwrite_existing, error);
    if (error)
    {
        SetStatus("Could not save: " + ToAscii(error.message()), "error");
        return;
    }
    SetStatus("Saved " + Ellipsize(FileNameOf(path), 40) + ".", "ok");
#endif
}

//======================================================================================================================

void GuiApp::SelectPart(int const index)
{
    auto const selected = (index >= 0 && index < static_cast<int>(_parts.size())) ? index : -1;
    if (selected == _selected)
    {
        return;
    }
    _selected = selected;
    if (_selected < 0)
    {
        if (_isolate)
        {
            _isolate = false;
            FrameView(true);
        }
    }
    else if (_isolate)
    {
        FrameView(true);
    }
    _instancesDirty = true;
    RefreshUI();
}

//======================================================================================================================

void GuiApp::StepSelection(int const step)
{
    auto const count = static_cast<int>(_parts.size());
    if (count == 0)
    {
        return;
    }
    if (_selected < 0)
    {
        SelectPart(step > 0 ? 0 : count - 1);
        return;
    }
    SelectPart(((_selected + step) % count + count) % count);
}

//======================================================================================================================

void GuiApp::TogglePartVisibility(int const index)
{
    if (index < 0 || index >= static_cast<int>(_parts.size()))
    {
        return;
    }
    _parts[index].visible = !_parts[index].visible;
    RefreshUI();
}

//======================================================================================================================

void GuiApp::ToggleIsolate()
{
    if (_selected < 0)
    {
        return;
    }
    _isolate = !_isolate;
    FrameView(true);
    _instancesDirty = true;
    RefreshUI();
}

//======================================================================================================================

void GuiApp::ShowAllParts()
{
    for (auto &part : _parts)
    {
        part.visible = true;
    }
    if (_isolate)
    {
        _isolate = false;
        FrameView(true);
        _instancesDirty = true;
    }
    RefreshUI();
}

//======================================================================================================================

void GuiApp::ApplyLayout(mfa::split::Layout layout, std::vector<std::string> const &partNames,
                         bool const fileHasLayout)
{
    _layout = std::move(layout);

    // Shown parts are matched to layout entries by name (RRGGBB_partN is unique in a split).
    std::unordered_map<std::string, size_t> entryOfName{};
    for (size_t entry = 0; entry < partNames.size() && entry < _layout.placements.size(); ++entry)
    {
        entryOfName.emplace(partNames[entry], entry);
    }
    if (fileHasLayout || _fileToModel.size() != _parts.size())
    {
        _fileToModel.assign(_parts.size(), glm::mat4{1.0f});
    }
    _modelToPlate.assign(_parts.size(), glm::mat4{1.0f});
    std::vector<int> partOfEntry(_layout.placements.size(), -1);
    for (size_t i = 0; i < _parts.size(); ++i)
    {
        auto const found = entryOfName.find(_parts[i].part.name);
        if (found == entryOfName.end())
        {
            MFA_LOG_WARN("Layout: no placement for part %s", _parts[i].part.name.c_str());
            continue;
        }
        auto const placement = PlacementMatrix(_layout.placements[found->second]);
        if (fileHasLayout)
        {
            // The file holds the part where this layout put it.
            _fileToModel[i] = glm::inverse(placement);
        }
        _modelToPlate[i] = placement;
        partOfEntry[found->second] = static_cast<int>(i);
    }

    // Each plate is tinted with the color of the parts on it.
    _plateColors.assign(_layout.plates.size(), PlateColor);
    for (size_t plate = 0; plate < _layout.plates.size(); ++plate)
    {
        for (auto const entry : _layout.plates[plate].parts)
        {
            if (entry < partOfEntry.size() && partOfEntry[entry] >= 0)
            {
                _plateColors[plate] = _parts[static_cast<size_t>(partOfEntry[entry])].color;
                break;
            }
        }
    }
    if (_layout.mode == mfa::split::LayoutMode::Plates)
    {
        _splitSettings.layFlat = _layout.layFlat;
    }
    if (HasPlates() == false)
    {
        _viewMode = ViewMode::Assembled;
    }
    UploadMaterials();
    _instancesDirty = true;
    RefreshUI();
}

//======================================================================================================================

bool GuiApp::HasPlates() const
{
    return _model.isSplitResult && _layout.mode == mfa::split::LayoutMode::Plates && _layout.plates.empty() == false &&
        _fileToModel.size() == _parts.size() && _modelToPlate.size() == _parts.size();
}

//======================================================================================================================

bool GuiApp::ShowsPlates() const { return HasPlates() && _viewMode == ViewMode::Plates && _isolate == false; }

//======================================================================================================================

void GuiApp::SetViewMode(ViewMode const mode)
{
    auto const next = HasPlates() ? mode : ViewMode::Assembled;
    if (next == _viewMode)
    {
        return;
    }
    _viewMode = next;
    _instancesDirty = true;
    FrameView(true);
    RefreshUI();
}

//======================================================================================================================

void GuiApp::ToggleLayFlat()
{
    if (IsBusy())
    {
        return;
    }
    _splitSettings.layFlat = !_splitSettings.layFlat;
    // A shown split is laid out again right away; otherwise this is a setting for the next split.
    if (_splitResult != nullptr && HasPlates())
    {
        mfa::split::LayoutOptions options{};
        options.layFlat = _splitSettings.layFlat;
        _splitJobIsRelayout = true;
        _splitJob = SplitJob::StartRelayout(_splitResult, options);
    }
    RefreshUI();
}

//======================================================================================================================

glm::mat4 GuiApp::PartMatrix(size_t const index) const
{
    if (index >= _fileToModel.size() || index >= _modelToPlate.size())
    {
        return glm::mat4{1.0f};
    }
    return _viewMode == ViewMode::Plates && HasPlates() ? _modelToPlate[index] * _fileToModel[index]
                                                        : _fileToModel[index];
}

//======================================================================================================================

void GuiApp::SetExplodeStep(int const step)
{
    if (HasPlates() && _viewMode == ViewMode::Plates)
    {
        return; // explode is for the assembled view
    }
    auto const clamped = std::clamp(step, 0, static_cast<int>(ExplodeSteps.size()) - 1);
    if (clamped == _explodeStep)
    {
        return;
    }
    _explodeStep = clamped;
    _instancesDirty = true;
    RefreshUI();
}

//======================================================================================================================

void GuiApp::RefreshUI()
{
    auto &web = *_webView;
    auto const running = IsSplitRunning();
    auto const busy = IsBusy();

    // File and geometry ------------------------------------------------------------------------------------------
    if (_hasModel)
    {
        web.SetTextById("file-name", Ellipsize(FileNameOf(_model.path), 26).c_str());
        web.SetTextById("file-format", _model.format.c_str());
        web.SetTextById("stat-load", FormatFloat("%.2f s", _model.loadSeconds).c_str());
        web.SetTextById("stat-parts", FormatCount(_parts.size()).c_str());
        web.SetTextById("stat-vertices", FormatCount(_model.sourceVertexCount).c_str());
        web.SetTextById("stat-triangles", FormatCount(_model.triangleCount).c_str());
        web.SetTextById("stat-volume", FormatVolume(_model.volume, _model.units).c_str());
        web.SetTextById("file-colors",
                        _model.colorCount == 0 ? "none"
                                               : (std::to_string(_model.colorCount) + " (" +
                                                  Ellipsize(ToAscii(_model.colorSource), 18) + ")")
                                                     .c_str());
        web.SetTextById("stat-size", FormatSize(_model.boundsMax - _model.boundsMin, _model.units).c_str());
    }
    SetClass("drop-hint", "hidden", _hasModel);

    // Split ------------------------------------------------------------------------------------------------------
    web.SetTextById("split-resolution", std::to_string(_splitSettings.resolution).c_str());
    web.SetTextById("split-smoothing", FormatFloat("%.1f", _splitSettings.wallSmoothing).c_str());
    web.SetTextById("btn-refine", _splitSettings.refine ? "On" : "Off");
    SetClass("btn-refine", "on", _splitSettings.refine);
    web.SetTextById("split-clearance",
                    _splitSettings.clearance > 0.0 ? FormatFloat("%.2f", _splitSettings.clearance).c_str() : "Off");
    web.SetTextById("btn-pegs", _splitSettings.pegs ? "On" : "Off");
    SetClass("btn-pegs", "on", _splitSettings.pegs);
    web.SetTextById("btn-lay-flat", _splitSettings.layFlat ? "On" : "Off");
    SetClass("btn-lay-flat", "on", _splitSettings.layFlat);
    SetClass("btn-lay-flat", "disabled", busy);

    bool const canSplit = busy == false && _splitSourcePath.empty() == false;
    SetClass("btn-split", "disabled", canSplit == false);
    SetClass("btn-open", "disabled", busy);
    SetClass("btn-save", "disabled", running);
    web.SetTextById("btn-split", running && _splitJobIsRelayout == false ? "Splitting..." : "Split by color");

    std::string note{};
    if (running && _splitJobIsRelayout)
    {
        note = _splitSettings.layFlat ? "Laying the parts flat on their plates and saving the 3MF..."
                                      : "Putting the parts back as modeled and saving the 3MF...";
    }
    else if (running)
    {
        note = "Splitting " + Ellipsize(FileNameOf(_splitSourcePath), 28) + ". This can take a few minutes.";
    }
    else if (_splitSourcePath.empty())
    {
        note = "Open a colored or painted 3MF to split it.";
    }
    else
    {
        note = "Splits " + Ellipsize(FileNameOf(_splitSourcePath), 30) + " into one part per color region.";
    }
    web.SetTextById("split-note", note.c_str());

    SetClass("split-results", "hidden", _splitSummary.valid == false);
    SetClass("btn-original", "hidden", _splitSummary.valid == false || _model.isSplitResult == false || busy);
    if (_splitSummary.valid)
    {
        web.SetTextById(
            "split-colors",
            (std::to_string(_splitSummary.colorCount) + " (" + Ellipsize(ToAscii(_splitSummary.colorSource), 18) + ")")
                .c_str());
        web.SetTextById("split-parts", FormatCount(_splitSummary.partCount).c_str());
        web.SetTextById("split-pegs", FormatCount(_splitSummary.pegCount).c_str());
        web.SetTextById("split-time", FormatSeconds(_splitSummary.seconds).c_str());
        std::string plates = "- (not shown)";
        if (HasPlates())
        {
            plates = std::to_string(_layout.plates.size()) + " of " +
                FormatFloat("%.0f", _layout.bed.width) + " x " + FormatFloat("%.0f mm", _layout.bed.depth);
        }
        else if (_model.isSplitResult)
        {
            plates = "1 (assembled)";
        }
        web.SetTextById("split-plates", plates.c_str());
    }

    auto const &warnings = _splitSummary.warnings;
    SetClass("warnings", "hidden", _splitSummary.valid == false || _model.isSplitResult == false || warnings.empty());
    for (size_t row = 0; row < WarningRowCount; ++row)
    {
        // The last row stands for all that do not fit.
        std::string text = row < warnings.size() ? warnings[row] : "";
        if (row + 1 == WarningRowCount && warnings.size() > WarningRowCount)
        {
            text = "... and " + std::to_string(warnings.size() - row) + " more";
        }
        auto const id = "warning-" + std::to_string(row);
        SetClass(id.c_str(), "hidden", text.empty());
        web.SetTextById(id.c_str(), ToAscii(text).c_str());
    }

    // View ---------------------------------------------------------------------------------------------------------
    bool const platesView = HasPlates() && _viewMode == ViewMode::Plates;
    SetClass("view-row", "hidden", HasPlates() == false);
    SetClass("btn-view-plates", "on", platesView);
    SetClass("btn-view-assembled", "on", platesView == false);

    // Parts list -------------------------------------------------------------------------------------------------
    // Explode applies to the assembled view only.
    web.SetTextById("explode-value",
                    platesView ? "-"
                               : FormatFloat("%.0f%%", ExplodeSteps[static_cast<size_t>(_explodeStep)] * 100.0).c_str());
    SetClass("btn-explode-down", "disabled", platesView);
    SetClass("btn-explode-up", "disabled", platesView);
    auto const partCount = static_cast<int>(_parts.size());
    for (int row = 0; row < PartRowCount; ++row)
    {
        auto const suffix = std::to_string(row);
        auto const rowId = "part-" + suffix;
        if (row >= partCount)
        {
            SetClass(rowId.c_str(), "hidden", true);
            continue;
        }
        auto const &part = _parts[row];
        web.SetTextById(("part-name-" + suffix).c_str(), Ellipsize(ToAscii(part.part.name), 20).c_str());
        web.SetTextById(("part-tris-" + suffix).c_str(), FormatCount(part.part.indexCount / 3).c_str());
        web.SetAttributeById(("part-swatch-" + suffix).c_str(), "style",
                             ("background-color: " + ToHexColor(part.color)).c_str());
        SetClass(("part-vis-" + suffix).c_str(), "on", part.visible);
        SetClass(rowId.c_str(), "off", part.visible == false);
        SetClass(rowId.c_str(), "selected", row == _selected);
        SetClass(rowId.c_str(), "hidden", false);
    }
    if (partCount > PartRowCount)
    {
        web.SetTextById(
            "part-more",
            ("+ " + FormatCount(partCount - PartRowCount) + " more: use the arrow keys or Prev / Next").c_str());
    }
    SetClass("part-more", "hidden", partCount <= PartRowCount);

    // Selected part ----------------------------------------------------------------------------------------------
    SetClass("sel-none", "hidden", _selected >= 0);
    SetClass("sel-details", "hidden", _selected < 0);
    SetClass("btn-isolate", "on", _isolate);
    if (_selected >= 0)
    {
        auto const &part = _parts[_selected];
        web.SetTextById("sel-name", Ellipsize(ToAscii(part.part.name), 22).c_str());
        web.SetTextById(
            "sel-index",
            (std::to_string(_selected + 1) + " of " + std::to_string(partCount) + (part.visible ? "" : ", hidden"))
                .c_str());
        web.SetAttributeById("sel-swatch", "style", ("background-color: " + ToHexColor(part.color)).c_str());
        web.SetTextById("sel-color", ToHexColor(part.color).c_str());
        web.SetTextById("sel-tris", FormatCount(part.part.indexCount / 3).c_str());
        web.SetTextById("sel-volume",
                        part.part.hasVolume ? FormatVolume(part.part.volume, _model.units).c_str()
                                            : "- (open color region)");
        web.SetTextById("sel-size", FormatSize(part.part.boundsMax - part.part.boundsMin, _model.units).c_str());
    }
}

//======================================================================================================================

void GuiApp::SetClass(char const *id, char const *className, bool const enabled)
{
    if (enabled)
    {
        _webView->AddClassById(id, className);
    }
    else
    {
        _webView->RemoveClassById(id, className);
    }
}

//======================================================================================================================

void GuiApp::SetStatus(std::string const &text, char const *kind)
{
    _statusText = text;
    _webView->SetTextById("status", text.c_str());
    SetClass("status", "error", std::string_view{kind} == "error");
    SetClass("status", "ok", std::string_view{kind} == "ok");
}

//======================================================================================================================

void GuiApp::FrameView(bool const keepDirection)
{
    // Plates are flat and wide: closer, so the parts on them stay readable.
    auto const distance = ShowsPlates() ? PlatesCameraDistance : DefaultCameraDistance;
    _camera->Frame(glm::vec3{}, keepDirection ? _camera->ViewDirection() : DefaultViewDirection, distance);
}

//======================================================================================================================

void GuiApp::ResetView() { FrameView(false); }

//======================================================================================================================

litehtml::position GuiApp::WindowClip() const
{
    litehtml::position clip{};
    clip.x = 0;
    clip.y = 0;
    clip.width = LogicalDevice::GetWindowWidth();
    clip.height = LogicalDevice::GetWindowHeight();
    return clip;
}

//======================================================================================================================

void GuiApp::RequestScreenshot(std::string path) { _screenshotPath = std::move(path); }

//======================================================================================================================

void GuiApp::RecordScreenshotCopy(RT::CommandRecordState &recordState)
{
    if (_screenshotPath.empty() || _screenshotBuffer != nullptr)
    {
        return;
    }

    auto const &swapChain = _swapChainResource->GetSwapChainImages();
    auto const format = swapChain.swapChainFormat;
    bool const supported = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB ||
        format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB;
    if (supported == false)
    {
        SetStatus("Screenshots are not supported for this swapchain format.", "error");
        _screenshotPath.clear();
        return;
    }

    auto const extent = LogicalDevice::GetSurfaceCapabilities().currentExtent;
    auto const size = static_cast<VkDeviceSize>(extent.width) * extent.height * 4;
    _screenshotBuffer = RB::CreateBuffer(LogicalDevice::GetVkDevice(), LogicalDevice::GetPhysicalDevice(), size,
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    _screenshotExtent = extent;
    _screenshotFormat = format;
    _screenshotPendingPath = std::move(_screenshotPath);
    _screenshotPath.clear();

    auto const image = swapChain.swapChainImages[recordState.imageIndex];
    auto const commandBuffer = recordState.commandBuffer;

    // The display pass leaves the image ready to present; copy it out and put it back.
    VkImageMemoryBarrier toTransfer{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &toTransfer);

    VkBufferImageCopy const region{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageOffset = {0, 0, 0},
        .imageExtent = {extent.width, extent.height, 1},
    };
    vkCmdCopyImageToBuffer(commandBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, _screenshotBuffer->buffer, 1,
                           &region);

    VkImageMemoryBarrier toPresent = toTransfer;
    toPresent.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    toPresent.dstAccessMask = 0;
    toPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkBufferMemoryBarrier const toHost{
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = _screenshotBuffer->buffer,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
    };
    vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &toHost,
                         1, &toPresent);
}

//======================================================================================================================

void GuiApp::WriteScreenshot()
{
    LogicalDevice::DeviceWaitIdle();

    auto const device = LogicalDevice::GetVkDevice();
    void *mapped = nullptr;
    if (vkMapMemory(device, _screenshotBuffer->memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS)
    {
        auto const width = static_cast<int>(_screenshotExtent.width);
        auto const height = static_cast<int>(_screenshotExtent.height);
        std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
        std::memcpy(pixels.data(), mapped, pixels.size());
        vkUnmapMemory(device, _screenshotBuffer->memory);

        bool const bgra = _screenshotFormat == VK_FORMAT_B8G8R8A8_UNORM || _screenshotFormat == VK_FORMAT_B8G8R8A8_SRGB;
        for (size_t i = 0; i < pixels.size(); i += 4)
        {
            if (bgra)
            {
                std::swap(pixels[i], pixels[i + 2]);
            }
            pixels[i + 3] = 255;
        }
        auto const ok = stbi_write_png(_screenshotPendingPath.c_str(), width, height, 4, pixels.data(), width * 4) != 0;
        MFA_LOG_INFO("Screenshot %s: %s", ok ? "saved" : "failed", _screenshotPendingPath.c_str());
        if (_script.empty())
        {
            SetStatus(std::string(ok ? "Screenshot saved: " : "Could not save ") + FileNameOf(_screenshotPendingPath),
                      ok ? "ok" : "error");
        }
    }
    _screenshotBuffer.reset();
    _screenshotPendingPath.clear();
}

//======================================================================================================================

void GuiApp::RunScriptStep()
{
    if (_scriptWaitsForSplit)
    {
        if (IsSplitRunning())
        {
            return;
        }
        _scriptWaitsForSplit = false;
    }
    if (IsLoading())
    {
        return;
    }
    if (_scriptWaitFrames > 0)
    {
        --_scriptWaitFrames;
        return;
    }
    // A requested screenshot must be taken before the next command changes the view.
    if (_screenshotPath.empty() == false || _screenshotBuffer != nullptr)
    {
        return;
    }
    if (_scriptLine >= _script.size())
    {
        return;
    }

    auto const &line = _script[_scriptLine++];
    MFA_LOG_INFO("script> %s", line.c_str());
    std::istringstream stream{line};
    std::string command{};
    stream >> command;
    std::string argument{};
    std::getline(stream >> std::ws, argument);

    if (command == "open")
    {
        LoadFile(argument);
    }
    else if (command == "click")
    {
        ClickElement(argument);
    }
    else if (command == "key")
    {
        static std::unordered_map<std::string, SDL_Keycode> const keys{{"right", SDLK_RIGHT}, {"left", SDLK_LEFT},
                                                                       {"i", SDLK_i},         {"h", SDLK_h},
                                                                       {"p", SDLK_p},
                                                                       {"esc", SDLK_ESCAPE},  {"f5", SDLK_F5}};
        auto const key = keys.find(argument);
        if (key != keys.end())
        {
            HandleKey(key->second);
        }
        else
        {
            MFA_LOG_WARN("script: unknown key %s", argument.c_str());
        }
    }
    else if (command == "wait")
    {
        _scriptWaitFrames = std::max(std::atoi(argument.c_str()), 0);
    }
    else if (command == "waitsplit")
    {
        _scriptWaitsForSplit = true;
    }
    else if (command == "shot")
    {
        RequestScreenshot(argument);
    }
    else if (command == "dump")
    {
        LogState();
    }
    else if (command == "quit")
    {
        _shouldQuit = true;
    }
    else
    {
        MFA_LOG_WARN("script: unknown command %s", command.c_str());
    }
}

//======================================================================================================================

void GuiApp::ClickElement(std::string const &id)
{
    int x = 0;
    int y = 0;
    if (_webView->GetElementCenterById(id.c_str(), x, y) == false)
    {
        MFA_LOG_WARN("script: no visible element #%s", id.c_str());
        return;
    }
    _mouseX = x;
    _mouseY = y;
    _webView->OnMouseMove(x, y);
    _webView->OnMouseDown(x, y);
    _webView->OnMouseUp(x, y);
}

//======================================================================================================================

void GuiApp::LogState() const
{
    std::string visible{};
    for (auto const &part : _parts)
    {
        visible += part.visible ? '1' : '0';
    }
    MFA_LOG_INFO(
        "state: model=%s parts=%zu selected=%d isolate=%d explode=%.2f visible=%s resolution=%d smoothing=%.1f "
        "refine=%d layFlat=%d clearance=%.2f pegs=%d view=%s plates=%zu splitRunning=%d splitValid=%d status=\"%s\"",
        _hasModel ? FileNameOf(_model.path).c_str() : "-", _parts.size(), _selected, _isolate ? 1 : 0,
        ExplodeSteps[static_cast<size_t>(_explodeStep)], visible.c_str(), _splitSettings.resolution,
        _splitSettings.wallSmoothing, _splitSettings.refine ? 1 : 0, _splitSettings.layFlat ? 1 : 0,
        _splitSettings.clearance, _splitSettings.pegs ? 1 : 0,
        HasPlates() ? (_viewMode == ViewMode::Plates ? "plates" : "assembled") : "model",
        HasPlates() ? _layout.plates.size() : size_t{0}, IsSplitRunning() ? 1 : 0,
        _splitSummary.valid ? 1 : 0, _statusText.c_str());
}

//======================================================================================================================
