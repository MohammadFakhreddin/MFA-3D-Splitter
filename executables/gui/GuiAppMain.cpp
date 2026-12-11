#include "BedrockPath.hpp"
#include "GuiApp.hpp"
#include "LogicalDevice.hpp"

#include <cassert>
#include <cstdio>
#include <string>

using namespace mfa;

int main(int argc, char *argv[])
{
    // Unbuffered log output, so messages are not lost if the app is closed or crashes.
    setvbuf(stdout, nullptr, _IONBF, 0);

    LogicalDevice::InitParams params{.windowWidth = 1600,
                                     .windowHeight = 900,
                                     .resizable = true,
                                     .fullScreen = false,
                                     .applicationName = "MFA 3D Splitter - Mesh Inspector"};

    auto device = LogicalDevice::Init(params);
    assert(device->IsValid() == true);
    {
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

    return 0;
}
