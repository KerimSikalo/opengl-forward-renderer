cmake_minimum_required(VERSION 3.26.0)
project(TestApp)

set(CMAKE_CXX_STANDARD 20)

# Test application executable
add_executable(${PROJECT_NAME}
        src/main.cpp
        src/CapturePresetScene.h
        src/CapturePresetScene.cpp
        src/SampleScene.cpp
        src/SolarSystemScene.h
        src/SolarSystemScene.cpp
        src/DioramaScene.h
        src/DioramaScene.cpp
        src/NeonCityScene.h
        src/NeonCityScene.cpp
        src/JapanScene.h
        src/JapanScene.cpp
        src/PbrValidationScene.h
        src/PbrValidationScene.cpp
        src/NormalMapScene.h
        src/NormalMapScene.cpp
        src/IblValidationScene.h
        src/IblValidationScene.cpp
        src/BistroScene.h
        src/BistroScene.cpp
        src/TerrainScene.h
        src/TerrainScene.cpp
        src/ErosionScene.h
        src/ErosionScene.cpp
)

# ── PRS-Project erosion simulation (git submodule) ───────────────────────────
# Renderer-independent library: virtual pipe shallow water + hydraulic erosion.
# Override the path to use a local checkout, e.g.
#   cmake -S . -B build -DPRS_EROSION_DIR=../PRS-Project
set(PRS_EROSION_DIR "${CMAKE_SOURCE_DIR}/external/prs-erosion" CACHE PATH
    "Path to the PRS-Project repository (erosion library)")
if(NOT EXISTS "${PRS_EROSION_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "PRS erosion library not found at '${PRS_EROSION_DIR}'.\n"
        "Run: git submodule update --init --recursive\n"
        "or configure with -DPRS_EROSION_DIR=<path to PRS-Project>.")
endif()
set(PRS_BUILD_APPS  OFF CACHE BOOL "" FORCE)
set(PRS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${PRS_EROSION_DIR}" "${CMAKE_BINARY_DIR}/prs-erosion")
target_link_libraries(${PROJECT_NAME} PRIVATE erosion)

target_link_libraries(${PROJECT_NAME} PRIVATE
        RendererLib
)

# Copy shaders to test app output directory
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/assets"
        "$<TARGET_FILE_DIR:${PROJECT_NAME}>/assets"
        COMMENT "Copying assets to test app output directory"
)
