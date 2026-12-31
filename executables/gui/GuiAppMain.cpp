#include "BedrockPath.hpp"
#include "GuiApp.hpp"
#include "LogicalDevice.hpp"

#include <SDL2/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>

using namespace mfa;

// The program is usually started from a menu, where nobody sees the log.
static void ShowError(char const *reason)
{
    std::string const text = std::string(reason) +
                             "\n\nThis program needs a graphics driver with Vulkan support."
#if defined(__linux__)
                             "\nOn Debian and Ubuntu it is in the package mesa-vulkan-drivers."
                             "\nThe command \"vulkaninfo --summary\" (package vulkan-tools) lists what is available."
#else
                             "\nPlease install the current driver of your graphics card."
#endif
        ;
    fprintf(stderr, "%s\n", text.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MFA 3D Splitter could not continue", text.c_str(), nullptr);
}

int main(int argc, char *argv[])
{
    // Unbuffered log output, so messages are not lost if the app is closed or crashes.
    setvbuf(stdout, nullptr, _IONBF, 0);

    LogicalDevice::InitParams params{.windowWidth = 1600,
                                     .windowHeight = 900,
                                     .resizable = true,
                                     .fullScreen = false,
                                     .applicationName = "MFA 3D Splitter - Mesh Inspector"};

    std::unique_ptr<LogicalDevice> device{};
    try
    {
        device = LogicalDevice::Init(params);
        auto path = Path::Init();

        // MfaGui [mesh file] [--script commands.txt]
        std::string initialFile{};
        std::string scriptFile{};
        for (int i = 1; i < argc; ++i)
        {
            std::string const arg = argv[i];
            if (arg == "--script" && i + 1 < argc)
            {
                scriptFile = argv[++i];
            }
            else if (initialFile.empty())
            {
                initialFile = arg;
            }
        }
        GuiApp app{initialFile, scriptFile};
        app.Run();
    }
    catch (std::exception const &exception)
    {
        ShowError(exception.what());
        // The graphics state is unknown now, so skip the regular cleanup.
        std::_Exit(EXIT_FAILURE);
    }

    return 0;
}
