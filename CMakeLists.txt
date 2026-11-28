cmake_minimum_required(VERSION 3.16)

# ccache wraps every compile when it is installed. The Visual Studio generator ignores compiler launchers, so the
# win32-msvc presets build without it.
find_program(BO1_CCACHE ccache)
if(BO1_CCACHE AND NOT CMAKE_GENERATOR MATCHES "^Visual Studio")
    set(CMAKE_C_COMPILER_LAUNCHER "${BO1_CCACHE}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${BO1_CCACHE}")
endif()

project(BO1Zombies)

set(BIN_NAME "BO1Zombies")

set(CMAKE_CXX_STANDARD 20)

set(SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(TL_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/tl")
set(DW_DIR  "${CMAKE_CURRENT_SOURCE_DIR}/DemonWare")

# OpenBSD lacks some glibc headers (<malloc.h>, <alloca.h>, <ucontext.h>); src/platform/openbsd/include stands in for
# them, for the game and its test programs alike. The OS differences themselves are #if defined(__OpenBSD__) in the
# posix files.
if(CMAKE_SYSTEM_NAME STREQUAL "OpenBSD")
    include_directories("${SRC_DIR}/platform/openbsd/include")
endif()

# BO1_PLATFORM picks the OS layer: win32 (the upstream build), posix (Linux desktop) or switch (devkitA64 + libnx).
# Only win32 builds today; the other two are filled in by the Switch port phases (docs/PORTING.md).
if(NINTENDO_SWITCH)
    set(BO1_PLATFORM "switch")
elseif(WIN32)
    set(BO1_PLATFORM "win32")
else()
    set(BO1_PLATFORM "posix")
endif()
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(BO1_ARCH_64 TRUE)
else()
    set(BO1_ARCH_64 FALSE)
endif()
message(STATUS "BO1: platform=${BO1_PLATFORM} 64-bit=${BO1_ARCH_64} compiler=${CMAKE_CXX_COMPILER_ID}")

include(cmake_files.cmake)

# BO1_OFFLINE builds the solo game without the online services (DemonWare, voice chat) and without the Windows-only
# binary SDKs (Steam, Bink, NVAPI, libvpx). src/platform/stubs/ answers for them the way they behave on a PC with no
# Steam client, no NVIDIA driver and no voice sound device, paths the engine already handles. The movie capture
# (mjpeg, on libvpx), the monkey test harness and Tracy go too. It is always on outside 32-bit win32 (the SDKs are
# 32-bit Windows libraries); there the win32-msvc-offline preset turns it on so the stubs can be played against the
# reference build.
if(BO1_PLATFORM STREQUAL "win32" AND NOT BO1_ARCH_64)
    option(BO1_OFFLINE "Build without online services and Windows-only binary SDKs" OFF)
else()
    set(BO1_OFFLINE ON)
endif()
if(BO1_OFFLINE)
    set_source_files_properties(
        ${DW_DEMONWAREROOT_FILES} ${DW_BDCORE_FILES} ${DW_BDPLATFORM_FILES} ${DW_FILES} ${GROUPVOICE_FILES}
        ${BINKLIB_FILES} ${VPX_FILES} ${MJPEG_FILES} ${MONKEY_FILES} ${TRACY_FILES}
        PROPERTIES HEADER_FILE_ONLY ON)
    target_sources(BO1Zombies PRIVATE ${PLATFORM_STUBS_FILES})
    # The stubs define the Steam and Bink entry points in the exe: their headers must not declare them dllimport.
    target_compile_definitions(BO1Zombies PUBLIC BO1_OFFLINE STEAM_API_NODLL __RADINEXE__)
endif()

# GCC and clang (not clang-cl) get the MSVC-dialect shims in front of every file.
# Narrowing in brace initialisers is only a warning on MSVC, which converts the value; GCC and clang make it an error
# and convert the same way once it is allowed.
if(NOT MSVC)
    target_compile_options(BO1Zombies PRIVATE -include "${SRC_DIR}/platform/compat.h"
        $<$<COMPILE_LANG_AND_ID:CXX,GNU>:-Wno-narrowing>
        $<$<COMPILE_LANG_AND_ID:CXX,Clang>:-Wno-c++11-narrowing>)
    # The decompiled code is x86 machine code written back as C: it reads objects through other types everywhere
    # (*(_DWORD *)&...), its signed arithmetic is the instructions' own (it wraps), and it may test a pointer it has
    # already dereferenced. MSVC never optimises on any of those; GCC and clang must not either.
    target_compile_options(BO1Zombies PRIVATE -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks)
    # MSVC's char is signed. The AArch64 ABI makes it unsigned in GCC and clang, which turns every negative char of
    # the engine (a font glyph's y0, drawing text 256 scaled pixels too low) into a value above 127.
    target_compile_options(BO1Zombies PRIVATE -fsigned-char)
    # Without LTC_SOURCE, libtomcrypt's rand_prime.c calls libtommath's mp_read_unsigned_bin/mp_prime_is_prime through
    # implicit declarations, as the MSVC build does. GCC 14+ and clang 16+ reject those by default.
    set_source_files_properties("${SRC_DIR}/libs/libtomcrypt-1.17/src/math/rand_prime.c"
        PROPERTIES COMPILE_OPTIONS "-Wno-error=implicit-function-declaration")
endif()

# ----- Preprocessor Defines -----
# Common to both Debug and Release
target_compile_definitions(BO1Zombies PUBLIC
    BO1_MP
)
# Debug-only
target_compile_definitions(BO1Zombies PUBLIC $<$<CONFIG:Debug>:_DEBUG>)
if(NOT BO1_OFFLINE)
    target_compile_definitions(BO1Zombies PUBLIC
        $<$<CONFIG:Debug>:TRACY_ENABLE>
        $<$<CONFIG:Debug>:TRACY_ON_DEMAND>
    )
endif()
# Release-only
target_compile_definitions(BO1Zombies PUBLIC
    $<$<CONFIG:Release>:NDEBUG>
)

# ----- Include directories -----
target_include_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/libs")
target_include_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/libs/libtomcrypt-1.17/src/headers")
target_include_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/libs/libtommath-1.0")
target_include_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/libs/libvpx-1.5.0/include")

# Shaders of the program itself go into generated headers (tools/embed_shaders.py): the frontend's upscaler
# (src/gfx_d3d9emu/shaders, docs/RENDERER.md "Upscaling") as GLSL, on the Switch also as DKSH compiled by uam, with
# the Vulkan backend also as SPIR-V, beside the backend's own Present shaders; each backend gets the form its
# shaders.pack has. 32-bit Windows builds neither the D3D9 frontend nor a backend, and needs none of it.
if(NOT (BO1_PLATFORM STREQUAL "win32" AND NOT BO1_ARCH_64))
    find_program(BO1_PYTHON3 NAMES python3 python REQUIRED)
    if(BO1_PLATFORM STREQUAL "switch")
        set(BO1_VULKAN OFF)
    else()
        # The Vulkan backend (docs/VULKAN.md), opt-in at run time: BO1_GFX_BACKEND=vulkan on posix, where GL stays the
        # default; r_mod_gfxApi vulkan on win64, where the system's Direct3D 9 stays the default.
        option(BO1_VULKAN "Build the Vulkan backend" ON)
    endif()
    set(BO1_EMBED_SHADERS "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_shaders.py")
    set(BO1_UPSCALE_SHADERS "${SRC_DIR}/gfx_d3d9emu/shaders")
    set(BO1_UPSCALE_HEADER "${CMAKE_BINARY_DIR}/generated/upscale_shaders.h")
    set(BO1_UPSCALE_FORMS --glsl)
    if(BO1_PLATFORM STREQUAL "switch")
        find_program(BO1_UAM uam REQUIRED HINTS "$ENV{DEVKITPRO}/tools/bin")
        list(APPEND BO1_UPSCALE_FORMS --uam "${BO1_UAM}")
    endif()
    if(BO1_VULKAN)
        # Windows has no glslang of its own: the Khronos release (glslang.exe), unpacked where the DirectX SDK is.
        find_program(BO1_GLSLANG NAMES glslangValidator glslang REQUIRED HINTS "C:/SDKs/glslang-16.6.0/bin")
        list(APPEND BO1_UPSCALE_FORMS --glslang "${BO1_GLSLANG}")
    endif()
    add_custom_command(
        OUTPUT "${BO1_UPSCALE_HEADER}"
        COMMAND "${BO1_PYTHON3}" "${BO1_EMBED_SHADERS}" "${BO1_UPSCALE_HEADER}" --namespace d3d9emu::upscale_shaders
                --macro BO1_UPSCALE ${BO1_UPSCALE_FORMS} "Vs=${BO1_UPSCALE_SHADERS}/fsr1_vs.glsl:vert"
                "Easu=${BO1_UPSCALE_SHADERS}/fsr1_easu.glsl:frag" "Rcas=${BO1_UPSCALE_SHADERS}/fsr1_rcas.glsl:frag"
                "Motion=${BO1_UPSCALE_SHADERS}/temporal_motion.glsl:frag"
                "Reactive=${BO1_UPSCALE_SHADERS}/temporal_reactive.glsl:frag"
                "Downsample=${BO1_UPSCALE_SHADERS}/downsample.glsl:frag"
        DEPENDS "${BO1_EMBED_SHADERS}" "${BO1_UPSCALE_SHADERS}/fsr1_vs.glsl" "${BO1_UPSCALE_SHADERS}/fsr1_easu.glsl"
                "${BO1_UPSCALE_SHADERS}/fsr1_rcas.glsl" "${BO1_UPSCALE_SHADERS}/temporal_motion.glsl"
                "${BO1_UPSCALE_SHADERS}/temporal_reactive.glsl" "${BO1_UPSCALE_SHADERS}/downsample.glsl"
        COMMENT "Embedding the upscaler's shaders"
        VERBATIM)
    list(APPEND GFX_D3D9EMU_FILES "${BO1_UPSCALE_HEADER}")
    set_source_files_properties("${SRC_DIR}/gfx_d3d9emu/d3d9emu_upscale.cpp"
                                "${SRC_DIR}/gfx_d3d9emu/d3d9emu_temporal.cpp" PROPERTIES
                                INCLUDE_DIRECTORIES "${CMAKE_BINARY_DIR}/generated")
    if(BO1_VULKAN)
        set(BO1_VK_SHADERS "${SRC_DIR}/gfx_backend/vulkan/shaders")
        set(BO1_VK_SHADER_HEADER "${CMAKE_BINARY_DIR}/generated/vk_shaders.h")
        add_custom_command(
            OUTPUT "${BO1_VK_SHADER_HEADER}"
            COMMAND "${BO1_PYTHON3}" "${BO1_EMBED_SHADERS}" "${BO1_VK_SHADER_HEADER}" --namespace gb::vulkan::shaders
                    --macro BO1_VK --glslang "${BO1_GLSLANG}" "PresentVs=${BO1_VK_SHADERS}/present_vs.glsl:vert"
                    "PresentFs=${BO1_VK_SHADERS}/present_fs.glsl:frag"
            DEPENDS "${BO1_EMBED_SHADERS}" "${BO1_VK_SHADERS}/present_vs.glsl" "${BO1_VK_SHADERS}/present_fs.glsl"
            COMMENT "Embedding the Vulkan backend's shaders"
            VERBATIM)
        list(APPEND GFX_BACKEND_VULKAN_FILES "${BO1_VK_SHADER_HEADER}")
        set_source_files_properties("${SRC_DIR}/gfx_backend/vulkan/gb_vk.cpp" PROPERTIES
                                    INCLUDE_DIRECTORIES "${CMAKE_BINARY_DIR}/generated;${ARM_ASR_DIR}/include")
        # Arm ASR (docs/VULKAN.md, step 6): built as it comes, its own include paths on its files only. It calls a few
        # Vulkan functions by their global names, which volk's pointers provide (forced include, the loader stays
        # volk's), and wcscpy/wcscmp without <cwchar>, which MSVC's headers bring in on their own. Its warnings are
        # its own.
        list(APPEND GFX_BACKEND_VULKAN_FILES ${GFX_BACKEND_ARM_ASR_FILES})
        set_source_files_properties(${GFX_BACKEND_ARM_ASR_FILES} PROPERTIES
            INCLUDE_DIRECTORIES "${BO1_ARM_ASR_INCLUDE_DIRS}"
            COMPILE_DEFINITIONS "FFXM_FSR;_SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING"
            COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/FIvolk.h;/W0,-include;cwchar;-include;volk.h;-w>")
    endif()
endif()

if(BO1_PLATFORM STREQUAL "win32")
    if(NOT BO1_ARCH_64)
        set(CMAKE_GENERATOR_PLATFORM "WIN32")
    endif()
    # the exe's icon: Explorer, the taskbar and the window classes' LoadIconA(hInstance, 1)
    target_sources(BO1Zombies PRIVATE "${SRC_DIR}/platform/windows/bo1zombies.rc")

    target_compile_definitions(BO1Zombies PUBLIC
        WIN32
        _CONSOLE
        _CRT_SECURE_NO_WARNINGS
        _WINSOCK_NO_DEPRECATED_NO_WARNINGS
    )

    # phys_gjk.cpp specific flag (experimental). /arch:IA32 only exists for 32-bit x86 MSVC.
    if(MSVC AND NOT BO1_ARCH_64)
        set_source_files_properties(
            "${SRC_DIR}/physics/phys_gjk.cpp"
            PROPERTIES
            COMPILE_OPTIONS "/arch:IA32"
        )
    endif()

    # MSVC 19.43 (VS 17.13) hits an internal compiler error (C1001, p2/main.cpp line 255) on rb_draw3d.cpp at
    # /O2 /Ob2. Limiting inlining for that one file avoids it; other compilers keep the default flags.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND MSVC_VERSION EQUAL 1943)
        set_source_files_properties(
            "${SRC_DIR}/gfx_d3d/rb_draw3d.cpp"
            PROPERTIES
            COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:/Ob1>"
        )
    endif()

    # DXSDK_DIR: the June 2010 DirectX SDK root (Include/, Lib/x86/, Lib/x64/). Defaults to its installer's path;
    # pass -DDXSDK_DIR=<dir> to use an extracted copy instead.
    set(DXSDK_DIR "C:/Program Files (x86)/Microsoft DirectX SDK (June 2010)" CACHE PATH "June 2010 DirectX SDK root")
    if(MSVC)
        target_include_directories(BO1Zombies PUBLIC "${DXSDK_DIR}/Include")
    else()
        # MinGW ships its own Windows/DirectX headers; the SDK only fills in the ones it lacks (dxerr.h, xapobase.h).
        target_compile_options(BO1Zombies PRIVATE "SHELL:-idirafter \"${DXSDK_DIR}/Include\"")
    endif()

    # ----- Library directories -----
    if(BO1_ARCH_64)
        target_link_directories(BO1Zombies PUBLIC "${DXSDK_DIR}/Lib/x64")
    else()
        target_link_directories(BO1Zombies PUBLIC "${DXSDK_DIR}/Lib/x86")
    endif()
    target_link_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/libs/libvpx-1.5.0")
    target_link_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/steam/redistributable_bin")
    target_link_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/binklib")
    target_link_directories(BO1Zombies PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/nvapi")

    if(MSVC)
        set(CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE} /MT  /O2 /MP /W3 ${MSVC_WARNING_DISABLES} /permissive")
        set(CMAKE_CXX_FLAGS_DEBUG   "${CMAKE_CXX_FLAGS_DEBUG} /MTd /Od /MP /W3 ${MSVC_WARNING_DISABLES} /permissive")
    endif()

    if (MSVC AND WIN32 AND NOT MSVC_VERSION VERSION_LESS 142)
        target_link_options(BO1Zombies PRIVATE $<$<CONFIG:Debug>:/INCREMENTAL>)
        target_compile_options(BO1Zombies PRIVATE $<$<CONFIG:Debug>:/ZI>)

        set(CMAKE_CXX_FLAGS_DEBUG           "${CMAKE_CXX_FLAGS_DEBUG} /SAFESEH:NO")
        set(CMAKE_EXE_LINKER_FLAGS_DEBUG    "${CMAKE_EXE_LINKER_FLAGS_DEBUG} /SAFESEH:NO")
        set(CMAKE_SHARED_LINKER_FLAGS_DEBUG "${CMAKE_SHARED_LINKER_FLAGS_DEBUG} /SAFESEH:NO")
        set(CMAKE_MODULE_LINKER_FLAGS_DEBUG "${CMAKE_MODULE_LINKER_FLAGS_DEBUG} /SAFESEH:NO")
    endif()

    # ----- Links -----
    # The binary SDKs that src/platform/stubs/ replaces under BO1_OFFLINE
    set(BO1_SDK_LIB "$<NOT:$<BOOL:${BO1_OFFLINE}>>")
    target_link_libraries(BO1Zombies PUBLIC
        $<${BO1_SDK_LIB}:steam_api.lib>
        $<${BO1_SDK_LIB}:binkw32.lib>
        $<${BO1_SDK_LIB}:nvapi.lib>
        d3d9.lib
        ws2_32.lib
        dxguid.lib
        dsound.lib
        winmm.lib
        xinput.lib
        xapobase.lib
        dxerr.lib
        $<${BO1_SDK_LIB}:libvpx.lib>
        # June-2010 DirectX SDK libs (xapobase, dxerr) reference pre-VS2015 CRT
        # symbols (_vsnprintf, etc.) that the modern UCRT no longer exports.
        # legacy_stdio_definitions.lib provides shims so those static libs link.
        legacy_stdio_definitions.lib
    )
    # ----- Debug Links -----
    target_link_libraries(BO1Zombies PUBLIC $<$<CONFIG:Debug>:d3dx9d.lib>)
    # ----- Release Links -----
    target_link_libraries(BO1Zombies PUBLIC $<$<CONFIG:Release>:d3dx9.lib>)
    if(MSVC AND NOT BO1_ARCH_64)
        target_link_options(BO1Zombies PRIVATE /machine:x86)
    endif()

    # ----- Linker Options -----
    # /DYNAMICBASE:NO - Turning this off causes directx to crash "directx has encountered an unrecoverable error".
    # /LARGEADDRESSAWARE - for convenience (4gb)
    # /DEBUG - PDB for both configs
    if(MSVC)
        target_link_options(BO1Zombies PRIVATE /DYNAMICBASE:NO /LARGEADDRESSAWARE /DEBUG)
    endif()

    set_target_properties(BO1Zombies PROPERTIES WIN32_EXECUTABLE TRUE)

    # Set the VS debugger's working directory to the build-output dir for whichever config is active
    set_target_properties(BO1Zombies PROPERTIES
        VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>"
    )

    # Keep the build machine's folder out of the binary: source paths in asserts are trimmed to the project and the
    # PDB is referenced by file name only. /d1trimfile is MSVC-only (clang-cl rejects it).
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" BO1_SOURCE_DIR_NATIVE)
        target_compile_options(BO1Zombies PRIVATE "/d1trimfile:${BO1_SOURCE_DIR_NATIVE}")
    endif()
    if(MSVC)
        target_link_options(BO1Zombies PRIVATE "/PDBALTPATH:%_PDB%")
    endif()

    # win64: the D3D9 frontend (src/gfx_d3d9emu) on the Vulkan backend, chosen with r_mod_gfxApi vulkan
    # (docs/VULKAN.md, step 5); the system's Direct3D 9 stays the default and win32 builds none of it. D3DX stays
    # d3dx9.lib's (d3dx9emu.cpp would collide with it), and Bink is a stub there (BO1_OFFLINE).
    if(BO1_ARCH_64 AND BO1_VULKAN)
        list(REMOVE_ITEM GFX_D3D9EMU_FILES "${SRC_DIR}/gfx_d3d9emu/d3dx9emu.cpp")
        target_sources(BO1Zombies PRIVATE ${GFX_D3D9EMU_FILES} ${GFX_BACKEND_NULL_FILES} ${GFX_BACKEND_VULKAN_FILES}
                       "${SRC_DIR}/platform/windows/win_d3d9host.cpp" "${SRC_DIR}/platform/windows/win_vkhost.cpp"
                       "${SRC_DIR}/platform/windows/win_gfxapi.h")
        target_include_directories(BO1Zombies SYSTEM PRIVATE ${BO1_VULKAN_INCLUDE_DIRS})
        target_compile_definitions(BO1Zombies PRIVATE BO1_WIN_VULKAN)
        # The frontend and the backends call std::min/std::max, which windows.h's macros of the same name break.
        set_property(SOURCE ${GFX_D3D9EMU_FILES} ${GFX_BACKEND_NULL_FILES} ${GFX_BACKEND_VULKAN_FILES}
                     "${SRC_DIR}/platform/windows/win_d3d9host.cpp" "${SRC_DIR}/platform/windows/win_vkhost.cpp"
                     APPEND PROPERTY COMPILE_DEFINITIONS NOMINMAX)
        set_target_properties(BO1Zombies PROPERTIES BO1_GB_VULKAN ON)
        set_source_files_properties("${SRC_DIR}/gfx_backend/gb_backend.cpp" PROPERTIES COMPILE_DEFINITIONS
            "$<$<BOOL:$<TARGET_PROPERTY:BO1_GB_VULKAN>>:BO1_GB_VULKAN>")
    endif()
else()
    # posix / switch: Win32 declarations come from our shim (src/platform/posix/include); the D3D9 ones are copied
    # from the user's DirectX SDK at configure time, so nothing from Microsoft is committed.
    set(DXSDK_DIR "/mnt/c/SDKs/DXSDK_Jun10/DXSDK" CACHE PATH "June 2010 DirectX SDK root (its Include/d3d9*.h are used)")
    foreach(BO1_DX_HEADER d3d9.h d3d9types.h d3d9caps.h)
        if(NOT EXISTS "${DXSDK_DIR}/Include/${BO1_DX_HEADER}")
            message(FATAL_ERROR "BO1: ${DXSDK_DIR}/Include/${BO1_DX_HEADER} not found; pass -DDXSDK_DIR=<June 2010 SDK root>")
        endif()
        configure_file("${DXSDK_DIR}/Include/${BO1_DX_HEADER}" "${CMAKE_BINARY_DIR}/dxsdk/${BO1_DX_HEADER}" COPYONLY)
    endforeach()
    target_include_directories(BO1Zombies PRIVATE
        "${SRC_DIR}/platform/posix/include"
        "${SRC_DIR}/platform/posix/include_cased"
        "${CMAKE_BINARY_DIR}/dxsdk")
    # The xWMA decoder of snd_driver_sdl2.cpp (third_party/wmav2, FFmpeg's wmav2, LGPL 2.1): XAudio2 decodes the RAM
    # sounds' WMA itself. Its own library, so the engine's flags (the forced compat.h) stay out of it.
    add_library(wmav2 STATIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/wmav2/wmav2.cpp")
    target_include_directories(wmav2 INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
    target_link_libraries(BO1Zombies PRIVATE wmav2)
    # Windows-only sources the posix/switch platform layer replaces (docs/PORTING.md, phase 4):
    # - win_syscon.cpp (the Win32 console window; posix_syscon.cpp is the terminal) and win_mini_dumper.cpp (dbghelp
    #   minidumps, token privileges; posix_main.cpp keeps its started flag);
    # - XAudio2: snd_driver_sdl2.cpp implements sound/snd_driver.h with a software mixer on an SDL2 device (RAM voices;
    #   RAM and streamed voices, XAudio2's buses and the engine's DSP). It falls back to 'nosnd' when no device opens (headless, no hardware).
    # The rest of win32/ and CubeMapGenLib build on the Win32 layer of src/platform/posix.
    set_source_files_properties(
        "${SRC_DIR}/win32/win_syscon.cpp"
        "${SRC_DIR}/win32/win_mini_dumper.cpp"
        "${SRC_DIR}/sound/snd_driver_xaudio2.cpp"
        "${SRC_DIR}/sound/snd_driver_xaudio2_dsp.cpp"
        PROPERTIES HEADER_FILE_ONLY ON)
    if(BO1_PLATFORM STREQUAL "posix")
        # Direct3D 9 is the frontend in src/gfx_d3d9emu on a backend of src/gfx_backend (docs/RENDERER.md): GL on an
        # SDL2 OpenGL context, else null; windows, displays and the D3D9 host are SDL2's.
        target_sources(BO1Zombies PRIVATE ${PLATFORM_POSIX_FILES} ${GFX_D3D9EMU_FILES} ${GFX_BACKEND_NULL_FILES}
                       ${GFX_BACKEND_GL_FILES})
        find_package(SDL2 REQUIRED)
        target_link_libraries(BO1Zombies PRIVATE SDL2::SDL2)
        # The GL backend loads its entry points from the context and only needs the Khronos header (libgl-dev).
        find_path(BO1_GLCOREARB_DIR GL/glcorearb.h REQUIRED)
        target_include_directories(BO1Zombies SYSTEM PRIVATE "${BO1_GLCOREARB_DIR}")
        # Only the dispatcher knows whether the target has the GL backend: a target-wide definition would rebuild
        # every file.
        set_target_properties(BO1Zombies PROPERTIES BO1_GB_GL ON)
        set_source_files_properties("${SRC_DIR}/gfx_backend/gb_backend.cpp" PROPERTIES COMPILE_DEFINITIONS
            "$<$<BOOL:$<TARGET_PROPERTY:BO1_GB_GL>>:BO1_GB_GL>;$<$<BOOL:$<TARGET_PROPERTY:BO1_GB_VULKAN>>:BO1_GB_VULKAN>")
        # The Vulkan backend (src/gfx_backend/vulkan): Vulkan's headers, volk (the loader opened at run time, so the
        # game starts without Vulkan) and the Vulkan Memory Allocator are vendored; its own Present shaders are SPIR-V
        # in a generated header; SDL2 makes the surfaces (posix_vkhost.cpp).
        if(BO1_VULKAN)
            target_sources(BO1Zombies PRIVATE ${GFX_BACKEND_VULKAN_FILES} "${SRC_DIR}/platform/posix/posix_vkhost.cpp")
            target_include_directories(BO1Zombies SYSTEM PRIVATE ${BO1_VULKAN_INCLUDE_DIRS})
            set_target_properties(BO1Zombies PROPERTIES BO1_GB_VULKAN ON)
        endif()
        # D3DXSaveSurfaceToFileA's image encoders (third_party/stb), for that one file.
        set_source_files_properties("${SRC_DIR}/gfx_d3d9emu/d3dx9emu.cpp" PROPERTIES
                                    COMPILE_OPTIONS "-isystem;${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb")
        # The engine spells its includes for Windows' case-insensitive file systems (<Windows.h>); clang only warns
        # when the sources sit on one too (/mnt/c under WSL), where the spelling cannot matter.
        target_compile_options(BO1Zombies PRIVATE $<$<CXX_COMPILER_ID:Clang>:-Wno-nonportable-include-path>)
        find_package(Threads REQUIRED)
        target_link_libraries(BO1Zombies PRIVATE Threads::Threads ${CMAKE_DL_LIBS} m)
        # The x86-64 build reads the win64 IWffs zones (src/database/db_ff64.h): before linking, ffconv's layout
        # generator checks that every streamed struct lays out here as it does there, and names the ones that do not.
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
            find_package(Python3 REQUIRED COMPONENTS Interpreter)
            set(BO1_LAYOUT_STAMP "${CMAKE_BINARY_DIR}/iwffs_layouts.stamp")
            add_custom_command(
                OUTPUT "${BO1_LAYOUT_STAMP}"
                COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tools/ffconv/gen/layouts.py"
                        --check-target64 x86_64-linux-gnu --dxsdk "${DXSDK_DIR}" --posix-dxsdk "${CMAKE_BINARY_DIR}/dxsdk"
                        --stamp "${BO1_LAYOUT_STAMP}" --depfile "${BO1_LAYOUT_STAMP}.d"
                DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/ffconv/gen/layouts.py" "${SRC_DIR}/database/db_load.cpp"
                DEPFILE "${BO1_LAYOUT_STAMP}.d"
                COMMENT "Checking the IWffs struct layouts on this ABI")
            add_custom_target(iwffs_layout_check DEPENDS "${BO1_LAYOUT_STAMP}")
            add_dependencies(BO1Zombies iwffs_layout_check)
        endif()
    elseif(BO1_PLATFORM STREQUAL "switch")
        # Switch (devkitA64 + libnx) reuses the posix SDL2 + Win32-shim layer; the /proc and x86 deltas are
        # #if defined(__SWITCH__) in the shared files and the libnx entry/romfs live in src/platform/switch. Null
        # backend this session (docs/PORTING.md, phase 5): GL (EGL on nwindowGetDefault) and the .nro come next.
        target_sources(BO1Zombies PRIVATE ${PLATFORM_POSIX_FILES} ${PLATFORM_SWITCH_FILES}
                       ${GFX_D3D9EMU_FILES} ${GFX_BACKEND_NULL_FILES} ${GFX_BACKEND_GL_FILES}
                       ${GFX_BACKEND_DEKO3D_FILES})
        # GCC 16.1's AArch64 early register allocation (on at -O2 and above) dropped NEON two-register table lookups
        # in another devkitA64 port (blur-nx, app/CMakeLists.txt): garbage textures on the console only. sse2neon
        # emits such lookups; turned off for the whole target and its LTO link.
        option(BO1_SWITCH_EARLY_RA "Leave GCC's AArch64 early register allocation on (Switch; miscompiled NEON lookups)" OFF)
        if(NOT BO1_SWITCH_EARLY_RA)
            target_compile_options(BO1Zombies PRIVATE -mearly-ra=none)
            target_compile_options(wmav2 PRIVATE -mearly-ra=none)
            target_link_options(BO1Zombies PRIVATE -mearly-ra=none)
        endif()
        # Link-time optimisation of the whole program (bo2-360-nx measured +9.8 % on the console). The LTO link
        # optimises each function with the options it was compiled with; the decompiled code's semantic flags (the
        # GNU block above) are repeated on the link so that nothing the link creates is optimised without them. On
        # Kino on the console it took 28 % off the Server thread's CPU (docs/PORTING.md, 2026-11-28).
        option(BO1_SWITCH_LTO "Link-time optimisation of the Switch NRO" ON)
        if(BO1_SWITCH_LTO)
            include(CheckIPOSupported)
            check_ipo_supported(RESULT BO1_IPO_OK OUTPUT BO1_IPO_ERROR LANGUAGES C CXX)
            if(NOT BO1_IPO_OK)
                message(FATAL_ERROR "BO1_SWITCH_LTO: LTO unsupported by this toolchain: ${BO1_IPO_ERROR}")
            endif()
            set_target_properties(BO1Zombies wmav2 PROPERTIES INTERPROCEDURAL_OPTIMIZATION ON)
            target_link_options(BO1Zombies PRIVATE -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks)
        endif()
        # Profile-guided optimisation (docs/PORTING.md, "Switch PGO"; blur-nx's method, measured +16 % there with LTO):
        #   generate: a training NRO that streams its branch counts to the SD (src/platform/switch/switch_pgo.cpp);
        #   use: a build that reads the counts tools/switch_pgo_merge.py merged into BO1_SWITCH_PGO_DIR.
        # The .gcda files are named by each object's path below the build folder (-fprofile-prefix-path), so the
        # training and the optimised builds may live in different folders; sources and compile options must match.
        # GCC instruments before its inliner, so the training build needs no LTO. No value profiles: devkitA64's
        # libgcov reads tpidr_el0 for them, which -mtp=soft leaves at 0 (blur-nx's crash).
        set(BO1_SWITCH_PGO "" CACHE STRING "Switch profile-guided optimisation: empty, generate or use")
        set_property(CACHE BO1_SWITCH_PGO PROPERTY STRINGS "" generate use)
        set(BO1_SWITCH_PGO_DIR "${CMAKE_BINARY_DIR}/pgo" CACHE PATH "Folder of the Switch PGO profile (.gcda files)")
        if(BO1_SWITCH_PGO STREQUAL "generate")
            set(BO1_PGO_FLAGS "-fprofile-generate=${BO1_SWITCH_PGO_DIR}" "-fprofile-prefix-path=${CMAKE_BINARY_DIR}"
                -fno-profile-values -fprofile-update=single -fprofile-info-section=gcov_info)
            target_compile_options(BO1Zombies PRIVATE ${BO1_PGO_FLAGS})
            target_compile_options(wmav2 PRIVATE ${BO1_PGO_FLAGS})
            target_link_options(BO1Zombies PRIVATE -fprofile-generate)
            set_property(SOURCE "${SRC_DIR}/platform/switch/switch_pgo.cpp" APPEND PROPERTY COMPILE_DEFINITIONS
                         BO1_SWITCH_PGO_GENERATE)
            message(STATUS "Switch PGO: training build, profile names in ${BO1_SWITCH_PGO_DIR}")
        elseif(BO1_SWITCH_PGO STREQUAL "use")
            file(GLOB_RECURSE BO1_PGO_GCDA "${BO1_SWITCH_PGO_DIR}/*.gcda")
            if(NOT BO1_PGO_GCDA)
                message(FATAL_ERROR "BO1_SWITCH_PGO=use: no .gcda file in ${BO1_SWITCH_PGO_DIR} (tools/switch_pgo_merge.py)")
            endif()
            # A function changed since the training keeps no profile (coverage-mismatch, an error by default); code
            # the sessions never ran is optimised as without a profile, not for size.
            set(BO1_PGO_FLAGS "-fprofile-use=${BO1_SWITCH_PGO_DIR}" "-fprofile-prefix-path=${CMAKE_BINARY_DIR}"
                -fprofile-correction -fprofile-partial-training -fno-profile-values -Wno-missing-profile
                -Wno-error=coverage-mismatch)
            target_compile_options(BO1Zombies PRIVATE ${BO1_PGO_FLAGS})
            target_compile_options(wmav2 PRIVATE ${BO1_PGO_FLAGS})
            target_link_options(BO1Zombies PRIVATE -fprofile-use -fprofile-partial-training)
            list(LENGTH BO1_PGO_GCDA BO1_PGO_GCDA_COUNT)
            message(STATUS "Switch PGO: ${BO1_PGO_GCDA_COUNT} .gcda files from ${BO1_SWITCH_PGO_DIR}")
        elseif(NOT BO1_SWITCH_PGO STREQUAL "")
            message(FATAL_ERROR "BO1_SWITCH_PGO must be empty, generate or use (got '${BO1_SWITCH_PGO}')")
        endif()
        # The desktop entry (posix_main.cpp) is replaced by the libnx one (src/platform/switch/switch_main.cpp).
        set_source_files_properties("${SRC_DIR}/platform/posix/posix_main.cpp" PROPERTIES HEADER_FILE_ONLY ON)
        # aarch64 has no x86 SSE header: src/platform/switch/include/xmmintrin.h forwards to sse2neon (NEON).
        target_include_directories(BO1Zombies PRIVATE "${SRC_DIR}/platform/switch/include")
        target_include_directories(BO1Zombies SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/sse2neon")
        # newlib gates GNU extensions (fopencookie, ...) on _GNU_SOURCE, which must precede every header, so it goes
        # on the command line rather than in a source file (the forced -include compat.h would beat a #define).
        target_compile_definitions(BO1Zombies PRIVATE _GNU_SOURCE)
        # SDL2 from the devkitPro portlibs (its pkg-config pulls EGL/glapi/drm_nouveau/libnx/pthread).
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(BO1_SDL2 REQUIRED sdl2)
        target_include_directories(BO1Zombies SYSTEM PRIVATE ${BO1_SDL2_INCLUDE_DIRS})
        target_link_libraries(BO1Zombies PRIVATE ${BO1_SDL2_LDFLAGS})
        # GL backend: the D3D9 frontend (src/gfx_d3d9emu) renders through src/gfx_backend/gl on an SDL2 OpenGL
        # context -- EGL on nwindowGetDefault, GL from the portlibs' Mesa/nouveau (Tegra X1). The entry points load
        # from the context at run time (SDL_GL_GetProcAddress), so only the Khronos header is needed, and it is on
        # the toolchain's portlibs include path. The dispatcher alone gets BO1_GB_GL, as on posix (a target-wide
        # define would rebuild every file); null stays available as the headless/fallback backend.
        # deko3d is the second backend (src/gfx_backend/deko3d): shaders as DKSH that uam compiled offline, so no
        # runtime GLSL compiler -- the GL path's OOM on a map's shader storm (docs/PORTING.md). Opt-in with
        # BO1_GFX_BACKEND=deko3d; libdeko3d from the portlibs. As with GL, only the dispatcher learns it exists.
        set_target_properties(BO1Zombies PROPERTIES BO1_GB_GL ON BO1_GB_DEKO3D ON)
        set_source_files_properties("${SRC_DIR}/gfx_backend/gb_backend.cpp" PROPERTIES COMPILE_DEFINITIONS
            "$<$<BOOL:$<TARGET_PROPERTY:BO1_GB_GL>>:BO1_GB_GL>;$<$<BOOL:$<TARGET_PROPERTY:BO1_GB_DEKO3D>>:BO1_GB_DEKO3D>")
        target_link_libraries(BO1Zombies PRIVATE deko3d)
        # Arm ASR's passes for deko3d (docs/VULKAN.md, step 6, item 4): GL GLSL that tools/asr/make_asr_gl.py made from
        # third_party/arm_asr (committed, so this needs only uam), compiled to DKSH here.
        set(BO1_ASR_DK_DIR "${SRC_DIR}/gfx_backend/deko3d/asr")
        include("${BO1_ASR_DK_DIR}/asr_shaders.cmake")
        set(BO1_ASR_DK_HEADER "${CMAKE_BINARY_DIR}/generated/asr_dksh.h")
        set(BO1_ASR_DK_FILES ${BO1_ASR_DK_SHADERS})
        list(TRANSFORM BO1_ASR_DK_FILES REPLACE "^[^=]*=(.*):[a-z]+$" "\\1")
        add_custom_command(
            OUTPUT "${BO1_ASR_DK_HEADER}"
            COMMAND "${BO1_PYTHON3}" "${BO1_EMBED_SHADERS}" "${BO1_ASR_DK_HEADER}" --namespace gb::deko3d::asr
                    --macro BO1_ASR --uam "${BO1_UAM}" ${BO1_ASR_DK_SHADERS}
            DEPENDS "${BO1_EMBED_SHADERS}" "${BO1_ASR_DK_DIR}/asr_shaders.cmake" ${BO1_ASR_DK_FILES}
            COMMENT "Compiling Arm ASR's passes for deko3d"
            VERBATIM)
        add_custom_target(bo1_asr_dksh DEPENDS "${BO1_ASR_DK_HEADER}")
        add_dependencies(BO1Zombies bo1_asr_dksh)
        # Arm's FSR2 component, which drives them through the deko3d FfxmInterface (gb_deko3d.cpp): its core only, not
        # its Vulkan backend or prebuilt SPIR-V. Built as it comes, as in the Vulkan backend: its own include paths,
        # wcscpy without <cwchar>, its warnings its own.
        set(BO1_ARM_ASR_CORE_FILES "${ARM_ASR_DIR}/src/shared/ffxm_assert.cpp"
            "${ARM_ASR_DIR}/src/shared/ffxm_object_management.cpp" "${ARM_ASR_DIR}/src/components/fsr2/ffxm_fsr2.cpp")
        target_sources(BO1Zombies PRIVATE ${BO1_ARM_ASR_CORE_FILES})
        set_source_files_properties(${BO1_ARM_ASR_CORE_FILES} PROPERTIES
            INCLUDE_DIRECTORIES "${BO1_ARM_ASR_INCLUDE_DIRS}"
            COMPILE_DEFINITIONS "FFXM_FSR"
            COMPILE_OPTIONS "-include;cwchar;-w")
        set_source_files_properties("${SRC_DIR}/gfx_backend/deko3d/gb_deko3d.cpp" PROPERTIES
            INCLUDE_DIRECTORIES "${CMAKE_BINARY_DIR}/generated;${ARM_ASR_DIR}/include")
        # D3DXSaveSurfaceToFileA's image encoders (third_party/stb), for that one file, as on posix.
        set_source_files_properties("${SRC_DIR}/gfx_d3d9emu/d3dx9emu.cpp" PROPERTIES
                                    COMPILE_OPTIONS "-isystem;${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb")
        # Package the linked ELF into a runnable .nro (nacp metadata + icon). The game data lives on the SD card
        # (sdmc:/switch/bo1zm/), not in romfs; the embedded romfs (switch/romfs) holds only a version file so that
        # romfsInit() succeeds -- a homebrew NRO with no romfs makes Ryujinx throw on OpenDataStorageByCurrentProcess.
        # A copy of it in the build tree also gets build.txt, the link time, which switch_main logs first: two NROs
        # can have the same size, and a __DATE__ only changes with its own file (switch-homebrew.md).
        find_program(BO1_ELF2NRO elf2nro REQUIRED HINTS "$ENV{DEVKITPRO}/tools/bin")
        find_program(BO1_NACPTOOL nacptool REQUIRED HINTS "$ENV{DEVKITPRO}/tools/bin")
        # GCC 16's libgcc carries guarded GCS/SME/SVE instructions in its unwinder that never run on the Tegra X1
        # (Cortex-A57, ARMv8.0) but abort Ryujinx's ARM JIT when it translates the unwind path. Patch them to NOP on
        # the linked ELF before packaging (switch-homebrew.md); the script is idempotent and verifies every site.
        add_custom_command(TARGET BO1Zombies POST_BUILD
            COMMAND "${BO1_NACPTOOL}" --create "BO1 Zombies" "bo1-zombies-decompiled (Switch port)" "0.1"
                    "${CMAKE_BINARY_DIR}/BO1Zombies.nacp"
            COMMAND "${BO1_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/switch/tools/patch_ryujinx_mrs.py"
                    "$<TARGET_FILE:BO1Zombies>"
                    "--objdump=$ENV{DEVKITPRO}/devkitA64/bin/aarch64-none-elf-objdump"
                    "--readelf=$ENV{DEVKITPRO}/devkitA64/bin/aarch64-none-elf-readelf" --apply
            COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/switch/romfs"
                    "${CMAKE_BINARY_DIR}/romfs"
            COMMAND "${BO1_PYTHON3}" -c
                    "import datetime, sys; open(sys.argv[1], 'w').write(datetime.datetime.now().astimezone().strftime('%Y-%m-%d %H:%M:%S %z') + '\\n')"
                    "${CMAKE_BINARY_DIR}/romfs/build.txt"
            COMMAND "${BO1_ELF2NRO}" "$<TARGET_FILE:BO1Zombies>" "${CMAKE_BINARY_DIR}/$<CONFIG>/BO1Zombies.nro"
                    "--icon=${SRC_DIR}/platform/switch/icon.jpg" "--nacp=${CMAKE_BINARY_DIR}/BO1Zombies.nacp"
                    "--romfsdir=${CMAKE_BINARY_DIR}/romfs"
            COMMENT "Patching libgcc GCS/SME for Ryujinx, then packaging BO1Zombies.nro (data stays on the SD card)"
            VERBATIM)
        # The console reads the same win64 IWffs zones ffconv emits: before linking, the layout generator checks
        # that every streamed struct lays out on the Switch ABI (devkitA64 aarch64-none-elf, AAPCS64/LP64) exactly
        # as on the win64 target the zones are written for, and names any that do not. It is the x86-64 build's
        # check (lines above) for the Switch ABI, so a later `long`/`long double`/bitfield change that would make
        # the zones unreadable on the console fails the build here instead of silently (docs/PORTING.md, phase 2/5).
        set(BO1_LAYOUT_STAMP_SWITCH "${CMAKE_BINARY_DIR}/iwffs_layouts_switch.stamp")
        add_custom_command(
            OUTPUT "${BO1_LAYOUT_STAMP_SWITCH}"
            COMMAND "${BO1_PYTHON3}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/ffconv/gen/layouts.py"
                    --check-switch --devkitpro "$ENV{DEVKITPRO}" --dxsdk "${DXSDK_DIR}"
                    --posix-dxsdk "${CMAKE_BINARY_DIR}/dxsdk"
                    --stamp "${BO1_LAYOUT_STAMP_SWITCH}" --depfile "${BO1_LAYOUT_STAMP_SWITCH}.d"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/ffconv/gen/layouts.py" "${SRC_DIR}/database/db_load.cpp"
            DEPFILE "${BO1_LAYOUT_STAMP_SWITCH}.d"
            COMMENT "Checking the IWffs struct layouts on the Switch ABI")
        add_custom_target(iwffs_layout_check_switch DEPENDS "${BO1_LAYOUT_STAMP_SWITCH}")
        add_dependencies(BO1Zombies iwffs_layout_check_switch)
    endif()
    # The run folder, as the Visual Studio generator makes it: the program next to the copied main/ and mods/.
    set_target_properties(BO1Zombies PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/$<CONFIG>")
    if(BO1_PLATFORM STREQUAL "posix")
        # The frontend's unit test, on the null backend (docs/PORTING.md, phase 4): ./d3d9emu_test in the build folder.
        add_executable(d3d9emu_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/gfx_d3d9emu/d3d9emu_test.cpp"
                       ${GFX_D3D9EMU_FILES} ${GFX_BACKEND_NULL_FILES})
        target_include_directories(d3d9emu_test PRIVATE "${SRC_DIR}" "${SRC_DIR}/platform/posix/include"
                                   "${SRC_DIR}/platform/posix/include_cased")
        target_include_directories(d3d9emu_test SYSTEM PRIVATE "${CMAKE_BINARY_DIR}/dxsdk")
        target_compile_options(d3d9emu_test PRIVATE -include "${SRC_DIR}/platform/compat.h" -Wall -Wextra
                               -Wno-unused-parameter -Wno-unknown-pragmas
                               $<$<CXX_COMPILER_ID:Clang>:-Wno-nonportable-include-path>)
        # The backends' contract test (docs/RENDERER.md): it draws with a backend alone and reads the pixels back.
        # SDL_VIDEODRIVER=offscreen ./gb_gl_test (GL) and ./gb_vk_test (Vulkan, no window) in the build folder. Its
        # shaders (tests/gfx_backend/shaders) are embedded as GLSL, and as SPIR-V for the Vulkan one.
        set(BO1_TEST_SHADERS "${CMAKE_CURRENT_SOURCE_DIR}/tests/gfx_backend/shaders")
        set(BO1_TEST_SHADER_HEADER "${CMAKE_BINARY_DIR}/generated/test_shaders.h")
        set(BO1_TEST_SHADER_FORMS --glsl)
        if(BO1_VULKAN)
            list(APPEND BO1_TEST_SHADER_FORMS --glslang "${BO1_GLSLANG}")
        endif()
        add_custom_command(
            OUTPUT "${BO1_TEST_SHADER_HEADER}"
            COMMAND "${BO1_PYTHON3}" "${BO1_EMBED_SHADERS}" "${BO1_TEST_SHADER_HEADER}" --namespace test_shaders
                    --macro BO1_TEST ${BO1_TEST_SHADER_FORMS} "Vs=${BO1_TEST_SHADERS}/test_vs.glsl:vert"
                    "Ps=${BO1_TEST_SHADERS}/test_ps.glsl:frag" "ClampVs=${BO1_TEST_SHADERS}/clamp_vs.glsl:vert"
                    "ClampPs=${BO1_TEST_SHADERS}/clamp_ps.glsl:frag"
            DEPENDS "${BO1_EMBED_SHADERS}" "${BO1_TEST_SHADERS}/test_vs.glsl" "${BO1_TEST_SHADERS}/test_ps.glsl"
                    "${BO1_TEST_SHADERS}/clamp_vs.glsl" "${BO1_TEST_SHADERS}/clamp_ps.glsl"
            COMMENT "Embedding the backend test's shaders"
            VERBATIM)
        add_executable(gb_gl_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/gfx_backend/gb_backend_test.cpp"
                       "${BO1_TEST_SHADER_HEADER}" ${GFX_BACKEND_NULL_FILES} ${GFX_BACKEND_GL_FILES})
        target_include_directories(gb_gl_test PRIVATE "${SRC_DIR}" "${CMAKE_BINARY_DIR}/generated")
        target_include_directories(gb_gl_test SYSTEM PRIVATE "${BO1_GLCOREARB_DIR}")
        target_link_libraries(gb_gl_test PRIVATE SDL2::SDL2 Threads::Threads)
        target_compile_options(gb_gl_test PRIVATE -Wall -Wextra)
        set_target_properties(gb_gl_test PROPERTIES BO1_GB_GL ON)
        if(BO1_VULKAN)
            add_executable(gb_vk_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/gfx_backend/gb_backend_test.cpp"
                           "${BO1_TEST_SHADER_HEADER}" ${GFX_BACKEND_NULL_FILES}
                           ${GFX_BACKEND_VULKAN_FILES})
            target_include_directories(gb_vk_test PRIVATE "${SRC_DIR}" "${CMAKE_BINARY_DIR}/generated")
            target_include_directories(gb_vk_test SYSTEM PRIVATE ${BO1_VULKAN_INCLUDE_DIRS})
            target_link_libraries(gb_vk_test PRIVATE SDL2::SDL2 Threads::Threads ${CMAKE_DL_LIBS})
            target_compile_definitions(gb_vk_test PRIVATE GB_TEST_VULKAN)
            # Vulkan structures are written {VK_STRUCTURE_TYPE_...}, the rest zero: -Wextra would flag each one.
            target_compile_options(gb_vk_test PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
            set_target_properties(gb_vk_test PROPERTIES BO1_GB_VULKAN ON)
        endif()
        # The frontend's FSR 1.0 upscaler on the GL backend (docs/RENDERER.md, "Upscaling"): it upscales test images
        # and reads them back. SDL_VIDEODRIVER=offscreen ./upscale_gl_test in the build folder.
        add_executable(upscale_gl_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/gfx_d3d9emu/upscale_gl_test.cpp"
                       "${SRC_DIR}/gfx_d3d9emu/d3d9emu_upscale.cpp" "${BO1_UPSCALE_HEADER}"
                       ${GFX_BACKEND_NULL_FILES} ${GFX_BACKEND_GL_FILES})
        target_include_directories(upscale_gl_test PRIVATE "${SRC_DIR}" "${SRC_DIR}/platform/posix/include"
                                   "${SRC_DIR}/platform/posix/include_cased")
        target_include_directories(upscale_gl_test SYSTEM PRIVATE "${CMAKE_BINARY_DIR}/dxsdk" "${BO1_GLCOREARB_DIR}")
        target_link_libraries(upscale_gl_test PRIVATE SDL2::SDL2 Threads::Threads)
        target_compile_options(upscale_gl_test PRIVATE -include "${SRC_DIR}/platform/compat.h" -Wall -Wextra
                               -Wno-unused-parameter -Wno-unknown-pragmas
                               $<$<CXX_COMPILER_ID:Clang>:-Wno-nonportable-include-path>)
        set_target_properties(upscale_gl_test PROPERTIES BO1_GB_GL ON)
        # The controller mapping test (docs/PORTING.md, phase 4b): the pure SDL->XInput map, no device. ./gamepad_test.
        add_executable(gamepad_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/gamepad_test.cpp")
        target_include_directories(gamepad_test PRIVATE "${SRC_DIR}" "${SRC_DIR}/platform/posix/include"
                                   "${SRC_DIR}/platform/posix/include_cased")
        target_link_libraries(gamepad_test PRIVATE SDL2::SDL2)
        target_compile_options(gamepad_test PRIVATE -Wall -Wextra
                               $<$<CXX_COMPILER_ID:Clang>:-Wno-nonportable-include-path>)
        # The Switch start menu's settings and start-up line (src/platform/switch/launcher_config.cpp, no libnx in it)
        # and the launch.cfg cleaner every platform shares (src/platform/launch_cfg.h): ./launcher_config_test.
        add_executable(launcher_config_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/launcher_config_test.cpp"
                       "${SRC_DIR}/platform/switch/launcher_config.cpp")
        target_include_directories(launcher_config_test PRIVATE "${SRC_DIR}")
        target_compile_options(launcher_config_test PRIVATE -Wall -Wextra)
        # The Switch start menu's LAN server search (src/platform/lan_browser.cpp, BSD sockets): ./lan_browser_test
        # scans 127.0.0.1, answered by a stand-in server on a thread.
        add_executable(lan_browser_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/lan_browser_test.cpp"
                       "${SRC_DIR}/platform/lan_browser.cpp")
        target_include_directories(lan_browser_test PRIVATE "${SRC_DIR}")
        target_compile_options(lan_browser_test PRIVATE -Wall -Wextra)
        find_package(Threads REQUIRED)
        target_link_libraries(lan_browser_test PRIVATE Threads::Threads)
        # The MS-ADPCM decoder test (docs/PORTING.md, phase 4b): the pure decoder against ffmpeg's adpcm_ms. The build
        # step makes the vectors with ffmpeg; ./adpcm_test <adpcm.wav> <reference.s16le> in the build folder.
        add_executable(adpcm_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/adpcm_test.cpp"
                       "${SRC_DIR}/platform/posix/snd_adpcm.cpp")
        target_include_directories(adpcm_test PRIVATE "${SRC_DIR}")
        target_compile_options(adpcm_test PRIVATE -Wall -Wextra)
        # The xWMA decoder test (third_party/wmav2) against Microsoft's own decode: tests/platform/wmav2_vectors.py
        # <dir> makes the vectors with the DirectX SDK's xWMAEncode.exe; ./wmav2_test <file.xwma> <reference.wav>.
        add_executable(wmav2_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/wmav2_test.cpp")
        target_link_libraries(wmav2_test PRIVATE wmav2)
        target_compile_options(wmav2_test PRIVATE -Wall -Wextra)
        # The software mixer's math (docs/PORTING.md, phase 4b): the voice send matrices and their application, against
        # a computed reference, no device. ./snd_mix_test [out.wav] in the build folder.
        add_executable(snd_mix_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/snd_mix_test.cpp"
                       "${SRC_DIR}/platform/posix/snd_mix.cpp")
        target_include_directories(snd_mix_test PRIVATE "${SRC_DIR}")
        target_link_libraries(snd_mix_test PRIVATE m)
        target_compile_options(snd_mix_test PRIVATE -Wall -Wextra)
        # VirtualQuery's committed-page runs (src/platform/posix/page_runs.h) against the page bitmap they replaced.
        add_executable(page_runs_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/page_runs_test.cpp")
        target_include_directories(page_runs_test PRIVATE "${SRC_DIR}")
        target_compile_options(page_runs_test PRIVATE -Wall -Wextra)
        message(STATUS "BO1: posix renders through the D3D9 frontend on the GL backend (null in headless runs); sound is a software mixer on SDL2, RAM voices only (docs/PORTING.md, phase 4)")
    else()
        message(WARNING "BO1: the ${BO1_PLATFORM} build is a work in progress and is expected to fail (docs/PORTING.md)")
    endif()
endif()

# The dedicated server's curses console (src/server_tui, docs/SERVER.md): PDCurses (third_party/pdcurses, public
# domain, its own library so the engine's forced includes stay out of it) on Windows, the system ncurses on posix. The
# Switch runs no server and has no terminal.
set(SERVER_TUI_FILES "${SRC_DIR}/server_tui/sv_tui.cpp" "${SRC_DIR}/server_tui/sv_tui_engine.cpp")
if(BO1_PLATFORM STREQUAL "win32")
    file(GLOB BO1_PDCURSES_FILES
         "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdcurses/pdcurses/*.c"
         "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdcurses/wincon/*.c")
    add_library(pdcurses STATIC ${BO1_PDCURSES_FILES})
    target_include_directories(pdcurses PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdcurses")
    target_compile_definitions(pdcurses PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_sources(BO1Zombies PRIVATE ${SERVER_TUI_FILES})
    target_link_libraries(BO1Zombies PRIVATE pdcurses)
elseif(BO1_PLATFORM STREQUAL "posix")
    find_package(Curses REQUIRED)
    target_sources(BO1Zombies PRIVATE ${SERVER_TUI_FILES})
    target_link_libraries(BO1Zombies PRIVATE ${CURSES_LIBRARIES})
endif()

# Mods live apart from the base game: mods/<name>/ is copied next to the exe on every build and is only
# loaded with +set fs_game mods/<name> (see mods/sandbox/README.md), or several at once with +set fs_mods "a b c"
# (mods/_stack/maps/_modstack.gsc). Without fs_game / fs_mods nothing in it is read.
add_custom_target(copy_mods ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/mods" "${CMAKE_BINARY_DIR}/$<CONFIG>/mods"
    COMMENT "Copying mods/ to the run folder")

# Base-game data files the install does not carry (data/main/ -> main/ next to the exe), e.g. playlists_sp.info,
# the offline stand-in for the retail online WAD entry (see BG_SetZombieExternalDvars in src/bgame/bg_misc.cpp).
add_custom_target(copy_base_data ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/data/main" "${CMAKE_BINARY_DIR}/$<CONFIG>/main"
    COMMENT "Copying data/main/ to the run folder")
