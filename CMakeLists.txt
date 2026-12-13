cmake_minimum_required(VERSION 3.16)
project(MW_GROUNDCOVER_GENERATOR VERSION 0.6.17)

set(Boost_USE_STATIC_LIBS ON)
set(wxWidgets_USE_STATIC ON)

# Remove CMAKE warnings: https://stackoverflow.com/questions/79146083/finding-boost-without-cmake-find-module-cmp0167
if(POLICY CMP0167)
    cmake_policy(SET CMP0167 NEW)
endif()

find_package(wxWidgets COMPONENTS core base REQUIRED)
include("${wxWidgets_USE_FILE}")

find_package(Boost COMPONENTS program_options REQUIRED)
include_directories(${Boost_INCLUDE_DIRS})

find_package(spdlog REQUIRED)
find_package(xxHash CONFIG REQUIRED)

include_directories(${MW_GROUNDCOVER_GENERATOR_SOURCE_DIR}/src)

configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Version.h.in
        ${CMAKE_CURRENT_BINARY_DIR}/Version.h
)
include_directories(${CMAKE_CURRENT_BINARY_DIR})

FILE(GLOB sources
        ${MW_GROUNDCOVER_GENERATOR_SOURCE_DIR}/src/logic/*.cpp
        ${MW_GROUNDCOVER_GENERATOR_SOURCE_DIR}/src/math/*.cpp
        ${MW_GROUNDCOVER_GENERATOR_SOURCE_DIR}/src/esp/*.cpp)

FILE(GLOB gui_sources ${MW_GROUNDCOVER_GENERATOR_SOURCE_DIR}/src/gui/*.cpp)
FILE(GLOB cli_sources ${MW_GROUNDCOVER_GENERATOR_SOURCE_DIR}/src/cli/*.cpp)

IF (WIN32)
    if (MSVC)
        # Set the target runtime property rather than appending /MT: Visual
        # Studio generators otherwise append their default /MD afterwards.
        # This matches the x64-windows-static dependency triplet for all targets.
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    add_executable(MWGroundcoverGenerator WIN32 ${sources} ${gui_sources})
ELSEIF (APPLE)
    # I never got this to work correctly:
    # - The binary in the bundle seems to not have the executable bit set
    # - The bundle isn't signed? Maybe? (xattr -d com.apple.quarantine MWGroundcoverGenerator.app) allows it to work
    add_executable(MWGroundcoverGenerator MACOSX_BUNDLE ${sources} ${gui_sources})
    set_target_properties(MWGroundcoverGenerator PROPERTIES
            BUNDLE True
            MACOSX_BUNDLE_BUNDLE_NAME MWGroundcoverGenerator
            MACOSX_BUNDLE_BUNDLE_VERSION ${CMAKE_PROJECT_VERSION}
            MACOSX_BUNDLE_GUI_IDENTIFIER com.jacobessex.identifier.MWGroundcoverGenerator
            MACOSX_BUNDLE_SHORT_VERSION_STRING ${CMAKE_PROJECT_VERSION}
    )
ELSE ()
    add_executable(MWGroundcoverGenerator ${sources} ${gui_sources})
ENDIF()

add_executable(MWGroundcoverGeneratorCLI ${sources} ${cli_sources})

target_compile_features(MWGroundcoverGenerator PRIVATE cxx_std_20)
target_compile_features(MWGroundcoverGeneratorCLI PRIVATE cxx_std_20)

target_link_libraries(MWGroundcoverGenerator ${wxWidgets_LIBRARIES} spdlog::spdlog_header_only xxHash::xxhash)
target_link_libraries(MWGroundcoverGeneratorCLI spdlog::spdlog_header_only ${Boost_LIBRARIES} xxHash::xxhash)

enable_testing()


add_executable(MWGroundcoverUnicodePathTest
        UnicodePathRegression.cpp
        src/logic/SolidAssets.cpp
        src/logic/SolidGeometry.cpp
        src/logic/GameConfiguration.cpp)
target_compile_features(MWGroundcoverUnicodePathTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverUnicodePathTest spdlog::spdlog_header_only xxHash::xxhash)

add_executable(MWGroundcoverArchitectureTest
        ArchitectureClearanceRegression.cpp
        src/logic/SolidGeometry.cpp
        src/logic/Lawnmower.cpp
        src/esp/ContainerMetadata.cpp
        src/esp/StaticModelMetadata.cpp)
target_compile_features(MWGroundcoverArchitectureTest PRIVATE cxx_std_20)
add_test(NAME ArchitectureClearanceRegression COMMAND MWGroundcoverArchitectureTest)

# Optional end-to-end synthetic ESP/NIF fixture runner.
add_executable(MWGroundcoverArchitectureSmoke EXCLUDE_FROM_ALL
        tests/ArchitectureGeneratorSmoke.cpp ${sources})
target_compile_features(MWGroundcoverArchitectureSmoke PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverArchitectureSmoke spdlog::spdlog_header_only xxHash::xxhash)

add_executable(MWGroundcoverCoverageTest
        tests/CoverageConfigRegression.cpp
        src/logic/Configuration.cpp
        src/logic/Lawnmower.cpp
        src/esp/ContainerMetadata.cpp)
target_compile_features(MWGroundcoverCoverageTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverCoverageTest spdlog::spdlog_header_only)
add_test(NAME CoverageConfigRegression COMMAND MWGroundcoverCoverageTest)

find_package(Threads REQUIRED)
target_link_libraries(MWGroundcoverArchitectureSmoke Threads::Threads)
add_executable(MWGroundcoverWriteControlTest tests/WriteControlRegression.cpp)
target_compile_features(MWGroundcoverWriteControlTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverWriteControlTest PRIVATE Threads::Threads)
add_test(NAME WriteControlRegression COMMAND MWGroundcoverWriteControlTest)

add_executable(MWGroundcoverLayoutSeedTest tests/LayoutSeedRegression.cpp)
target_compile_features(MWGroundcoverLayoutSeedTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverLayoutSeedTest PRIVATE Threads::Threads)
add_test(NAME LayoutSeedRegression COMMAND MWGroundcoverLayoutSeedTest)

# Exact-output performance regressions (no game assets required).
target_link_libraries(MWGroundcoverGenerator Threads::Threads)
target_link_libraries(MWGroundcoverGeneratorCLI Threads::Threads)

add_executable(MWGroundcoverGeometryAccelerationTest tests/GeometryAccelerationRegression.cpp src/logic/SolidGeometry.cpp)
target_compile_features(MWGroundcoverGeometryAccelerationTest PRIVATE cxx_std_20)
add_test(NAME GeometryAccelerationRegression COMMAND MWGroundcoverGeometryAccelerationTest)

FILE(GLOB esp_test_sources ${CMAKE_CURRENT_SOURCE_DIR}/src/esp/*.cpp)
add_executable(MWGroundcoverTerrainLookupTest tests/TerrainLookupRegression.cpp ${esp_test_sources} src/math/Util.cpp)
target_compile_features(MWGroundcoverTerrainLookupTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverTerrainLookupTest PRIVATE spdlog::spdlog_header_only Threads::Threads)
add_test(NAME TerrainLookupRegression COMMAND MWGroundcoverTerrainLookupTest)

add_executable(MWGroundcoverSolidAssetCacheTest tests/SolidAssetCacheRegression.cpp
    src/logic/SolidAssets.cpp src/logic/SolidGeometry.cpp src/logic/GameConfiguration.cpp)
target_compile_features(MWGroundcoverSolidAssetCacheTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverSolidAssetCacheTest PRIVATE spdlog::spdlog_header_only xxHash::xxhash Threads::Threads)
add_test(NAME SolidAssetCacheRegression COMMAND MWGroundcoverSolidAssetCacheTest)

add_executable(MWGroundcoverGenerationCacheTest tests/GenerationCacheRegression.cpp)
target_compile_features(MWGroundcoverGenerationCacheTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverGenerationCacheTest PRIVATE xxHash::xxhash Threads::Threads)
add_test(NAME GenerationCacheRegression COMMAND MWGroundcoverGenerationCacheTest)

add_executable(MWGroundcoverParallelWorkTest tests/ParallelWorkRegression.cpp)
target_compile_features(MWGroundcoverParallelWorkTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverParallelWorkTest PRIVATE Threads::Threads)
add_test(NAME ParallelWorkRegression COMMAND MWGroundcoverParallelWorkTest)

add_executable(MWGroundcoverGenerationSnapshotTest tests/GenerationSnapshotRegression.cpp src/logic/Configuration.cpp)
target_compile_features(MWGroundcoverGenerationSnapshotTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverGenerationSnapshotTest PRIVATE spdlog::spdlog_header_only xxHash::xxhash Threads::Threads)
add_test(NAME GenerationSnapshotRegression COMMAND MWGroundcoverGenerationSnapshotTest)

# Startup/input isolation and sequential reader regressions.
add_executable(MWGroundcoverWorldInputsTest tests/WorldInputsRegression.cpp
    src/logic/WorldInputs.cpp src/logic/GameConfiguration.cpp src/logic/LoadOrder.cpp src/logic/PluginImport.cpp
    src/esp/EspReader.cpp src/esp/EspWriter.cpp)
target_compile_features(MWGroundcoverWorldInputsTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverWorldInputsTest PRIVATE spdlog::spdlog_header_only Threads::Threads)
add_test(NAME WorldInputsRegression COMMAND MWGroundcoverWorldInputsTest)

add_executable(MWGroundcoverPlacementModelsTest tests/PlacementModelsRegression.cpp ${esp_test_sources} src/math/Util.cpp)
target_compile_features(MWGroundcoverPlacementModelsTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverPlacementModelsTest PRIVATE spdlog::spdlog_header_only Threads::Threads)
add_test(NAME PlacementModelsRegression COMMAND MWGroundcoverPlacementModelsTest)

add_executable(MWGroundcoverEspReaderTest tests/EspReaderRegression.cpp src/esp/EspReader.cpp src/esp/EspWriter.cpp)
target_compile_features(MWGroundcoverEspReaderTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverEspReaderTest PRIVATE spdlog::spdlog_header_only Threads::Threads)
add_test(NAME EspReaderRegression COMMAND MWGroundcoverEspReaderTest)

add_executable(MWGroundcoverBlockerBaseCacheTest tests/BlockerBaseCacheRegression.cpp src/logic/Lawnmower.cpp src/esp/ContainerMetadata.cpp)
target_compile_features(MWGroundcoverBlockerBaseCacheTest PRIVATE cxx_std_20)
target_link_libraries(MWGroundcoverBlockerBaseCacheTest PRIVATE spdlog::spdlog_header_only Threads::Threads)
add_test(NAME BlockerBaseCacheRegression COMMAND MWGroundcoverBlockerBaseCacheTest)

# Persisted cell results are tied to the implementation that calculated them.
FILE(GLOB_RECURSE generation_cache_inputs CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/*.in")
list(APPEND generation_cache_inputs "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt" "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json")
list(SORT generation_cache_inputs)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${generation_cache_inputs})
set(generation_cache_build_material "${PROJECT_VERSION}|${CMAKE_SYSTEM_NAME}|${CMAKE_SYSTEM_PROCESSOR}|${CMAKE_SIZEOF_VOID_P}|${CMAKE_CXX_COMPILER_ID}|${CMAKE_CXX_COMPILER_VERSION}|${Boost_VERSION}|${CMAKE_MSVC_RUNTIME_LIBRARY}|${CMAKE_CXX_FLAGS}|${CMAKE_CXX_FLAGS_RELEASE}")
foreach(input IN LISTS generation_cache_inputs)
    file(SHA256 "${input}" input_sha256)
    file(RELATIVE_PATH input_name "${CMAKE_CURRENT_SOURCE_DIR}" "${input}")
    string(APPEND generation_cache_build_material "|${input_name}:${input_sha256}")
endforeach()
string(SHA256 MWGC_GENERATION_BUILD_SIGNATURE "${generation_cache_build_material}")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/GenerationCacheVersion.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/GenerationCacheVersion.h" @ONLY)
