########################################

set(EXECUTABLE "MfaGui")

list(
    APPEND EXECUTABLE_RESOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/GuiAppMain.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/GuiApp.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/GuiApp.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/MeshLoader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/MeshLoader.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/SplitJob.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/SplitJob.hpp"
)

add_executable(${EXECUTABLE} ${EXECUTABLE_RESOURCES})

target_link_libraries(${EXECUTABLE} glm)
target_link_libraries(${EXECUTABLE} Vulkan::Vulkan)
target_link_libraries(${EXECUTABLE} SDL2-static)
target_link_libraries(${EXECUTABLE} LibConfig)
target_link_libraries(${EXECUTABLE} Imgui)
target_link_libraries(${EXECUTABLE} Implot)
target_link_libraries(${EXECUTABLE} Bedrock)
target_link_libraries(${EXECUTABLE} AssetSystem)
target_link_libraries(${EXECUTABLE} EntitySystem)
target_link_libraries(${EXECUTABLE} Importer)
target_link_libraries(${EXECUTABLE} TimeSystem)
target_link_libraries(${EXECUTABLE} JobSystem)
target_link_libraries(${EXECUTABLE} RenderSystem)
target_link_libraries(${EXECUTABLE} Shared)
target_link_libraries(${EXECUTABLE} Webview)
target_link_libraries(${EXECUTABLE} lib3mf)
# The cli's color split pipeline (executables/cli/split), run from the Split by color button.
target_link_libraries(${EXECUTABLE} MfaSplit)

if(WIN32)
    # GetOpenFileNameW for the Open... button.
    target_link_libraries(${EXECUTABLE} comdlg32)
endif()

########################################
