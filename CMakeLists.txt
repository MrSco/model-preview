cmake_minimum_required(VERSION 3.20)
# The one place the version is set: the installer reads it back from ModelPreview.dll.
project(ModelPreview VERSION 1.5.0 LANGUAGES C CXX RC)
set(MP_VERSION_DEFS MP_VER_MAJOR=${PROJECT_VERSION_MAJOR} MP_VER_MINOR=${PROJECT_VERSION_MINOR}
    MP_VER_PATCH=${PROJECT_VERSION_PATCH} MP_VERSION_STR=${PROJECT_VERSION})

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: the DLL loads into Explorer's host processes and should not depend on a runtime install.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
add_compile_options(/W3 /utf-8 "$<$<COMPILE_LANGUAGE:CXX>:/EHsc;/permissive->")

# Tests: ctest --test-dir build. MP_ASAN builds everything with AddressSanitizer; MP_FUZZ adds fuzz_load.
option(MP_ASAN "Build with AddressSanitizer" OFF)
option(MP_FUZZ "Build the libFuzzer target (implies MP_ASAN)" OFF)
if(MP_FUZZ)
    set(MP_ASAN ON)
endif()
if(MP_ASAN)
    add_compile_options(/fsanitize=address /Zi)
    add_link_options(/DEBUG /INCREMENTAL:NO)
endif()

# Readers shared by the preview handler and StepMesher. cgltf (glTF) and ufbx (FBX) are MIT-licensed
# single-file libraries kept in src/vendor.
set(MP_READERS src/core/zip.cpp src/core/loaders.cpp src/core/threemf.cpp src/core/formats.cpp src/core/fbx.cpp
    src/vendor/ufbx/ufbx.c)
add_library(core STATIC ${MP_READERS} src/core/render.cpp src/core/textures.cpp)
target_link_libraries(core PUBLIC windowscodecs shlwapi ole32)

# The GPU renderer. Its shaders are compiled here, by the Windows SDK's compiler, not on the user's PC.
file(GLOB _fxc "C:/Program Files (x86)/Windows Kits/10/bin/*/x64/fxc.exe")
find_program(FXC fxc HINTS ENV WindowsSdkVerBinPath PATH_SUFFIXES x64)
if(NOT FXC AND _fxc)
    list(GET _fxc -1 _last)
    set(FXC "${_last}" CACHE FILEPATH "HLSL compiler" FORCE)
endif()
if(NOT FXC)
    message(FATAL_ERROR "fxc.exe not found: install the Windows SDK")
endif()
set(_shaders "")
foreach(_s MeshVS MeshPS FullVS FilterPS)
    string(REGEX MATCH "..$" _stage ${_s})
    string(TOLOWER ${_stage} _stage)
    set(_h "${CMAKE_BINARY_DIR}/shaders/${_s}.h")
    add_custom_command(OUTPUT "${_h}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/shaders"
        COMMAND "${FXC}" /nologo /O3 /WX /T ${_stage}_5_0 /E ${_s} /Fh "${_h}" "${CMAKE_SOURCE_DIR}/src/gpu/shaders.hlsl"
        DEPENDS src/gpu/shaders.hlsl VERBATIM)
    list(APPEND _shaders "${_h}")
endforeach()
add_library(gpu STATIC src/gpu/gpu.cpp ${_shaders})
target_include_directories(gpu PRIVATE "${CMAKE_BINARY_DIR}/shaders")
target_link_libraries(gpu PUBLIC core)

add_library(ModelPreview SHARED
    src/shell/dll.cpp
    src/shell/preview.cpp
    src/shell/thumbnail.cpp
    src/shell/model_source.cpp
    src/shell/exports.def
    src/shell/version.rc)
target_compile_definitions(ModelPreview PRIVATE ${MP_VERSION_DEFS})
target_link_libraries(ModelPreview PRIVATE gpu core shlwapi windowscodecs ole32 uuid shell32 gdi32 user32)

# The viewer: hosts the preview handler in its own window, so it can be the app files open with.
add_executable(ModelPreviewApp WIN32 src/app/viewer.cpp src/app/viewer.rc)
set_target_properties(ModelPreviewApp PROPERTIES OUTPUT_NAME ModelPreview)
target_compile_definitions(ModelPreviewApp PRIVATE ${MP_VERSION_DEFS} MP_VIEWER)
target_link_libraries(ModelPreviewApp PRIVATE shlwapi ole32 uuid shell32 gdi32 user32 dwmapi version)

add_executable(modelrender src/tools/render_cli.cpp src/shell/model_source.cpp)
target_link_libraries(modelrender PRIVATE gpu core shlwapi windowscodecs ole32 uuid shell32)

add_executable(previewhost src/tools/preview_host.cpp)
target_link_libraries(previewhost PRIVATE shlwapi windowscodecs ole32 uuid shell32 gdi32 user32)

# STEP support: a separate mesher process linked against OpenCascade (see README).
set(OCCT_ROOT "" CACHE PATH "OpenCascade install root containing include/ and lib/ (optional)")
if(OCCT_ROOT)
    file(GLOB_RECURSE _occt_hdr "${OCCT_ROOT}/*/STEPControl_Reader.hxx")
    list(GET _occt_hdr 0 _occt_hdr)
    get_filename_component(OCCT_INCLUDE "${_occt_hdr}" DIRECTORY)
    file(GLOB_RECURSE _occt_kernel "${OCCT_ROOT}/*/TKernel.lib")
    list(GET _occt_kernel 0 _occt_kernel)
    get_filename_component(OCCT_LIBDIR "${_occt_kernel}" DIRECTORY)
    message(STATUS "OpenCascade headers: ${OCCT_INCLUDE}")
    message(STATUS "OpenCascade libs:    ${OCCT_LIBDIR}")

    add_executable(StepMesher src/stepmesher/main.cpp ${MP_READERS} src/shell/version.rc)
    target_compile_definitions(StepMesher PRIVATE ${MP_VERSION_DEFS} MP_STEPMESHER)
    target_include_directories(StepMesher PRIVATE "${OCCT_INCLUDE}")
    target_link_directories(StepMesher PRIVATE "${OCCT_LIBDIR}")
    # OpenCascade's DLLs use the dynamic CRT.
    set_property(TARGET StepMesher PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    target_link_libraries(StepMesher PRIVATE
        TKDESTEP TKDEIGES TKRWMesh TKXCAF TKLCAF TKCAF TKCDF TKVCAF TKV3d TKService TKXSBase TKShHealing TKMesh
        TKTopAlgo TKGeomAlgo TKBRep TKGeomBase TKG3d TKG2d TKMath TKernel TKDE)
endif()

enable_testing()
add_executable(hostile tests/hostile.cpp)
target_link_libraries(hostile PRIVATE core psapi)
file(STRINGS tests/hostile.cpp _cases REGEX "^        {\"[a-z0-9_]+\", \\[")
foreach(_line IN LISTS _cases ITEMS "{\"mesh_cache_lies\"")
    string(REGEX REPLACE "^ *{\"([a-z0-9_]+)\".*" "\\1" _case "${_line}")
    add_test(NAME ${_case} COMMAND hostile ${_case})
    set_tests_properties(${_case} PROPERTIES TIMEOUT 25)
endforeach()
# The GPU renderer must draw what the CPU renderer draws.
foreach(_p docs/demo/gear.stl docs/demo/vase.3mf tests/models/picture_cube.glb)
    get_filename_component(_m ${_p} NAME)
    add_test(NAME gpu_${_m} COMMAND modelrender --compare ${CMAKE_SOURCE_DIR}/${_p})
    set_tests_properties(gpu_${_m} PROPERTIES TIMEOUT 60)
endforeach()
if(MP_FUZZ)
    # Coverage feedback has to be compiled into the readers themselves.
    add_executable(fuzz_load tests/fuzz.cpp ${MP_READERS} src/core/render.cpp src/core/textures.cpp)
    target_link_libraries(fuzz_load PRIVATE windowscodecs shlwapi ole32)
    target_compile_options(fuzz_load PRIVATE /fsanitize=fuzzer)
endif()
