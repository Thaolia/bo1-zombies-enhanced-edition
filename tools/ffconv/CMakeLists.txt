# ffconv: retail PC fastfiles -> IWffs zones (docs/PORTING.md, phase 2). A 32-bit Windows tool like the retail
# game, built from WSL with MinGW (tools/ffconv/CMakePresets.json). The preset ffconv-wasm builds the same code for
# the browser installer (tools/webinstaller): wasm32 is a 32-bit target too, compiled through the posix shim. Needs
# python3 with the clang bindings (python3-clang) to generate the layout tables, and the June 2010 DirectX SDK headers
# (-DDXSDK_DIR).
cmake_minimum_required(VERSION 3.21)

find_program(FFCONV_CCACHE ccache)
if(FFCONV_CCACHE)
    set(CMAKE_C_COMPILER_LAUNCHER "${FFCONV_CCACHE}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${FFCONV_CCACHE}")
endif()

project(ffconv C CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "ffconv walks retail zones with the engine's 32-bit structs: build it for a 32-bit target")
endif()

set(CMAKE_CXX_STANDARD 20)
set(REPO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../..")
cmake_path(NORMAL_PATH REPO_DIR)
set(SRC_DIR "${REPO_DIR}/src")
set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/gen")
set(DXSDK_DIR "/mnt/c/SDKs/DXSDK_Jun10/DXSDK" CACHE PATH "June 2010 DirectX SDK root")
find_package(Python3 REQUIRED COMPONENTS Interpreter)

add_custom_command(
    OUTPUT "${GEN_DIR}/ff_layouts.gen.h"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${GEN_DIR}"
    COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/gen/layouts.py" --out "${GEN_DIR}/ff_layouts.gen.h"
            --dxsdk "${DXSDK_DIR}" --depfile "${GEN_DIR}/ff_layouts.gen.d"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gen/layouts.py" "${SRC_DIR}/database/db_load.cpp"
    DEPFILE "${GEN_DIR}/ff_layouts.gen.d"
    COMMENT "Generating the 32/64-bit layout tables")
add_custom_command(
    OUTPUT "${GEN_DIR}/db_load_ffconv.cpp"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${GEN_DIR}"
    COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/gen/transform_db_load.py"
            "${SRC_DIR}/database/db_load.cpp" "${GEN_DIR}/db_load_ffconv.cpp"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gen/transform_db_load.py" "${SRC_DIR}/database/db_load.cpp"
    COMMENT "Hooking ffconv's copy of db_load.cpp")

file(GLOB ZLIB_SOURCES "${SRC_DIR}/zlib/*.c")
set(MOJOSHADER_DIR "${REPO_DIR}/third_party/mojoshader")
set(MOJOSHADER_SOURCES
    "${MOJOSHADER_DIR}/mojoshader.c"
    "${MOJOSHADER_DIR}/mojoshader_common.c"
    "${MOJOSHADER_DIR}/profiles/mojoshader_profile_common.c"
    "${MOJOSHADER_DIR}/profiles/mojoshader_profile_glsl.c")
# Only the GLSL profile is vendored (third_party/mojoshader); the others are compiled out.
set_source_files_properties(${MOJOSHADER_SOURCES} PROPERTIES
    COMPILE_DEFINITIONS "SUPPORT_PROFILE_D3D=0;SUPPORT_PROFILE_BYTECODE=0;SUPPORT_PROFILE_HLSL=0;SUPPORT_PROFILE_GLSL120=0;SUPPORT_PROFILE_GLSLES=0;SUPPORT_PROFILE_GLSLES3=0;SUPPORT_PROFILE_ARB1=0;SUPPORT_PROFILE_ARB1_NV=0;SUPPORT_PROFILE_METAL=0;SUPPORT_PROFILE_SPIRV=0;SUPPORT_PROFILE_GLSPIRV=0"
    COMPILE_OPTIONS "-w")
add_executable(ffconv
    src/ffconv.cpp
    src/ff_glsl.cpp
    src/ff_shaders.cpp
    src/ff_stream.cpp
    src/ff_stubs.cpp
    "${GEN_DIR}/db_load_ffconv.cpp"
    "${GEN_DIR}/ff_layouts.gen.h"
    ${ZLIB_SOURCES}
    ${MOJOSHADER_SOURCES})

# src/database: the copy of db_load.cpp includes its neighbours by relative name.
target_include_directories(ffconv PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${GEN_DIR}" "${REPO_DIR}" "${SRC_DIR}"
    "${SRC_DIR}/libs" "${SRC_DIR}/database" "${MOJOSHADER_DIR}")
target_compile_options(ffconv PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-include "${SRC_DIR}/platform/compat.h">
    $<$<COMPILE_LANG_AND_ID:CXX,GNU>:-Wno-narrowing>
    $<$<COMPILE_LANG_AND_ID:CXX,Clang>:-Wno-c++11-narrowing>)
if(EMSCRIPTEN)
    # As the posix builds compile the engine: Win32 from the shim, the three D3D9 headers copied from the SDK (nothing
    # from Microsoft is committed or published), the SSE intrinsics from emscripten's SIMD headers.
    foreach(FFCONV_DX_HEADER d3d9.h d3d9types.h d3d9caps.h)
        configure_file("${DXSDK_DIR}/Include/${FFCONV_DX_HEADER}" "${CMAKE_BINARY_DIR}/dxsdk/${FFCONV_DX_HEADER}" COPYONLY)
    endforeach()
    target_include_directories(ffconv PRIVATE "${SRC_DIR}/platform/posix/include"
        "${SRC_DIR}/platform/posix/include_cased" "${CMAKE_BINARY_DIR}/dxsdk")
    target_compile_definitions(ffconv PRIVATE BO1_MP BO1_OFFLINE STEAM_API_NODLL __RADINEXE__ _GNU_SOURCE)
    target_compile_options(ffconv PRIVATE -msimd128 -msse2)
    # The retail structs this build walks zones with must be the i686 ones the tables were generated from; the
    # generated header's static_asserts check the root types, this checks every streamed type.
    add_custom_command(
        OUTPUT "${GEN_DIR}/wasm32_layouts.stamp"
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/gen/layouts.py" --check-wasm32
                --emscripten-sysroot "${EMSCRIPTEN_SYSROOT}" --dxsdk "${DXSDK_DIR}"
                --posix-dxsdk "${CMAKE_BINARY_DIR}/dxsdk" --stamp "${GEN_DIR}/wasm32_layouts.stamp"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/gen/layouts.py" "${SRC_DIR}/database/db_load.cpp"
        COMMENT "Checking the wasm32 layouts against i686")
    target_sources(ffconv PRIVATE "${GEN_DIR}/wasm32_layouts.stamp")
    # A module the installer's worker drives through the ffconv_* exports (ffconv.cpp); zones are read through
    # WORKERFS (the File objects, no copy) and written to MEMFS. Large zones need up to 4 GB, as the exe needs more
    # than 2 GB. NODEFS lets tests/webinstaller run it under Node on a real install.
    set_target_properties(ffconv PROPERTIES SUFFIX ".mjs")
    target_link_options(ffconv PRIVATE -sMODULARIZE=1 -sEXPORT_ES6=1 -sENVIRONMENT=worker,node -sINVOKE_RUN=0
        -sEXIT_RUNTIME=0 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=16MB -sFORCE_FILESYSTEM=1
        -lworkerfs.js -lnodefs.js "-sEXPORTED_RUNTIME_METHODS=FS,WORKERFS,NODEFS,ccall,cwrap,HEAP8"
        "-sEXPORTED_FUNCTIONS=_main,_ffconv_is_zombie_zone,_ffconv_convert_zone,_ffconv_write_pack")
else()
    # The same dialect and defines as the engine's GNU builds (and as layouts.py's parse).
    target_compile_definitions(ffconv PRIVATE WIN32 _CONSOLE BO1_MP BO1_OFFLINE)
    target_compile_options(ffconv PRIVATE -mms-bitfields "SHELL:-idirafter \"${DXSDK_DIR}/Include\"")
    # MOJOSHADER_printFloat writes the shader constants: under x87 extended precision it truncates some of them
    # (1e-8 came out 0.000000009). With SSE math it gives the IEEE result every other target gives (x86-64, AArch64,
    # the installer's wasm), so every pack carries the same constants.
    set_property(SOURCE ${MOJOSHADER_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -msse2 -mfpmath=sse)
    # Runs on any Windows PC without MinGW's DLLs; large zones need more than 2 GB of address space.
    target_link_options(ffconv PRIVATE -static -Wl,--large-address-aware)
endif()
