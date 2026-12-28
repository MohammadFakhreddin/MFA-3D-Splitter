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

target_link_libraries(${EXECUTABLE} mfa::render mfa::shared mfa::webview)
target_link_libraries(${EXECUTABLE} lib3mf)
# The cli's color split pipeline (executables/cli/split), run from the Split by color button.
target_link_libraries(${EXECUTABLE} MfaSplit)

if(WIN32)
    # GetOpenFileNameW for the Open... button.
    target_link_libraries(${EXECUTABLE} comdlg32)
endif()

########################################
