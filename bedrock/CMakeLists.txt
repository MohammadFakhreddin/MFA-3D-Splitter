add_library(Bedrock STATIC
    BedrockAssert.hpp
    BedrockCommon.hpp
    BedrockLog.hpp
    BedrockLog.cpp
    BedrockPlatforms.hpp
    BedrockString.hpp
    BedrockString.cpp

    # Ported from MFA_Engine_V2 for the gui (engine/, shared/, webview/).
    BedrockSignal.hpp
    BedrockSignalTypes.hpp
    BedrockMemory.hpp
    BedrockFile.hpp
    BedrockFile.cpp
    BedrockPath.hpp
    BedrockPath.cpp
    BedrockMath.hpp
    BedrockMath.cpp
    BedrockRotation.hpp
    BedrockRotation.cpp
    BedrockDeffer.hpp
    BedrockDeffer.cpp
)

target_include_directories(Bedrock PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# glm is header-only; its target is defined just before bedrock in the root CMakeLists.
target_link_libraries(Bedrock PUBLIC glm)
# mfa::Path resolves assets relative to this folder (overridable by ./asset_dir.txt).
target_compile_definitions(Bedrock PRIVATE "ASSET_DIR=${PROJECT_SOURCE_DIR}/assets")
