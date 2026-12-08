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
        src/ErosionTextures.h
        src/ErosionTextures.cpp
)

# ── PRS-Project erosion simulation (prebuilt DLL, C API) ─────────────────────
# Only the built package is kept here (include/prs_erosion.h, bin/prs_erosion.dll,
# lib/ import library); the sources live in https://github.com/A1jichF/PRS-Project.
# Override the path to use a fresh local build, e.g.
#   cmake -S . -B build -DPRS_EROSION_SDK=<prefix used for `cmake --install`>
set(PRS_EROSION_SDK "${CMAKE_SOURCE_DIR}/external/prs-erosion" CACHE PATH
    "Folder with the prs_erosion DLL package (include/, bin/, lib/)")
find_library(PRS_EROSION_IMPLIB NAMES prs_erosion libprs_erosion.dll.a
    PATHS "${PRS_EROSION_SDK}/lib" NO_DEFAULT_PATH)
if(NOT EXISTS "${PRS_EROSION_SDK}/include/prs_erosion.h"
   OR NOT EXISTS "${PRS_EROSION_SDK}/bin/prs_erosion.dll"
   OR NOT PRS_EROSION_IMPLIB)
    message(FATAL_ERROR
        "prs_erosion package not found in '${PRS_EROSION_SDK}'.\n"
        "Expected include/prs_erosion.h, bin/prs_erosion.dll and an import library in lib/.")
endif()
add_library(prs_erosion SHARED IMPORTED)
set_target_properties(prs_erosion PROPERTIES
    IMPORTED_LOCATION             "${PRS_EROSION_SDK}/bin/prs_erosion.dll"
    IMPORTED_IMPLIB               "${PRS_EROSION_IMPLIB}"
    INTERFACE_INCLUDE_DIRECTORIES "${PRS_EROSION_SDK}/include")
target_link_libraries(${PROJECT_NAME} PRIVATE prs_erosion)
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${PRS_EROSION_SDK}/bin/prs_erosion.dll"
        "$<TARGET_FILE_DIR:${PROJECT_NAME}>"
        COMMENT "Copying prs_erosion.dll next to TestApp"
)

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

# Offline tool that packs the Poly Haven source maps into assets/textures/erosion
# (see tools/erosion_textures/README.md). Not part of the default build:
#   cmake --build build --target ErosionTexturePack
add_executable(ErosionTexturePack EXCLUDE_FROM_ALL
        ${CMAKE_SOURCE_DIR}/tools/erosion_textures/pack_textures.cpp)
if(TARGET stb)
    target_link_libraries(ErosionTexturePack PRIVATE stb)
else()
    target_include_directories(ErosionTexturePack PRIVATE ${stb_SOURCE_DIR})
endif()
