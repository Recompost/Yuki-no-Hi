cmake_minimum_required(VERSION 3.20)
# the overlay menu (Dear ImGui) is C++: use the C compiler's clang-cl for it too
if(CMAKE_C_COMPILER MATCHES "clang-cl" AND NOT CMAKE_CXX_COMPILER)
  set(CMAKE_CXX_COMPILER "${CMAKE_C_COMPILER}")
endif()
project(illbleed_recomp LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---- the shared runtime (dc-runtime: translator, runtime, third_party, shared
#      tools), a git submodule pinned by this repository; the game's own
#      modules stay here in runtime/src, runtime/include and runtime/tests ----
set(DC_RUNTIME_DIR "${CMAKE_SOURCE_DIR}/dc-runtime" CACHE PATH "The dc-runtime checkout (default: the submodule)")
if(NOT EXISTS "${DC_RUNTIME_DIR}/runtime/include/sh4.h")
  message(FATAL_ERROR "DC_RUNTIME_DIR=${DC_RUNTIME_DIR} has no runtime: run "
                      "git -c protocol.file.allow=always submodule update --init (docs/DEVELOPING.md \"The runtime repository\")")
endif()
set(RT "${DC_RUNTIME_DIR}")
set(SH4RT_INCLUDE_DIRS "${RT}/runtime/include" "${CMAKE_SOURCE_DIR}/runtime/include")
set(SH4RT_SRC_DIRS "${RT}/runtime/src" "${CMAKE_SOURCE_DIR}/runtime/src")
# The runtime's and the game's files of one kind as one list in the order a
# single folder had (by file name), so the libraries' members, and the exe,
# are laid out as before the split
function(sh4rt_glob_by_name out)
  set(_keyed "")
  foreach(_pat ${ARGN})
    file(GLOB _found CONFIGURE_DEPENDS "${_pat}")
    foreach(_f ${_found})
      get_filename_component(_n "${_f}" NAME)
      list(APPEND _keyed "${_n} ${_f}")
    endforeach()
  endforeach()
  list(SORT _keyed)
  set(_files "")
  foreach(_k ${_keyed})
    string(FIND "${_k}" " " _sp)
    math(EXPR _sp "${_sp} + 1")
    string(SUBSTRING "${_k}" ${_sp} -1 _f)
    list(APPEND _files "${_f}")
  endforeach()
  set(${out} "${_files}" PARENT_SCOPE)
endfunction()

set(GEN_DIR "${CMAKE_SOURCE_DIR}/build-gen" CACHE PATH "Directory holding the generated C (funcs.h, funcs_*.c, dispatch.c)")
option(SH4RT_TESTS_ONLY "Build only the runtime and its tests (no generated code needed)" OFF)
# the game GEN_DIR was translated for: empty = Illbleed (config/), else the
# name of its config/<game>/ folder (recomp.py --game).  The tests that check
# Illbleed's own scenes (golden hashes, save-state round trip, the memory-card
# save screen, test_gdfs's file table) are left out for other games.
set(GAME "" CACHE STRING "Game GEN_DIR was translated for: empty = Illbleed, else config/<GAME>")
if(GAME)
  set(GAME_CONFIG_DIR "${CMAKE_SOURCE_DIR}/config/${GAME}")
  message(STATUS "GAME=${GAME}: Illbleed-only tests (golden, savestate_roundtrip, vmucards_save_b1, test_gdfs) not added")
else()
  set(GAME_CONFIG_DIR "${CMAKE_SOURCE_DIR}/config")
endif()

# ---- common compile flags for runtime + generated code ----
add_library(sh4_flags INTERFACE)
target_compile_definitions(sh4_flags INTERFACE _CRT_SECURE_NO_WARNINGS)
if(MSVC)
  # cl and clang-cl
  target_compile_options(sh4_flags INTERFACE /fp:precise /bigobj /W3
    $<$<CONFIG:Release>:/O2>)
  if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_options(sh4_flags INTERFACE
      /clang:-fno-strict-aliasing /clang:-ffp-contract=off -Wno-overriding-option
      # guest FP runs under FPSCR.RM (round-to-zero by default): stop the optimiser
      # from folding or moving FP operations as if round-to-nearest applied
      /clang:-frounding-math
      -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable
      -Wno-unused-function)
  else()
    # 4102 unreferenced label, 4101/4189 unused local, 4505 unused static function
    target_compile_options(sh4_flags INTERFACE /wd4102 /wd4101 /wd4189 /wd4505 /fp:strict)
  endif()
else()
  target_compile_options(sh4_flags INTERFACE -fno-strict-aliasing -ffp-contract=off
    -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-function
    $<$<CONFIG:Release>:-O2>)
  if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    # same FP contract as the clang-cl branch (guest FP runs under FPSCR.RM)
    target_compile_options(sh4_flags INTERFACE -frounding-math -Wno-overriding-option)
  elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    # GCC (e.g. MSYS2): the same contract; untested by the project's gates
    target_compile_options(sh4_flags INTERFACE -frounding-math)
  else()
    message(FATAL_ERROR "C compiler ${CMAKE_C_COMPILER_ID} is not supported: guest FP needs -frounding-math "
                        "and -ffp-contract=off semantics (use clang-cl, clang or GCC)")
  endif()
endif()

if(NINTENDO_SWITCH)
  # newlib hides its POSIX calls (fseeko, fileno, ...) under -std=c11
  target_compile_definitions(sh4_flags INTERFACE _GNU_SOURCE)
endif()

# ---- reproducible output: the same sources and toolchain give the same exe ----
# No link timestamp in the PE header, and no build-directory paths in any
# __FILE__ string (the installer checks the player's exe against a known hash).
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
  if(MSVC)
    # the runtime submodule maps to "." as well (its files keep the names they had
    # before the split: ./runtime/src/x.c); clang tries the longest prefix first
    add_compile_options(/Brepro "/clang:-ffile-prefix-map=${CMAKE_SOURCE_DIR}=."
                        "/clang:-ffile-prefix-map=${CMAKE_BINARY_DIR}=." "/clang:-ffile-prefix-map=${RT}=.")
    add_link_options(/Brepro)
  else()
    add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}=." "-ffile-prefix-map=${CMAKE_BINARY_DIR}=."
                        "-ffile-prefix-map=${RT}=.")
  endif()
endif()
if(MINGW)
  add_link_options(-Wl,--no-insert-timestamp)
endif()

# ---- optional profile-guided optimisation and ThinLTO (clang-cl or llvm-mingw) ----
# ILLBLEED_PGO=GEN builds an instrumented exe (run it with LLVM_PROFILE_FILE
# set, merge with llvm-profdata); ILLBLEED_PGO=<file.profdata> uses a merged
# profile; ILLBLEED_LTO=ON links with ThinLTO (lld-link / ld.lld).  None of them
# changes behaviour: FP flags above are untouched (tools/pgo_build.py).
set(ILLBLEED_PGO "" CACHE STRING "GEN, or a .profdata file to optimise with")
# the updater's test hook (STILLBLEED_UPDATE_TEST_API, a local origin; STILLBLEED_UPDATE_TEST_STATE)
# in the whole runtime: for overlay screenshots of the update states only.  Never for a game or a release:
# test_updater has it on its own, and ctest updater_no_test_hook checks the game is built without it.
option(STILLBLEED_UPDATER_TEST "Compile the updater's test hook into the runtime (tests only)" OFF)
option(ILLBLEED_LTO "ThinLTO (clang-cl + lld-link, or llvm-mingw)" OFF)
if(MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
  set(_pgo_c "")
  if(ILLBLEED_PGO STREQUAL "GEN")
    set(_pgo_c /clang:-fprofile-instr-generate)
    execute_process(COMMAND "${CMAKE_C_COMPILER}" /clang:-print-resource-dir
                    OUTPUT_VARIABLE _res OUTPUT_STRIP_TRAILING_WHITESPACE)
    link_libraries("${_res}/lib/windows/clang_rt.profile-x86_64.lib")
  elseif(ILLBLEED_PGO)
    set(_pgo_c "/clang:-fprofile-instr-use=${ILLBLEED_PGO}" -Wno-profile-instr-unprofiled
               -Wno-profile-instr-out-of-date -Wno-backend-plugin)
  endif()
  if(ILLBLEED_LTO)
    list(APPEND _pgo_c -flto=thin)
    add_link_options(/opt:lldltojobs=6)
  endif()
  if(_pgo_c)
    target_compile_options(sh4_flags INTERFACE ${_pgo_c})
    set(ILLBLEED_EXTRA_CXX ${_pgo_c})
  endif()
elseif(CMAKE_C_COMPILER_ID MATCHES "Clang")
  # GNU-driver clang (llvm-mingw): the same options in GNU spelling
  set(_pgo_c "")
  if(ILLBLEED_PGO STREQUAL "GEN")
    set(_pgo_c -fprofile-instr-generate)
    add_link_options(-fprofile-instr-generate)
  elseif(ILLBLEED_PGO)
    set(_pgo_c "-fprofile-instr-use=${ILLBLEED_PGO}" -Wno-profile-instr-unprofiled
               -Wno-profile-instr-out-of-date -Wno-backend-plugin)
  endif()
  if(ILLBLEED_LTO)
    list(APPEND _pgo_c -flto=thin)
    add_link_options(-flto=thin -Wl,--thinlto-jobs=6)
  endif()
  if(_pgo_c)
    target_compile_options(sh4_flags INTERFACE ${_pgo_c})
    set(ILLBLEED_EXTRA_CXX ${_pgo_c})
  endif()
endif()

# ---- prebuilt runtime (optional) ----
# SH4RT_PREBUILT=<dir> links the game against a runtime built elsewhere:
# <dir>/lib (sh4rt, sh4rt_main, illbleed_overlay archives) and <dir>/include,
# as written by  cmake --install <runtime build> --component sh4rt --prefix <dir>.
# Only the game-derived code is compiled here then: the translated game
# (GEN_DIR) and the translated ARM7 driver.  The archives hold no game data.
set(SH4RT_PREBUILT "" CACHE PATH "Prebuilt runtime directory (lib/ + include/); empty: build the runtime")
if(WIN32)
  # the runtime's #pragma comment(lib) libraries, named for linkers that ignore it (mingw)
  # advapi32, shell32: bug reports (registry, opening the issue form)
  # winhttp, bcrypt: the updater (runtime/src/updater.c: HTTPS, SHA-256)
  # dwmapi: the display clock (runtime/src/display_clock.c: sync to display)
  set(SH4RT_SYSLIBS ole32 winmm dbghelp advapi32 shell32 winhttp bcrypt dwmapi)
  set(SH4RT_OVERLAY_SYSLIBS user32 gdi32 imm32 dwmapi)
else()
  set(SH4RT_SYSLIBS m)
  set(SH4RT_OVERLAY_SYSLIBS "")
endif()
if(SH4RT_PREBUILT)
  if(NOT EXISTS "${SH4RT_PREBUILT}/sh4rt_prebuilt.cmake")
    message(FATAL_ERROR "SH4RT_PREBUILT=${SH4RT_PREBUILT} has no sh4rt_prebuilt.cmake "
                        "(cmake --install <build> --component sh4rt --prefix <dir>)")
  endif()
  include("${SH4RT_PREBUILT}/sh4rt_prebuilt.cmake")
  # object files and ThinLTO bitcode only link with the toolchain that made them
  if(NOT SH4RT_PREBUILT_COMPILER STREQUAL "${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION} ${CMAKE_C_SIMULATE_ID}")
    message(FATAL_ERROR "the prebuilt runtime was built with ${SH4RT_PREBUILT_COMPILER}; this is "
                        "${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION} ${CMAKE_C_SIMULATE_ID}")
  endif()
  if(NOT SH4RT_PREBUILT_LTO STREQUAL "${ILLBLEED_LTO}")
    message(WARNING "the prebuilt runtime was built with ILLBLEED_LTO=${SH4RT_PREBUILT_LTO}, this build has ${ILLBLEED_LTO}")
  endif()
endif()

# ---- the games' names in the runtime: game_names_d2.h from config/d2/package.json
#      (runtime/src/game_d2.c), so a name is written in one place ----
set(_names_json_file "${CMAKE_SOURCE_DIR}/config/d2/package.json")
file(READ "${_names_json_file}" _names_json)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_names_json_file}")
set(_names_h "/* written by CMakeLists.txt from config/d2/package.json: do not edit */\n")
foreach(_k name wordmark_a wordmark_b stub_exe setup_exe data_name repo zip_prefix dir ini_name pipelines_name state_ext)
  string(JSON _v GET "${_names_json}" ${_k})
  string(TOUPPER "${_k}" _K)
  string(APPEND _names_h "#define D2N_${_K} \"${_v}\"\n")
endforeach()
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/product")
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/product/game_names_d2.h" CONTENT "${_names_h}")
set_source_files_properties("${CMAKE_SOURCE_DIR}/runtime/src/game_d2.c" PROPERTIES
                            INCLUDE_DIRECTORIES "${CMAKE_BINARY_DIR}/product")

# ---- runtime ----
# Every runtime/src/*.c except main.c goes into the library, so new device
# modules need no CMake edits (re-run configure to pick them up).  main.c is
# its own small library (sh4rt_main), so the game executable is only the
# translated code plus libraries.
sh4rt_glob_by_name(SH4RT_SOURCES "${RT}/runtime/src/*.c" "${CMAKE_SOURCE_DIR}/runtime/src/*.c")
list(FILTER SH4RT_SOURCES EXCLUDE REGEX ".*/main\\.c$")
if(NINTENDO_SWITCH)
  # docs/PORTABILITY.md step 5: the software renderer first; the Vulkan
  # renderer (and the overlay, C++ on Win32 + Vulkan) are Windows-only for now
  list(FILTER SH4RT_SOURCES EXCLUDE REGEX ".*/pvr_vk\\.c$")
endif()
# The ARM7 sound driver, translated to C at build time from the user's game
# files (recomp/arm7_recomp.py; runtime/include/arm7x.h).  Without the file
# the generated image is empty and the ARM7 is interpreted.  It is game-derived,
# so it is its own library (illbleed_arm7x), never part of sh4rt.
find_program(ILLBLEED_PYTHON NAMES python3 python)
# The game's driver is named in <game config>/arm7_driver.txt (a path under
# extracted/files/: Illbleed AMAZON/MANATEE.DRV, D2 DOLPHIN.DRV); a driver of
# another name fails here (cmake/arm7_driver.cmake: a D2 build once picked
# Illbleed's MANATEE.DRV without a word).
include(${RT}/cmake/arm7_driver.cmake)
arm7_driver_want("${GAME_CONFIG_DIR}" _arm7_want)
set(ARM7_DRIVER "${CMAKE_SOURCE_DIR}/extracted/files/${_arm7_want}" CACHE FILEPATH
    "ARM7 sound driver translated at build time (interpreted only if missing)")
arm7_driver_check("${GAME_CONFIG_DIR}" "${ARM7_DRIVER}" "${GAME}")
if(NOT EXISTS "${ARM7_DRIVER}" AND NOT SH4RT_TESTS_ONLY)
  message(WARNING "ARM7_DRIVER=${ARM7_DRIVER} does not exist: the sound driver will only be interpreted "
                  "(slower; arm7x logs 0 of 0 chunks valid)")
endif()
set(ARM7_ENTRIES "${GAME_CONFIG_DIR}/arm7_entries.txt" CACHE FILEPATH
    "The driver's entry points behind indirect jumps (D2: config/d2/arm7_entries.txt)")
set(ARM7X_SRC "${CMAKE_BINARY_DIR}/arm7x/arm7x_driver.c")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/arm7x")
set(_arm7x_deps "${RT}/recomp/arm7_recomp.py" "${ARM7_ENTRIES}")
if(EXISTS "${ARM7_DRIVER}")
  list(APPEND _arm7x_deps "${ARM7_DRIVER}")
endif()
add_custom_command(OUTPUT "${ARM7X_SRC}"
  COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/recomp/arm7_recomp.py" --drv "${ARM7_DRIVER}"
          --entries "${ARM7_ENTRIES}" --out "${ARM7X_SRC}"
  DEPENDS ${_arm7x_deps}
  COMMENT "Translating the ARM7 sound driver")
add_library(illbleed_arm7x STATIC "${ARM7X_SRC}")
target_link_libraries(illbleed_arm7x PRIVATE sh4_flags)
if(SH4RT_PREBUILT)
  target_include_directories(illbleed_arm7x PRIVATE "${SH4RT_PREBUILT}/include")
else()
  target_include_directories(illbleed_arm7x PRIVATE ${SH4RT_INCLUDE_DIRS} ${SH4RT_SRC_DIRS})
endif()

# the UTF-8 process code page manifest (runtime/src/utf8.rc, review M2) for
# illbleed.exe and stillbleed-setup.exe; the prebuilt runtime ships it as
# lib/game_manifest.o for the installer's link of the player's build
if(WIN32)
  add_library(illbleed_manifest OBJECT ${RT}/runtime/src/utf8.rc)
endif()
if(SH4RT_PREBUILT)
  set(_pkg_libs sh4rt sh4rt_main)
  if(WIN32)
    list(APPEND _pkg_libs illbleed_overlay)
  endif()
  foreach(_lib ${_pkg_libs})
    string(REPLACE illbleed_overlay game_overlay _libfile "${_lib}")   # (its file name, as below)
    set(_f "${SH4RT_PREBUILT}/lib/${CMAKE_STATIC_LIBRARY_PREFIX}${_libfile}${CMAKE_STATIC_LIBRARY_SUFFIX}")
    if(NOT EXISTS "${_f}")
      message(FATAL_ERROR "prebuilt runtime: ${_f} is missing")
    endif()
    add_library(${_lib} STATIC IMPORTED)
    set_target_properties(${_lib} PROPERTIES IMPORTED_LOCATION "${_f}")
  endforeach()
  set_target_properties(sh4rt PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${SH4RT_PREBUILT}/include")
  target_link_libraries(sh4rt INTERFACE sh4_flags illbleed_arm7x ${SH4RT_PREBUILT_SYSLIBS})
  if(WIN32)
    target_link_libraries(sh4rt INTERFACE illbleed_overlay)
    target_link_libraries(illbleed_overlay INTERFACE ${SH4RT_PREBUILT_OVERLAY_SYSLIBS})
  endif()
  target_link_libraries(sh4rt_main INTERFACE sh4rt)
else()
# The STILLBLEED version (git describe; bug reports, runtime/include/bugreport.h),
# regenerated at every build, rewritten only when it changes (cmake/version.cmake).
set(STILLBLEED_VERSION "" CACHE STRING "Version text to bake in instead of git describe")
set(STILLBLEED_COMMIT "" CACHE STRING "The commit to record instead of git rev-parse (make_release passes it)")
set(VERSION_SRC "${CMAKE_BINARY_DIR}/version/stillbleed_version.c")
# What the build is (the [game] log line, a bug report's system.txt, and the
# exe's bytes as "SH4RT-BUILD: ...", which tools/d2_package.py and the play-test
# gate read): the toolchain, ThinLTO, and the PGO profile by the first 8 hex of
# its SHA-256 (never its path).
if(MINGW)
  set(_flavor "llvm-mingw ${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
elseif(MSVC AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
  set(_flavor "clang-cl ${CMAKE_C_COMPILER_VERSION}")
else()
  set(_flavor "${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
endif()
if(ILLBLEED_LTO)
  string(APPEND _flavor ", ThinLTO")
else()
  string(APPEND _flavor ", no LTO")
endif()
if(ILLBLEED_PGO STREQUAL "GEN")
  string(APPEND _flavor ", PGO instrumented")
elseif(ILLBLEED_PGO)
  file(SHA256 "${ILLBLEED_PGO}" _flavor_pgo)
  string(SUBSTRING "${_flavor_pgo}" 0 8 _flavor_pgo)
  string(APPEND _flavor ", PGO ${_flavor_pgo}")
else()
  string(APPEND _flavor ", no PGO")
endif()
add_custom_target(stillbleed_version
  COMMAND "${CMAKE_COMMAND}" -DSRC=${CMAKE_SOURCE_DIR} -DOUT=${VERSION_SRC} "-DOVERRIDE=${STILLBLEED_VERSION}" "-DGAME=${GAME}"
          "-DCOMMIT=${STILLBLEED_COMMIT}" "-DFLAVOR=${_flavor}"
          -P "${RT}/cmake/version.cmake"
  BYPRODUCTS "${VERSION_SRC}"
  COMMENT "STILLBLEED version")
# libchdr (BSD-3, third_party/libchdr) for .chd images (runtime/src/discimg.c),
# compiled into the runtime archive
include(${RT}/third_party/libchdr/libchdr.cmake)
set_source_files_properties(${LIBCHDR_SOURCES} PROPERTIES
  INCLUDE_DIRECTORIES "${LIBCHDR_INCLUDES}" COMPILE_DEFINITIONS "${LIBCHDR_DEFINES}"
  COMPILE_OPTIONS "${LIBCHDR_COPTS}")
# The software renderer runs no guest FP: it renders under MXCSR 0x1F80 (round
# to nearest) on every thread, set by pvr_soft.c itself, so it is compiled
# without -frounding-math (constrained FP held back its optimisation: about 4%).
# Contraction stays off (no FMA), so every operation, and the picture, is the
# same bit for bit.  No -msse4.1: Windows 10 runs on CPUs without it, and it
# gained only about 2% more.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
  if(MSVC)
    set_source_files_properties(${RT}/runtime/src/pvr_soft.c PROPERTIES COMPILE_OPTIONS "/clang:-fno-rounding-math")
  else()
    set_source_files_properties(${RT}/runtime/src/pvr_soft.c PROPERTIES COMPILE_OPTIONS "-fno-rounding-math")
  endif()
  # ...and without the PGO profile: the training runs the Vulkan renderer, so
  # every pvr_soft.c function has a zero count and would be optimised as cold
  # (the release build's software renderer was slower than a plain build).
  # Without a profile it is optimised as in a plain build.
  if(ILLBLEED_PGO AND NOT ILLBLEED_PGO STREQUAL "GEN")
    if(MSVC)
      set_property(SOURCE ${RT}/runtime/src/pvr_soft.c APPEND PROPERTY COMPILE_OPTIONS "/clang:-fno-profile-instr-use")
    else()
      set_property(SOURCE ${RT}/runtime/src/pvr_soft.c APPEND PROPERTY COMPILE_OPTIONS "-fno-profile-instr-use")
    endif()
  endif()
endif()
add_library(sh4rt STATIC ${SH4RT_SOURCES} "${VERSION_SRC}" ${LIBCHDR_SOURCES})
add_dependencies(sh4rt stillbleed_version)
target_include_directories(sh4rt PRIVATE ${RT}/third_party/libchdr/include)
# the updater unpacks a release zip with the same miniz (runtime/src/updater.c)
target_include_directories(sh4rt PRIVATE ${RT}/third_party/libchdr/deps/miniz-3.1.2)
if(STILLBLEED_UPDATER_TEST)
  target_compile_definitions(sh4rt PRIVATE STILLBLEED_UPDATER_TEST)
endif()
# the translated driver resolves arm7x_builtin_image at link time (not in the archive)
target_link_libraries(sh4rt PUBLIC illbleed_arm7x)
add_library(sh4rt_main STATIC ${RT}/runtime/src/main.c)
target_link_libraries(sh4rt_main PUBLIC sh4rt)
target_include_directories(sh4rt PUBLIC ${SH4RT_INCLUDE_DIRS})
target_include_directories(sh4rt PRIVATE ${SH4RT_SRC_DIRS})
# Vulkan headers (Apache-2.0 OR MIT, third_party/vulkan) for pvr_vk.c; the
# loader vulkan-1.dll is opened at run time, so no SDK or import library.
target_include_directories(sh4rt PRIVATE ${RT}/third_party/vulkan/include)
target_link_libraries(sh4rt PUBLIC sh4_flags)
# In-game overlay menu (runtime/src/overlay*.cpp) with Dear ImGui (MIT,
# third_party/imgui): its own library and flags.  It calls back into sh4rt
# and sh4rt calls it (the MSVC-style linker resolves across both).
if(WIN32)
  sh4rt_glob_by_name(OVERLAY_SOURCES "${RT}/runtime/src/*.cpp" "${CMAKE_SOURCE_DIR}/runtime/src/*.cpp")
  add_library(illbleed_overlay STATIC ${OVERLAY_SOURCES}
    ${RT}/third_party/imgui/imgui.cpp ${RT}/third_party/imgui/imgui_draw.cpp ${RT}/third_party/imgui/imgui_tables.cpp
    ${RT}/third_party/imgui/imgui_widgets.cpp ${RT}/third_party/imgui/backends/imgui_impl_win32.cpp
    ${RT}/third_party/imgui/backends/imgui_impl_vulkan.cpp)
  set_target_properties(illbleed_overlay PROPERTIES OUTPUT_NAME game_overlay)
  target_include_directories(illbleed_overlay PRIVATE ${SH4RT_INCLUDE_DIRS} ${SH4RT_SRC_DIRS} ${RT}/third_party/imgui ${RT}/third_party/vulkan/include)
  # the first-launch screen's update-check row (runtime/include/updater.h)
  target_compile_definitions(illbleed_overlay PRIVATE STILLBLEED_UPDATER)
  target_compile_definitions(illbleed_overlay PRIVATE _CRT_SECURE_NO_WARNINGS IMGUI_IMPL_VULKAN_NO_PROTOTYPES
                             IMGUI_IMPL_WIN32_DISABLE_GAMEPAD IMGUI_DISABLE_DEMO_WINDOWS NOMINMAX)
  if(MSVC)
    target_compile_options(illbleed_overlay PRIVATE $<$<CONFIG:Release>:/O2> /EHsc ${ILLBLEED_EXTRA_CXX})
  else()
    target_compile_options(illbleed_overlay PRIVATE $<$<CONFIG:Release>:-O2> ${ILLBLEED_EXTRA_CXX})
  endif()
  target_link_libraries(sh4rt PUBLIC illbleed_overlay)
  target_link_libraries(illbleed_overlay PUBLIC ${SH4RT_OVERLAY_SYSLIBS})
endif()
target_link_libraries(sh4rt PUBLIC ${SH4RT_SYSLIBS})
# SDL2 (zlib licence) audio and pad backends (docs/PORTABILITY.md, step 4):
# the default off Windows.  On Windows only on request, to test them before
# the Switch: -DILLBLEED_SDL2=ON -DSDL2_DIR=<SDL2-devel-2.x-VC>/cmake, then
# ILLBLEED_AUDIO=sdl / ILLBLEED_PAD=sdl at run time.  WASAPI and XInput stay
# the Windows default, and a build without it is unchanged.
if(WIN32)
  option(ILLBLEED_SDL2 "SDL2 audio and pad backends, selected with ILLBLEED_AUDIO=sdl / ILLBLEED_PAD=sdl" OFF)
else()
  option(ILLBLEED_SDL2 "SDL2 audio and pad backends" ON)
endif()
if(ILLBLEED_SDL2)
  find_package(SDL2 REQUIRED CONFIG)
  target_compile_definitions(sh4rt PRIVATE SH4RT_HAVE_SDL2)
  target_link_libraries(sh4rt PUBLIC SDL2::SDL2)
  if(WIN32)   # SDL2.dll beside the executables of this build
    get_target_property(_sdl2_dll SDL2::SDL2 IMPORTED_LOCATION)
    if(_sdl2_dll)
      file(COPY "${_sdl2_dll}" DESTINATION "${CMAKE_BINARY_DIR}")
    endif()
  endif()
endif()

# the prebuilt-runtime package: cmake --install <build> --component sh4rt --prefix <dir>
string(REPLACE ";" " " _syslibs "${SH4RT_SYSLIBS}")
string(REPLACE ";" " " _ovlibs "${SH4RT_OVERLAY_SYSLIBS}")
# The profile by its hash, never by its path: this file ships in the release
# package, and a path would carry the build machine's folders and user name.
if(ILLBLEED_PGO STREQUAL "GEN")
  set(_pgo_rec "GEN")
elseif(ILLBLEED_PGO)
  file(SHA256 "${ILLBLEED_PGO}" _pgo_sha)
  set(_pgo_rec "sha256:${_pgo_sha}")
else()
  set(_pgo_rec "OFF")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/sh4rt_prebuilt.cmake"
  "# written by CMakeLists.txt: what the prebuilt runtime in this directory was built with\n"
  "set(SH4RT_PREBUILT_COMPILER \"${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION} ${CMAKE_C_SIMULATE_ID}\")\n"
  "set(SH4RT_PREBUILT_LTO \"${ILLBLEED_LTO}\")\n"
  "set(SH4RT_PREBUILT_PGO \"${_pgo_rec}\")\n"
  "set(SH4RT_PREBUILT_SYSLIBS ${_syslibs})\n"
  "set(SH4RT_PREBUILT_OVERLAY_SYSLIBS ${_ovlibs})\n")
set(_pkg_libs sh4rt sh4rt_main)
if(TARGET illbleed_overlay)
  list(APPEND _pkg_libs illbleed_overlay)
endif()
install(TARGETS ${_pkg_libs} ARCHIVE DESTINATION lib COMPONENT sh4rt)
file(GLOB _pkg_headers "${RT}/runtime/include/*.h" "${CMAKE_SOURCE_DIR}/runtime/include/*.h")
install(FILES ${_pkg_headers} ${RT}/runtime/src/arm7_exec.h DESTINATION include COMPONENT sh4rt)
install(FILES "${CMAKE_BINARY_DIR}/sh4rt_prebuilt.cmake" DESTINATION . COMPONENT sh4rt)
# the UTF-8 manifest object, for the installer's link (see illbleed_manifest)
if(WIN32)
  install(FILES $<TARGET_OBJECTS:illbleed_manifest> DESTINATION lib RENAME game_manifest.o COMPONENT sh4rt)
endif()

# ---- the release's installer (tools/setup): stillbleed-setup.exe (the builder
#      core, a console program) and STILLBLEED.exe (the stub with the setup
#      window).  No game code or data in either. ----
if(WIN32)
  set(_chdr_no_miniz ${LIBCHDR_SOURCES})
  list(FILTER _chdr_no_miniz EXCLUDE REGEX "miniz\\.c$")
  add_executable(stillbleed-setup ${RT}/tools/setup/setup.c ${RT}/tools/setup/util.c ${RT}/tools/setup/cacheclean.c ${RT}/tools/setup/disc.c ${RT}/tools/setup/vmuicon.c
                 ${RT}/runtime/src/discimg.c ${RT}/runtime/src/discdata.c ${RT}/runtime/src/bugreport_fmt.c ${RT}/tools/setup/miniz_setup.c ${RT}/runtime/src/utf8.rc
                 ${_chdr_no_miniz})
  if(MSVC)
    target_link_options(stillbleed-setup PRIVATE /MANIFEST:NO)   # utf8.rc carries the manifest
  endif()
  target_include_directories(stillbleed-setup PRIVATE ${SH4RT_INCLUDE_DIRS} ${RT}/tools/setup ${LIBCHDR_INCLUDES})
  set_source_files_properties(${RT}/tools/setup/miniz_setup.c PROPERTIES COMPILE_OPTIONS "${LIBCHDR_COPTS}")
  target_compile_definitions(stillbleed-setup PRIVATE _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
  target_link_libraries(stillbleed-setup PRIVATE bcrypt urlmon wininet shell32 ole32)
  add_executable(STILLBLEED WIN32 ${RT}/tools/setup/stub.c ${RT}/tools/setup/util.c ${RT}/tools/setup/cacheclean.c
                 ${RT}/tools/setup/install.c ${RT}/tools/setup/theme.c ${RT}/runtime/src/bugreport_fmt.c ${RT}/tools/setup/stub.rc)
  target_include_directories(STILLBLEED PRIVATE ${RT}/tools/setup ${SH4RT_INCLUDE_DIRS})
  target_compile_definitions(STILLBLEED PRIVATE _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
  target_link_libraries(STILLBLEED PRIVATE bcrypt comctl32 comdlg32 shell32 ole32 uxtheme dwmapi advapi32)
  if(MINGW)
    target_link_options(STILLBLEED PRIVATE -municode)
  elseif(MSVC)
    target_link_options(STILLBLEED PRIVATE /MANIFEST:NO)   # stub.rc carries the manifest
  endif()
  # The product's names (dc-runtime tools/setup/product.h): stillbleed-setup
  # and STILLBLEED keep STILLBLEED's (the setup tests run on them).  A game
  # with a package descriptor (config/<game>/package.json) also gets its own
  # pair, game-setup and game-stub, with its names (written into
  # product_game.h) and its file names (D2: its setup_exe, stub_exe);
  # tools/make_release.py --game <game> packages those.
  set(_pkg_desc "${GAME_CONFIG_DIR}/package.json")
  if(GAME AND EXISTS "${_pkg_desc}")
    file(READ "${_pkg_desc}" _pkg_json)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_pkg_desc}")
    set(_pkg_h "/* written by CMakeLists.txt from ${GAME}/package.json: do not edit */\n")
    foreach(_kv "PRODUCT_NAME;name" "PRODUCT_GAME;game" "PRODUCT_DISC_DESC;disc_desc" "PRODUCT_STUB_EXE;stub_exe"
                "PRODUCT_SETUP_EXE;setup_exe" "PRODUCT_GAME_EXE;game_exe" "PRODUCT_PUBLISHER;publisher"
                "PRODUCT_DIR;dir" "PRODUCT_INSTALL_MANIFEST;install_manifest" "PRODUCT_WCLASS;window_class"
                "PRODUCT_DATA_NAME;data_name" "PRODUCT_DATA_EXTRA;data_extra" "PRODUCT_INI;ini_name"
                "PRODUCT_PIPELINES;pipelines_name" "PRODUCT_OLD_NAME;old;name" "PRODUCT_OLD_DIR;old;dir"
                "PRODUCT_OLD_STUB_EXE;old;stub_exe" "PRODUCT_OLD_SETUP_EXE;old;setup_exe"
                "PRODUCT_OLD_GAME_EXE;old;game_exe" "PRODUCT_OLD_INSTALL_MANIFEST;old;install_manifest")
      list(POP_FRONT _kv _mac)
      string(JSON _val GET "${_pkg_json}" ${_kv})
      string(APPEND _pkg_h "#define ${_mac} \"${_val}\"\n")
    endforeach()
    string(JSON _val GET "${_pkg_json}" "discs")
    string(APPEND _pkg_h "#define PRODUCT_DISCS ${_val}\n")
    string(JSON _val GET "${_pkg_json}" "setup_exe")
    string(REGEX REPLACE "\\.exe$" "" _val "${_val}")
    string(APPEND _pkg_h "#define PRODUCT_SETUP_CMD \"${_val}\"\n")
    string(JSON _repo GET "${_pkg_json}" "repo")
    # a placeholder repository (OWNER/...: no public repository yet) gives
    # no support link: the Installed apps entry has no URLInfoAbout
    if(_repo STREQUAL "" OR _repo MATCHES "^OWNER/")
      string(APPEND _pkg_h "#define PRODUCT_URL \"\"\n")
    else()
      string(APPEND _pkg_h "#define PRODUCT_URL \"https://github.com/${_repo}\"\n")
      string(APPEND _pkg_h "#define PRODUCT_TOOLCHAIN_REPO \"${_repo}\"\n")
    endif()
    # update_repo "" (as the runtime's game_text): no update check box or question in setup
    string(JSON _upd ERROR_VARIABLE _upd_err GET "${_pkg_json}" "update_repo")
    if(NOT _upd_err AND _upd STREQUAL "")
      string(APPEND _pkg_h "#define PRODUCT_UPDATES 0\n")
    endif()
    # vmu_icon: where setup finds the game's VMU save icon (product.h): "vms" =
    # the save code's VMS descriptions (D2), else the save file name it sits in
    # front of; without the key, STILLBLEED's ILLBLEED.SAV
    string(JSON _vicon ERROR_VARIABLE _vicon_err GET "${_pkg_json}" "vmu_icon")
    if(NOT _vicon_err AND _vicon STREQUAL "vms")
      string(APPEND _pkg_h "#define PRODUCT_ICON_VMS 1\n")
    elseif(NOT _vicon_err AND NOT _vicon STREQUAL "")
      string(APPEND _pkg_h "#define PRODUCT_SAVE_NAME \"${_vicon}\"\n")
    endif()
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/product")
    file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/product/product_game.h" CONTENT "${_pkg_h}")
    string(JSON _stub GET "${_pkg_json}" "stub_exe")
    string(JSON _setup GET "${_pkg_json}" "setup_exe")
    string(JSON _game_exe GET "${_pkg_json}" "game_exe")
    string(REGEX REPLACE "\\.exe$" "" _stub "${_stub}")
    string(REGEX REPLACE "\\.exe$" "" _setup "${_setup}")
    foreach(_pair "game-setup;stillbleed-setup" "game-stub;STILLBLEED")
      list(GET _pair 0 _t)
      list(GET _pair 1 _from)
      get_target_property(_srcs ${_from} SOURCES)
      get_target_property(_incs ${_from} INCLUDE_DIRECTORIES)
      get_target_property(_defs ${_from} COMPILE_DEFINITIONS)
      get_target_property(_libs ${_from} LINK_LIBRARIES)
      get_target_property(_lopts ${_from} LINK_OPTIONS)
      if(_t STREQUAL "game-stub")
        add_executable(${_t} WIN32 ${_srcs})
      else()
        add_executable(${_t} ${_srcs})
      endif()
      target_include_directories(${_t} PRIVATE "${CMAKE_BINARY_DIR}/product" ${_incs})
      target_compile_definitions(${_t} PRIVATE PRODUCT_GAME_HEADER ${_defs})
      target_link_libraries(${_t} PRIVATE ${_libs})
      if(_lopts)
        target_link_options(${_t} PRIVATE ${_lopts})
      endif()
    endforeach()
    set_target_properties(game-setup PROPERTIES OUTPUT_NAME "${_setup}")
    set_target_properties(game-stub PROPERTIES OUTPUT_NAME "${_stub}")
  endif()
  # The setup's test hooks (STILLBLEED_TEST_FREE_BYTES, STILLBLEED_TEST_DATA_FAIL:
  # tests/setup/test_setup_set.py) are compiled only into test copies,
  # <setup>-hooks, built under setup-test\ with the shipped file names; the
  # shipped setups never honour them (ctest setup_no_test_hook; code review
  # D2-2b point 4).  The stubs' (STILLBLEED_TEST_UNINSTALL_KEY,
  # STILLBLEED_TEST_SHORTCUTS: tests/setup/test_install_flow.py) likewise:
  # <stub>-hooks under setup-test\.
  foreach(_from stillbleed-setup game-setup STILLBLEED game-stub)
    if(TARGET ${_from})
      get_target_property(_win ${_from} WIN32_EXECUTABLE)
      get_target_property(_srcs ${_from} SOURCES)
      get_target_property(_incs ${_from} INCLUDE_DIRECTORIES)
      get_target_property(_defs ${_from} COMPILE_DEFINITIONS)
      get_target_property(_libs ${_from} LINK_LIBRARIES)
      get_target_property(_lopts ${_from} LINK_OPTIONS)
      get_target_property(_oname ${_from} OUTPUT_NAME)
      if(NOT _oname)
        set(_oname ${_from})
      endif()
      if(_win)
        add_executable(${_from}-hooks WIN32 ${_srcs})
      else()
        add_executable(${_from}-hooks ${_srcs})
      endif()
      target_include_directories(${_from}-hooks PRIVATE ${_incs})
      target_compile_definitions(${_from}-hooks PRIVATE SETUP_TEST_HOOKS ${_defs})
      target_link_libraries(${_from}-hooks PRIVATE ${_libs})
      if(_lopts)
        target_link_options(${_from}-hooks PRIVATE ${_lopts})
      endif()
      set_target_properties(${_from}-hooks PROPERTIES OUTPUT_NAME "${_oname}"
                            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/setup-test")
    endif()
  endforeach()
endif()
endif()   # SH4RT_PREBUILT
if(MINGW)
  # self-contained exe: libc++ and libunwind linked in (only system DLLs and the UCRT)
  add_link_options(-static)
endif()

enable_testing()
if(NOT SH4RT_PREBUILT)
# ---- tests (no generated code required: stub_funcs.c supplies an empty table) ----
add_executable(test_helpers ${RT}/runtime/tests/test_helpers.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_helpers PRIVATE sh4rt)
add_test(NAME test_helpers COMMAND test_helpers)
endif()
# the ARM7 driver check (cmake/arm7_driver.cmake): D2 refuses Illbleed's
# MANATEE.DRV and takes DOLPHIN.DRV; Illbleed takes MANATEE.DRV
add_test(NAME arm7_driver_check_d2_refuses_manatee
         COMMAND "${CMAKE_COMMAND}" -DGAME=d2 "-DGAME_CONFIG_DIR=${CMAKE_SOURCE_DIR}/config/d2"
                 -DARM7_DRIVER=x/files/AMAZON/MANATEE.DRV -P "${RT}/cmake/arm7_driver.cmake")
set_tests_properties(arm7_driver_check_d2_refuses_manatee PROPERTIES PASS_REGULAR_EXPRESSION "is not this game's driver")
add_test(NAME arm7_driver_check_d2_dolphin
         COMMAND "${CMAKE_COMMAND}" -DGAME=d2 "-DGAME_CONFIG_DIR=${CMAKE_SOURCE_DIR}/config/d2"
                 -DARM7_DRIVER=x/files/DOLPHIN.DRV -P "${RT}/cmake/arm7_driver.cmake")
add_test(NAME arm7_driver_check_illbleed_manatee
         COMMAND "${CMAKE_COMMAND}" "-DGAME_CONFIG_DIR=${CMAKE_SOURCE_DIR}/config"
                 -DARM7_DRIVER=x/files/AMAZON/MANATEE.DRV -P "${RT}/cmake/arm7_driver.cmake")
if(ILLBLEED_PYTHON)
  # the merge-friction tools (docs/DEVELOPING.md "Merge friction"): changelog
  # fragments and lesson numbers, on scratch files; and this tree's fragments
  # (the developers' own tools are not in the public tree, tools/public_snapshot.py)
  if(EXISTS "${CMAKE_SOURCE_DIR}/tools/test_merge_tools.py")
    add_test(NAME merge_tools COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/test_merge_tools.py")
    add_test(NAME changelog_fragments COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/changelog_fold.py" --check)
  endif()
  # the test tools' own logic (run environments, file names, scripts, the game-split scan)
  add_test(NAME tool_fixes COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/test_tool_fixes.py")
endif()

# ---- game executable ----
if(NOT SH4RT_TESTS_ONLY)
  if(NOT EXISTS "${GEN_DIR}/funcs.h")
    message(FATAL_ERROR "GEN_DIR=${GEN_DIR} has no funcs.h; run the recompiler first, "
                        "pass -DGEN_DIR=<dir>, or configure with -DSH4RT_TESTS_ONLY=ON")
  endif()
  file(GLOB GEN_SOURCES CONFIGURE_DEPENDS "${GEN_DIR}/*.c")
  # compiled once, linked into the game and into test_gdfs
  add_library(illbleed_gen OBJECT ${GEN_SOURCES})
  target_include_directories(illbleed_gen PRIVATE "${GEN_DIR}")
  target_link_libraries(illbleed_gen PRIVATE sh4rt)
  add_executable(illbleed $<TARGET_OBJECTS:illbleed_gen>)
  target_link_libraries(illbleed PRIVATE sh4rt_main sh4rt)
  if(NINTENDO_SWITCH)
    target_link_libraries(illbleed PRIVATE deko3d)   # pvr_dk.c (libdeko3d.a, in libnx's portlib folder)
  endif()
  if(NINTENDO_SWITCH)
    # homebrew .nro (docs/PORTABILITY.md step 5); run in Ryujinx with
    # Ryujinx.exe --no-gui <illbleed.nro>
    nx_generate_nacp(illbleed.nacp NAME "STILLBLEED" AUTHOR "Recompost" VERSION "0.0.1")
    nx_create_nro(illbleed NACP illbleed.nacp)
  endif()
  if(WIN32)
    target_sources(illbleed PRIVATE $<TARGET_OBJECTS:illbleed_manifest>)
    if(MSVC)
      target_link_options(illbleed PRIVATE /MANIFEST:NO)   # utf8.rc carries the manifest
    endif()
  endif()
  # golden guest-state hashes along boot_to_gameplay (tools/golden.py; SKIPs
  # without extracted/files/1ST_READ.BIN)
  find_program(ILLBLEED_PYTHON NAMES python3 python)
  if(ILLBLEED_PYTHON)
    # every <game config>/extra_functions.txt entry is in GEN_DIR's functions.txt,
    # so none of the run-time-found routines falls back to the interpreter
    add_test(NAME extra_functions_translated
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/check_extra_functions.py" "${GEN_DIR}"
                     "${GAME_CONFIG_DIR}/extra_functions.txt")
    set_tests_properties(extra_functions_translated PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    # static sweep: resume points after calls to functions that return twice
    # (<game config>/returns_twice.txt) and entry-shaped targets in
    # function-pointer tables must all be translated (tools/check_code_pointers.py)
    add_test(NAME code_pointers_translated
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/check_code_pointers.py"
                     "${CMAKE_SOURCE_DIR}/extracted/files/1ST_READ.BIN" "${GEN_DIR}" --config "${GAME_CONFIG_DIR}")
    set_tests_properties(code_pointers_translated PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    # ILLBLEED_WINDOW=0 opens no window and changes no display mode even with
    # exclusive fullscreen requested (tools/headless_check.py; SKIPs likewise)
    if(WIN32)
      add_test(NAME headless_no_window
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/headless_check.py"
                       $<TARGET_FILE:illbleed> "${CMAKE_SOURCE_DIR}/extracted/files/1ST_READ.BIN")
      set_tests_properties(headless_no_window PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
      # settings saved on every way out: the first-launch answer, Quit, exit()
      # with Settings open, Ctrl+Break, a killed process (the autosave), an
      # unwritable path (tools/settings_exit_check.py; SKIPs likewise)
      add_test(NAME settings_exit
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/settings_exit_check.py"
                       --exe $<TARGET_FILE:illbleed>)
      set_tests_properties(settings_exit PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
      # a crash leaves its address, stack and a minidump in the log
      # (tools/crash_report_check.py, ILLBLEED_TEST_CRASH_AT; SKIPs likewise)
      add_test(NAME crash_report
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/crash_report_check.py"
                       --exe $<TARGET_FILE:illbleed>)
      set_tests_properties(crash_report PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
      # bug reports end to end: the picture strip (strip.png / strip.txt,
      # runtime/include/picstrip.h), with the GPU and the software renderer, and
      # off (tools/bugreport_check.py; SKIPs likewise)
      add_test(NAME bugreport_strip
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/bugreport_check.py"
                       --exe $<TARGET_FILE:illbleed>)
      set_tests_properties(bugreport_strip PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
      # a bug report's replay (runtime/include/replay.h): a synthetic report
      # (an input script from a state, a save 600 vblanks in as the base, the
      # report 3700 after the start) replayed with ILLBLEED_REPLAY alone must
      # stay in step and give the record run's state hash
      # (tools/replay_check.py; D2 from D2_PLANE_OUTSIDE_STATE, Illbleed from
      # boot with the base saved at vblank 1500; SKIPs likewise)
      if(GAME STREQUAL "d2")
        set(_replay_from --state-env D2_PLANE_OUTSIDE_STATE --save-at 600)
      else()
        set(_replay_from --save-at 1500)
      endif()
      add_test(NAME bugreport_replay
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/replay_check.py"
                       --exe $<TARGET_FILE:illbleed> ${_replay_from})
      set_tests_properties(bugreport_replay PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
      # no save near the report: its base is a snapshot the run kept in memory
      # (savestate.c roll_point, every 30 s here, taken in a rest of the input),
      # coded and written by the report's worker; the replay from it must give
      # the record's hash
      if(GAME STREQUAL "d2")
        set(_replay_snap --state-env D2_PLANE_OUTSIDE_STATE --snapshot-seconds 30)
      else()
        set(_replay_snap --save-at 1500 --snapshot-seconds 30)
      endif()
      add_test(NAME bugreport_replay_snapshot
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/replay_check.py"
                       --exe $<TARGET_FILE:illbleed> ${_replay_snap})
      set_tests_properties(bugreport_replay_snapshot PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
      # the same with every snapshot out of memory (ILLBLEED_TEST_SNAPSHOT_OOM):
      # skipped, not fatal; the base is then the start state, in step
      add_test(NAME bugreport_replay_snapshot_oom
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/replay_check.py"
                       --exe $<TARGET_FILE:illbleed> ${_replay_snap} --snapshot-oom)
      set_tests_properties(bugreport_replay_snapshot_oom PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
      # the pipeline cache across versions: a file from other shaders keeps
      # its key list and the warm-up builds them; the old format is read;
      # another key layout is ignored (tools/pipecache_check.py; SKIPs likewise,
      # or without a Vulkan device)
      add_test(NAME pipecache_versions
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/pipecache_check.py"
                       --exe $<TARGET_FILE:illbleed>)
      set_tests_properties(pipecache_versions PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
      # the game's golden route with the Vulkan validation layer on: any
      # message fails (tools/vk_validation_check.py; lesson 94).  SKIPs without
      # the Vulkan SDK's layer (VULKAN_SDK or C:\VulkanSDK\*), a Vulkan device
      # or the game files
      if(GAME STREQUAL "d2")
        set(_vkval_game d2)
      else()
        set(_vkval_game illbleed)
      endif()
      add_test(NAME vk_validation
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/vk_validation_check.py"
                       --exe $<TARGET_FILE:illbleed> --game ${_vkval_game})
      set_tests_properties(vk_validation PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 3600)
    endif()
  endif()
  if(ILLBLEED_PYTHON AND NOT GAME)
    add_test(NAME golden_boot_to_gameplay
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/golden.py" --exe $<TARGET_FILE:illbleed>)
    set_tests_properties(golden_boot_to_gameplay PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
    # save-state round trip: save at the title and in the park, load, same
    # hashes at vblank 1100 (tools/savestate_roundtrip.py; SKIPs likewise)
    add_test(NAME savestate_roundtrip
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/savestate_roundtrip.py"
                     --exe $<TARGET_FILE:illbleed> --at 150,960 --hash 1100)
    set_tests_properties(savestate_roundtrip PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
    # the quick menu's Quick save / Quick load are F5 / F9: same safe point, same
    # hashes after loading either save (tools/quickmenu_equiv.py; SKIPs likewise)
    add_test(NAME quickmenu_equiv
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/quickmenu_equiv.py"
                     --exe $<TARGET_FILE:illbleed>)
    set_tests_properties(quickmenu_equiv PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    if(WIN32 AND EXISTS "${CMAKE_SOURCE_DIR}/tools/vmucards_check.py")
      # two memory cards: the game's save screen offers card B1 and saving to
      # it writes vmu_b1.bin (tools/vmucards_check.py; SKIPs likewise)
      add_test(NAME vmucards_save_b1
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/vmucards_check.py"
                       $<TARGET_FILE:illbleed> "${CMAKE_SOURCE_DIR}/extracted/files/1ST_READ.BIN")
      set_tests_properties(vmucards_save_b1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 960)
    endif()
  endif()
  if(ILLBLEED_PYTHON AND GAME STREQUAL "d2")
    # D2's golden route, boot to walking in the cabin (tests/golden/
    # d2_boot_to_cabin.*; SKIPs without the disc image: ILLBLEED_GDI or
    # extracted/disc_image.txt), also in foreign time zones (the clock is fixed
    # with ILLBLEED_RTC, so the hashes must not change)
    add_test(NAME golden_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/golden.py" --game d2 --exe $<TARGET_FILE:illbleed>)
    set_tests_properties(golden_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    foreach(tz "JST-9" "PST8PDT" "NST3:30NDT")
      string(REGEX REPLACE "[^A-Za-z0-9]" "_" tzname "${tz}")
      add_test(NAME golden_d2_tz_${tzname}
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/golden.py" --game d2 --exe $<TARGET_FILE:illbleed>)
      set_tests_properties(golden_d2_tz_${tzname} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800 ENVIRONMENT "TZ=${tz}")
      list(APPEND D2_GAME_TESTS golden_d2_tz_${tzname})
    endforeach()
    list(APPEND D2_GAME_TESTS golden_d2)
    # save-state round trips (tools/savestate_roundtrip.py; SKIPs likewise):
    # at the title and in the cabin, along the golden route, and across the
    # automatic disc swap (boot with disc 2 in, Start Game asks for disc 1):
    # saved before the request, while the swap waits, and with the lid open
    add_test(NAME savestate_roundtrip_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/savestate_roundtrip.py" --game d2
                     --exe $<TARGET_FILE:illbleed> --script "${CMAKE_SOURCE_DIR}/tests/golden/d2_boot_to_cabin.script"
                     --no-exit --at 1500,37700 --hash 38150,38250)
    set_tests_properties(savestate_roundtrip_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    add_test(NAME savestate_roundtrip_d2_disc
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/savestate_roundtrip.py" --game d2
                     --exe $<TARGET_FILE:illbleed> --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_auto_disc.txt"
                     --no-exit --env ILLBLEED_DISC=2 --at 1600,1830,1870 --hash 2700,2800)
    set_tests_properties(savestate_roundtrip_d2_disc PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    # the owner's build-2 report: a save on the memory card (made on the golden
    # route), a new boot, Load Game, the cabin, F5 with fast loading on (as in
    # Enhanced): the quick save must be written within 2 s and continue exactly
    add_test(NAME savestate_roundtrip_d2_card
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/savestate_roundtrip.py" --game d2
                     --exe $<TARGET_FILE:illbleed>
                     --prep "${CMAKE_SOURCE_DIR}/tests/golden/d2_boot_to_cabin.script,${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_card_save.txt"
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_card_load.txt"
                     --quick --env ILLBLEED_FAST_LOADING=1 --at 2000,4200 --hash 5300,5400)
    set_tests_properties(savestate_roundtrip_d2_card PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS savestate_roundtrip_d2 savestate_roundtrip_d2_disc savestate_roundtrip_d2_card)
    # card saves survive a quick load (1.0.3): the game reads the card anew when
    # the loaded state's is another (tools/d2_card_quickload_check.py)
    add_test(NAME d2_card_quickload
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_card_quickload_check.py" --exe $<TARGET_FILE:illbleed>)
    set_tests_properties(d2_card_quickload PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_card_quickload)
    # F9 / Shift+F9 after a watchdog stop: the load continues the game exactly
    # as a normal load (tools/watchdog_recover_check.py; SKIPs likewise)
    add_test(NAME watchdog_recover_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/watchdog_recover_check.py"
                     --exe $<TARGET_FILE:illbleed>)
    set_tests_properties(watchdog_recover_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
    list(APPEND D2_GAME_TESTS watchdog_recover_d2)
    # the quick menu's Quick save / load are F5 / F9 (tools/quickmenu_equiv.py --game d2:
    # from a copy of D2_PLANE_STATE; SKIPs without)
    # the quick menu's Quick save / Quick load are F5 / F9 in D2 too, from a
    # save state in the crashed plane (D2_PLANE_STATE, a copy is used; SKIPs
    # without one: a player's state is never in the repository)
    add_test(NAME quickmenu_equiv_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/quickmenu_equiv.py" --game d2
                     --state-env D2_PLANE_STATE --exe $<TARGET_FILE:illbleed>)
    set_tests_properties(quickmenu_equiv_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
    list(APPEND D2_GAME_TESTS quickmenu_equiv_d2)
    # Esc: in a scene it is the cutscene fast-forward's (the quick menu does
    # not open); on foot it opens the quick menu (D2_PLANE_STATE; SKIPs without)
    add_test(NAME d2_esc_scene
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_esc_scene.txt"
                     --env "ILLBLEED_OVERLAY_CLICKS=2200:esc" --env ILLBLEED_CUTSCENE_FAST_FORWARD=1
                     --expect "Esc: left to the game" --reject "quick menu open")
    set_tests_properties(d2_esc_scene PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    add_test(NAME d2_esc_play
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_esc_play.txt" --state-env D2_PLANE_STATE
                     --env "ILLBLEED_OVERLAY_CLICKS=55760:esc;55780:qmback"
                     --expect "quick menu open" --expect "quick menu closed" --reject "Esc: left to the game")
    set_tests_properties(d2_esc_play PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_esc_scene d2_esc_play)
    # the quick menu over the boot (tools/input_scripts/d2_qm_boot.txt), the
    # shared overlay's paths: a slider clicked with the ini's value off its
    # 5-grid (volume 33) goes straight to the value clicked (it looped for ever)
    add_test(NAME qm_slider_offgrid_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_qm_boot.txt" --timeout 300
                     --env "ILLBLEED_OVERLAY_CLICKS=600:quick;610:qmslide=Volume:0.5;620:close" --env ILLBLEED_VOLUME=33
                     --expect "click test: Volume 33 -> 50" --expect "v620 close -> menu closed, game pad live")
    set_tests_properties(qm_slider_offgrid_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 400)
    # Shift+F1 over the quick menu with developer mode off: the menu stays
    # open and the game's pad stays held (it closed the menu and left the
    # game running with dead controls)
    add_test(NAME qm_shift_f1_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_qm_boot.txt" --timeout 300
                     --env "ILLBLEED_OVERLAY_CLICKS=600:quick;610:shiftf1;620:close"
                     --expect "developer menu: developer mode is off" --expect "v610 shiftf1 -> menu quick, game pad held idle"
                     --expect "v620 close -> menu closed, game pad live" --reject "menu closed, game pad held idle")
    set_tests_properties(qm_shift_f1_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 400)
    # "Quit game" chosen with Enter: the question stays up (the same key
    # answered it, Cancel, in the frame it opened)
    add_test(NAME qm_quit_key_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_qm_boot.txt" --timeout 300
                     --env "ILLBLEED_OVERLAY_CLICKS=600:quick;610:qmfocus=Quit game;620:key=Enter;630:key=Right;640:close"
                     --expect "quit: asking" --expect "v620 key=Enter -> menu quick, .*[(]quit question[)]"
                     --expect "v630 key=Right -> menu quick, .*[(]quit question[)]" --reject "quit: cancelled")
    set_tests_properties(qm_quit_key_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 400)
    # a quick save from the menu that cannot be written (its folder under a
    # file): the row stops saying "Saving..." (it said so until the menu shut)
    add_test(NAME qm_save_fail_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_qm_boot.txt" --timeout 300
                     --env "ILLBLEED_OVERLAY_CLICKS=600:quick;610:qm=Quick save;650:qmfocus=Quick save;700:close"
                     --env ILLBLEED_QUICK_SAVES=1 --env "ILLBLEED_SAVESTATE_DIR=$<TARGET_FILE:illbleed>/nodir"
                     --expect "savestate. cannot write" --expect "quick save ended without saving")
    set_tests_properties(qm_save_fail_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 400)
    # Title screen (D2's own soft reset, d2_game.c d2_title_words): at boot
    # (the logos) the quick menu's row asks nothing and presses nothing
    add_test(NAME qm_no_title_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_qm_boot.txt" --timeout 300
                     --env "ILLBLEED_OVERLAY_CLICKS=600:quick;610:qm=Title screen;620:qmfocus=Quit game;630:close"
                     --reject "title question" --reject "return to title: (asking|pressing)")
    set_tests_properties(qm_no_title_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 400)
    # ... and in play Settings > Title screen asks, presses A+B+X+Y + Start,
    # and the game is at its title ~300 vblanks later; there the row is greyed
    # (a click asks nothing).  From D2_PLANE_OUTSIDE_STATE (vblank 80001)
    add_test(NAME d2_title_reset
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_title_reset.txt"
                     --state-env D2_PLANE_OUTSIDE_STATE
                     --env "ILLBLEED_OVERLAY_CLICKS=80100:open=display;80102:click=Title screen;80106:click=Return##title;80800:open=display;80802:click=Title screen;80806:close"
                     --expect "=1:return to title: asking" --expect "=1:return to title: pressing A[+]B[+]X[+]Y, then Start, from vblank [0-9]+ [(]game mode 2[)]"
                     --expect "return to title: the game is resetting" --expect "return to title: at the title screen"
                     --reject "return to title: the game did not reset" --reject "game requested BIOS")
    set_tests_properties(d2_title_reset PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
    list(APPEND D2_GAME_TESTS qm_slider_offgrid_d2 qm_shift_f1_d2 qm_quit_key_d2 qm_save_fail_d2 qm_no_title_d2 d2_title_reset)
    # the pad's Back + RB / LB quick chord fires once per press: Back held,
    # LB, then RB added and LB let go is one quick load and no quick save (it
    # fired again for RB, and the save replaced the load still waiting)
    add_test(NAME qm_chord_once_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_qm_chord.txt" --timeout 300
                     --env ILLBLEED_PAD_QUICK_CHORD=1
                     --expect "=1:Back [+] LB: quick load" --reject "Back [+] RB: quick save" --reject "not taken: a load is waiting")
    set_tests_properties(qm_chord_once_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 400)
    list(APPEND D2_GAME_TESTS qm_chord_once_d2)
    # the Assists column's Left / Right as Settings' switch: Left on an assist
    # that is off goes back (the column closes) and does not switch it on; a
    # held Right switches it on once and a held Left off once (no key repeat;
    # it flipped about 20 times a second); Left again goes back
    add_test(NAME qm_assist_lr_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_qm_boot.txt" --timeout 300
                     --env "ILLBLEED_OVERLAY_CLICKS=600:quick;610:qmfocus=Assists;611:key=Right;613:key=Left;615:key=Right;617:keyhold=Right,60;619:keyhold=Left,60;621:keyhold=Left,60;630:close"
                     --expect "v611 quick menu column 3$" --expect "v613 quick menu column 0$" --expect "v615 quick menu column 3$"
                     --expect "v617 quick menu column 3$" --expect "v619 quick menu column 3$" --expect "v621 quick menu column 0$"
                     --expect "=1:assist \"No random encounters\" on" --expect "=1:assist \"No random encounters\" off"
                     --expect "v630 close -> menu closed")
    set_tests_properties(qm_assist_lr_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 400)
    list(APPEND D2_GAME_TESTS qm_assist_lr_d2)
    # the click test's qmassist=<k> refuses a row outside the Assists column
    # (the cursor was drawn off the list)
    add_test(NAME qm_assist_row_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_qm_boot.txt" --timeout 300
                     --env "ILLBLEED_OVERLAY_CLICKS=600:quick;610:qmassist=7;612:qmassist=-1;620:close"
                     --expect "no Assists row 7" --expect "no Assists row -1" --expect "v612 quick menu column 0$"
                     --reject "quick menu: assist ")
    set_tests_properties(qm_assist_row_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 400)
    list(APPEND D2_GAME_TESTS qm_assist_row_d2)
    # Up / Down go round the list on a fresh press: Up on Resume is Quit game,
    # Down on Quit game is Resume; held, key repeat stops at the end (Resume /
    # Quit game) and never goes round; Up from Quit is the Title screen row
    # (shown in D2 since 0.5.6, greyed at boot); the Camera column goes round
    # the same way
    add_test(NAME qm_wrap_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_qm_boot.txt" --timeout 300
                     --env "ILLBLEED_OVERLAY_CLICKS=600:quick;610:key=Up;612:key=Down;614:qmfocus=Quick load;615:keyhold=Up,60;617:qmfocus=Controls;618:keyhold=Down,60;620:key=Up;622:qmfocus=Camera / movement;623:qmright;624:key=Up;625:key=Down;626:key=Down;627:keyhold=Up,60;630:close"
                     --expect "v610 quick menu row \"Quit game\", column row 0$" --expect "v612 quick menu row \"Resume\""
                     --expect "v615 quick menu row \"Resume\"" --expect "v618 quick menu row \"Quit game\""
                     --expect "v620 quick menu row \"Title screen\"" --expect "v623 quick menu column 2$"
                     --expect "v624 quick menu row \"Camera / movement\", column row 2$"
                     --expect "v625 quick menu row \"Camera / movement\", column row 0$"
                     --expect "v627 quick menu row \"Camera / movement\", column row 0$" --expect "v627 quick menu column 2$"
                     --expect "v630 close -> menu closed")
    set_tests_properties(qm_wrap_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 400)
    list(APPEND D2_GAME_TESTS qm_wrap_d2)

    # D2's host features (runtime/src/d2_game.c), each a route whose waits on
    # the game's state words are its assertions (tools/d2_route_check.py):
    # the movie skip (a short Start press still pauses; held Start and Esc skip)
    add_test(NAME d2_movie_skip
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_movie_skip.txt"
                     --expect "movie skip [(]Start held[)]" --expect "movie skip [(]Esc / Enter[)]"
                     --expect "2:movie skipped [(]status")
    set_tests_properties(d2_movie_skip PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_movie_skip)
    # the quick menu over a movie, closed while Esc is held: the movie plays
    # on (it was skipped); a fresh Esc after that still skips it
    add_test(NAME d2_movie_menu_esc
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_movie_menu_esc.txt"
                     --env "ILLBLEED_OVERLAY_CLICKS=2072:quick;2112:close"
                     --expect "v2072 quick -> menu quick" --expect "v2112 close -> menu closed"
                     --reject "vblank 2(0[7-9]|1[0-9]|2[0-6])[0-9]: movie skip" --expect "vblank 2(2[7-9]|3[0-9])[0-9]: movie skip [(]Esc / Enter[)]")
    set_tests_properties(d2_movie_menu_esc PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_movie_menu_esc)
    # the first-person look's Enhanced controls (d2_game.c): the golden route
    # to the cabin, then d2_first_person.txt (its waits check the game's look)
    add_test(NAME d2_first_person
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tests/golden/d2_boot_to_cabin.script,${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_first_person.txt"
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_LOOK_LOG=1
                     --expect "look options: toggle 1, right stick 1.*RB = Y, LB map 1"
                     --expect "2:first-person look on [(]toggle[)]" --expect "first-person look centred [(]R3[)]"
                     --expect "first-person look released [(]not exploring[)]" --expect "the mouse turned the look"
                     --expect "=2:mouse look: on" --expect "=1:mouse look: ended by a direction"
                     --expect "=2:mouse look: ended by Y" --expect "the mouse looks done")
    set_tests_properties(d2_first_person PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500)   # the golden route first: ~620 s alone, more under -j3
    list(APPEND D2_GAME_TESTS d2_first_person)
    # LB opens the map in the cabin (d2_game.c "The map from LB", Enhanced):
    # the golden route to the cabin, then d2_lb_map_cabin.txt: the cabin's
    # own Start check opens the status screen, its map shown, one B back to
    # play; LB on a status screen already open is not taken
    add_test(NAME d2_lb_map_cabin
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tests/golden/d2_boot_to_cabin.script,${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_lb_map_cabin.txt"
                     --env ILLBLEED_PRESET=enhanced
                     --expect "=1:LB map: LB [(]mode 0x" --expect "=1:LB map: the map is shown"
                     --expect "=1:LB map: B on the map: back to play" --expect "=1:LB map: the status screen is closed"
                     --reject "LB map.*(stopped|not opened|not now|not here)")
    set_tests_properties(d2_lb_map_cabin PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1500)   # the golden route first
    list(APPEND D2_GAME_TESTS d2_lb_map_cabin)
    # the right-stick free camera (d2_game.c) on foot outdoors: needs a card
    # saved at the Mountain Hut (D2_FREE_ROAM_CARD, a copy is used; SKIPs
    # without one: a player's save is never in the repository)
    add_test(NAME d2_free_camera
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_free_camera.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_CAM_LOG=1
                     --expect "free camera v=.* yaw -[0-9.]+ pitch" --expect "free camera v=.* dist -0[.][1-9]"
                     --expect "free camera centred [(]R3[)]" --expect "free camera back to the game's [(]not free roam")
    set_tests_properties(d2_free_camera PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_free_camera)
    # the first encounter outdoors at 16:9 (Enhanced): the enemies' coroutines
    # (D2's context restore, config/d2/unwinds.txt) and the fight's marks
    # (njProjectScreen's exit hook); 0.2.0 locked up here.  The same card as
    # d2_free_camera (SKIPs without one).  Its walk (stick up from the hut's
    # door) is a tank route: Enhanced's modern movement would walk Laura away
    # from the camera instead (heading -98, not -20), where she is stopped
    # by the scenery and never meets an encounter: movement stays tank here
    add_test(NAME d2_outdoor_fight
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_outdoor_fight.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0
                     --env ILLBLEED_ASPECT=16:9 --env ILLBLEED_D2_WIDE_LOG=2
                     --expect "the encounter" --expect "the fight is over" --expect "njProjectScreen from"
                     --reject "main loop's stack moved" --reject "unknown syscall target"
                     --reject "unresolved indirect call" --reject "stopped responding")
    set_tests_properties(d2_outdoor_fight PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
    list(APPEND D2_GAME_TESTS d2_outdoor_fight)
    # the assists Invincibility and One-hit kills (d2_game.c damage_entry):
    # off, the creatures' hits lower Laura's life (she dies before a creature
    # comes in front); Invincibility alone, her life stays and a creature takes
    # many shots; both on, every creature dies to its first hit
    add_test(NAME d2_assists_fight_off
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_assists_fight.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0
                     --expect "the encounter" --expect "the fight is over"
                     --expect "hit [0-9]+: Laura, [0-9.]+ damage, life ([0-9.]+) -> (?!\\1)[0-9.]+$"
                     --reject "invincibility|one-hit kills" --reject "stopped responding")
    add_test(NAME d2_assists_fight_kills_off
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_assists_fight.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0 --env ILLBLEED_CHEAT_INVINCIBLE=1
                     --expect "the encounter" --expect "the fight is over"
                     --expect "hit [0-9]+: Laura, .*[(]invincibility: none taken[)]"
                     --expect "an enemy [0-9A-F]+ [(]life given [0-9]+, behaviour [0-9A-F]+[)], .*; it dies after ([2-9]|[1-9][0-9]+) hits$"
                     --reject "hit [0-9]+: Laura, [0-9.]+ damage, life ([0-9.]+) -> (?!\\1 )"
                     --reject "one-hit kills" --reject "stopped responding")
    add_test(NAME d2_assists_fight_on
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_assists_fight.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0
                     --env ILLBLEED_CHEAT_INVINCIBLE=1 --env ILLBLEED_CHEAT_ONE_HIT_KILL=1
                     --expect "the encounter" --expect "the fight is over"
                     --expect "hit [0-9]+: Laura, .*[(]invincibility: none taken[)]"
                     --expect "fight set up [(]random encounter[)]"
                     --expect "[(]one-hit kills: all of it[)]; it dies after 1 hit$"
                     --reject "hit [0-9]+: Laura, [0-9.]+ damage, life ([0-9.]+) -> (?!\\1 )"
                     --reject "; [0-9]+ hits?$" --reject "stopped responding")
    # One-hit kills in a story fight (a fight not set up by the step roll: the
    # bosses, the lunchbox's; here a random one saved and loaded, which counts
    # as the story's).  Its creatures' own code reads no share of the life they
    # were given (d2_game.c staged_mark: the shared 1/3 check does not count),
    # so they have no stages and die in one hit; the fight ends as usual
    add_test(NAME d2_assists_story_fight
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_assists_story_fight.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0
                     --env ILLBLEED_CHEAT_INVINCIBLE=1 --env ILLBLEED_CHEAT_ONE_HIT_KILL=1
                     --expect "fight set up [(]random encounter[)]" --expect "the fight is over"
                     --expect "2:[(]one-hit kills, story fight, no stages: all of it[)]; it dies after 1 hit$"
                     --reject "has stages" --reject "story fight: (one|the last) stage" --reject "stopped responding")
    # ... and a creature with stages (here the same creatures, counted as
    # staged by a life guard lowered to 100, ILLBLEED_D2_STAGE_LIFE): one stage
    # a hit with the phase in the log ("phase 2/6"; the log only, no on-screen
    # message since 0.5.7), the kill at the last mark
    add_test(NAME d2_assists_story_fight_stages
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_assists_story_fight.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0
                     --env ILLBLEED_CHEAT_INVINCIBLE=1 --env ILLBLEED_CHEAT_ONE_HIT_KILL=1 --env ILLBLEED_D2_STAGE_LIFE=100
                     --expect "fight set up [(]random encounter[)]" --expect "the fight is over"
                     --expect "[(]one-hit kills, story fight: one stage[)], phase 2/6; 1 hit$"
                     --expect "[(]one-hit kills, story fight: the last stage[)], phase 6/6; it dies after [2-9] hits$"
                     --reject "all of it" --reject "it dies after 1 hit$" --reject "stopped responding")
    set_tests_properties(d2_assists_fight_off d2_assists_fight_kills_off d2_assists_fight_on d2_assists_story_fight
                         d2_assists_story_fight_stages PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
    list(APPEND D2_GAME_TESTS d2_assists_fight_off d2_assists_fight_kills_off d2_assists_fight_on d2_assists_story_fight
         d2_assists_story_fight_stages)
    # the MAP from the quick item list opens the status screen's map
    # (d2_game.c, Enhanced): the same card (with MAP A); its waits check the
    # game's own list, status screen, shelf cursor and page
    add_test(NAME d2_map_item
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_map_item.txt"
                     --card-env D2_FREE_ROAM_CARD --env ILLBLEED_PRESET=enhanced
                     --expect "map item: used from the quick list" --expect "map item: the map is shown"
                     --expect "map item: B on the map: back to play" --expect "map item: the status screen is closed"
                     --reject "map item: stopped")
    set_tests_properties(d2_map_item PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    # the same with the quick menu opened over the shortcut's map (Back) and
    # closed with B: the menu's B stays the menu's, and one B on the map
    # still goes back to play
    add_test(NAME d2_map_item_quickmenu
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_map_item.txt"
                     --card-env D2_FREE_ROAM_CARD --env ILLBLEED_PRESET=enhanced
                     --env "ILLBLEED_OVERLAY_CLICKS=3180:quick;3200:qmback"
                     --expect "click test: v3180 quick -> menu quick" --expect "click test: v3200 qmback -> menu closed, game pad live"
                     --expect "map item: the map is shown" --expect "map item: B on the map: back to play"
                     --expect "map item: the status screen is closed" --reject "map item: stopped")
    set_tests_properties(d2_map_item_quickmenu PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_map_item d2_map_item_quickmenu)
    # random encounters (d2_game.c): the same walk from the same card rolls an
    # encounter with the assist off and none with "Random encounters: Off"
    add_test(NAME d2_random_encounter
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_random_encounter.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --expect "random encounter starts" --reject "random encounters held off")
    set_tests_properties(d2_random_encounter PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    add_test(NAME d2_no_random_encounter
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_no_random_encounter.txt"
                     --card-env D2_FREE_ROAM_CARD --env ILLBLEED_CHEAT_NO_ENCOUNTERS=1
                     --expect "random encounters held off" --expect "still on foot outdoors: no random encounter")
    set_tests_properties(d2_no_random_encounter PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_random_encounter d2_no_random_encounter)
    # the assist "Infinite ammo" (d2_game.c ammo_entry / ammo_exit): in a
    # fight with every weapon found (D2_FINAL_BOSS_STATE = a copy of report
    # 223308's replay-base.ilbstate; SKIPs without) a reload keeps the spare
    # count, works with none, and the weapon without a magazine keeps its
    # rounds; off, the game's own counts.  As a random fight ends (a card,
    # D2_FREE_ROAM_CARD) the magazines are full, and a weapon not found stays so
    add_test(NAME d2_ammo_on
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ammo_on.txt"
                     --state-env D2_FINAL_BOSS_STATE --env ILLBLEED_CHEAT_INVINCIBLE=1 --env ILLBLEED_CHEAT_INFINITE_AMMO=1
                     --expect "weapon 4 reloaded with no spare"
                     --expect "weapon 2 reloaded twice, two spare kept"
                     --expect "weapon 3 fired, two kept"
                     --expect "infinite ammo: weapon 3 fired: 0 -> 0"
                     --expect "weapon 3 fired with none left"
                     --reject "stopped responding")
    add_test(NAME d2_ammo_off
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ammo_off.txt"
                     --state-env D2_FINAL_BOSS_STATE --env ILLBLEED_CHEAT_INVINCIBLE=1
                     --expect "weapon 4 stays empty"
                     --expect "weapon 4 reloaded from the spare: 8 -> 2"
                     --reject "infinite ammo")
    add_test(NAME d2_ammo_fight_end
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ammo_fight_end.txt"
                     --card-env D2_FREE_ROAM_CARD --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0
                     --env ILLBLEED_CHEAT_INVINCIBLE=1 --env ILLBLEED_CHEAT_ONE_HIT_KILL=1
                     --env ILLBLEED_CHEAT_INFINITE_AMMO=1
                     --expect "infinite ammo: weapon 4 reloaded: 2 -> 6, 1 spare kept"
                     --expect "the handgun is full, one bullet kept"
                     --expect "no shotgun appeared"
                     --reject "infinite ammo: weapon 2")
    set_tests_properties(d2_ammo_on d2_ammo_off d2_ammo_fight_end PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ammo_on d2_ammo_off d2_ammo_fight_end)
    # the quick menu's Assists column switches the option Settings' Assists
    # page does: the same ini line, the same held-off encounter; its row label
    add_test(NAME d2_assist_equiv
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_assist_equiv.py" --exe $<TARGET_FILE:illbleed>
                     --card-env D2_FREE_ROAM_CARD)
    set_tests_properties(d2_assist_equiv PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 2400)
    list(APPEND D2_GAME_TESTS d2_assist_equiv)
    # the free camera's ground collision (d2_game.c fc_sweep), same card: the
    # camera pushed down and orbited on the slope stays over the ground
    add_test(NAME d2_free_camera_ground
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_free_camera_ground.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_FREECAM_MODE=hold --env ILLBLEED_D2_CAM_LOG=1
                     --expect "free camera v=.* collision: ground" --expect "free camera v=.* pitch -1[.]"
                     --reject "under the ground")
    set_tests_properties(d2_free_camera_ground PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_free_camera_ground)
    # the free camera follows the game's camera mode (d2_game.c fc_view): from
    # a save state in the crashed plane (D2_PLANE_STATE, a copy is used; SKIPs
    # without one), R3 held turns it off and on, and in the aisle, where the
    # game cuts to a fixed camera (mode mask still 2), it gives the camera back;
    # the walk was timed with Normal turning (Enhanced's own again from 0.5.4; it was Quick)
    add_test(NAME d2_free_camera_mode
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_free_camera_mode.txt"
                     --state-env D2_PLANE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_FREECAM_MODE=hold --env ILLBLEED_D2_CAM_LOG=1
                     --expect "free camera off [(]R3 held[)]" --expect "free camera on [(]R3 held[)]"
                     --expect "stick is not used [(]turned off"
                     --expect "free camera back to the game's [(]it cut to camera mode 8C0890D8[)]"
                     --expect "stick is not used [(]the game's camera mode 8C0890D8"
                     --reject "free camera centred")
    set_tests_properties(d2_free_camera_mode PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_free_camera_mode)
    # the free camera indoors, same state: swung right round her among the
    # seats, pushed down and walked with; every frame's eye is checked (in
    # sight of her head, not nearer than the least), and a turn into the
    # cabin wall stops there
    add_test(NAME d2_free_camera_indoors
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_free_camera_indoors.txt"
                     --state-env D2_PLANE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_FREECAM_MODE=hold --env ILLBLEED_D2_CAM_LOG=1
                     --expect "free camera v=.* yaw" --expect "collision: line blocked"
                     --reject "not clear of the world" --reject "under the ground")
    set_tests_properties(d2_free_camera_indoors PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    # the free camera on the snowmobile: a scripted ride with the camera off,
    # on with the stick at rest (byte-identical), with a fixed 1e-4 rad turn
    # (the ride frame for frame the same: it never reads our eye) and with
    # the stick swinging round (turns, out of the snow, no cut, back behind
    # her when let go); D2_SNOWMOBILE_STATE is a save state riding it
    add_test(NAME d2_free_camera_snowmobile
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_ride_cam_check.py" --exe $<TARGET_FILE:illbleed>
                     --state-env D2_SNOWMOBILE_STATE)
    set_tests_properties(d2_free_camera_snowmobile PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_free_camera_snowmobile)
    list(APPEND D2_GAME_TESTS d2_free_camera_indoors)
    # the right-stick camera up the Mountain Hut's slope (the owner's report
    # 094422 replayed: D2_HILL_REPLAY, a copy of its folder; SKIPs without):
    # the collision sweep is blocked for two frames there, and the eye shown
    # holds instead of cutting to the game's eye and back; since the eye is
    # lifted over a slope outdoors, it rides over it with a lift of 0.1 for a
    # frame instead (either is the block met)
    add_test(NAME d2_free_camera_hill
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_cam_path_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_HILL_REPLAY --expect "fch \\d+ hold|fcl \\d+ lift 0[.][1-9]")
    set_tests_properties(d2_free_camera_hill PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_free_camera_hill)
    # ... and on disc 3's cliff top above the stone bridge (report 200853
    # replayed: D2_CLIFF_REPLAY, a copy of its folder; SKIPs without): the
    # stick held over turns the view (0.6.0 took every turn back at the
    # slope's edge, both ways round, 22 frames), the eye rides up over the
    # slope, and no hard cut
    add_test(NAME d2_free_camera_cliff
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_cam_path_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_CLIFF_REPLAY --max-stall 4 --expect "fcl \\d+ lift 0[.][1-9]")
    set_tests_properties(d2_free_camera_cliff PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_free_camera_cliff)
    # ... and on disc 4's narrow mountain path (area 0x1E, report 162202;
    # D2_MOUNTAIN_PATH_STATE, a copy is used; SKIPs without): pushed down,
    # orbited both ways along the mountain's wall, swung quickly and walked
    # with, the eye shown is never behind the wall, under the snow or too near
    # her (0.6.4 showed the mountain from inside), and at the normal speed no
    # turn is stopped (it stuck at yaw -0.7); at 16:9, and quickly (speed 3,
    # where a turn may be held for a few frames)
    foreach(fcspeed 1 3)
        set(fcstuck)
        if(fcspeed EQUAL 1)
            set(fcstuck --reject "fcb [0-9]+ attempt")
        endif()
        add_test(NAME d2_free_camera_path_speed${fcspeed}
                 COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                         --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_free_camera_path.txt"
                         --state-env D2_MOUNTAIN_PATH_STATE
                         --env ILLBLEED_PRESET=enhanced --env ILLBLEED_FREECAM_MODE=hold --env ILLBLEED_ASPECT=16:9
                         --env ILLBLEED_STICK_CAMERA_SENSITIVITY=${fcspeed}
                         --env ILLBLEED_D2_CAM_LOG=3 --env ILLBLEED_LOG_LIMIT=0
                         --expect "300:fcf [0-9]+ e " --expect "vblank [0-9]+: done"
                         --reject "is behind a wall by" --reject "under the ground" --reject "not clear of the world"
                         ${fcstuck})
        set_tests_properties(d2_free_camera_path_speed${fcspeed} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
        list(APPEND D2_GAME_TESTS d2_free_camera_path_speed${fcspeed})
    endforeach()
    # footsteps in the snow on the pad (d2_game.c step_sound): a walk then a
    # run outside the plane give walk and run pulses (logged headless, no pad
    # driven); off gives none; inside the plane the steps sound (other ids)
    # and give none
    add_test(NAME d2_snow_steps
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_snow_steps.txt"
                     --state-env D2_PLANE_OUTSIDE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_RUMBLE_LOG=1
                     --expect "4:snow step [(]walk" --expect "4:snow step [(]run"
                     --expect "4:\\[rumble\\] vblank [0-9]+: level 1 for 70 ms" --expect "4:\\[rumble\\] vblank [0-9]+: level 2 for 45 ms")
    add_test(NAME d2_snow_steps_off
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_snow_steps.txt"
                     --state-env D2_PLANE_OUTSIDE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_SNOW_STEPS=0 --env ILLBLEED_RUMBLE_LOG=1
                     --env ILLBLEED_D2_SND_LOG=1
                     --expect "8:snd [0-9]+ id 1000003[5-9A-C] pr 8C0EED4C" --reject "snow step" --reject "\\[rumble\\] vblank")
    add_test(NAME d2_snow_steps_plane
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_snow_steps.txt"
                     --state-env D2_PLANE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_RUMBLE_LOG=1 --env ILLBLEED_D2_SND_LOG=1
                     --expect "8:snd [0-9]+ id 1000005[9A-C] pr 8C0EED4C" --reject "snow step" --reject "\\[rumble\\] vblank")
    set_tests_properties(d2_snow_steps d2_snow_steps_off d2_snow_steps_plane PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_snow_steps d2_snow_steps_off d2_snow_steps_plane)
    # LB with lb_map on (d2_game.c "The map from LB", Enhanced; a player's
    # state riding the snowmobile at rest, D2_SNOWMOBILE_STATE): riding, LB is
    # its mapping, L (the brake), as on the console: the game gets L (the ride
    # log's L 255) at rest and at full throttle and no map opens (0.5.7 to
    # 0.6.0 opened one there); on foot after getting off LB opens the status
    # screen's map and one B returns to play.  Back + LB / RB are the quick
    # load / save only (no map, no look); RB is Y (the first-person look on,
    # then off); a plain Back the quick menu.  Off: LB on the snowmobile is
    # never the map
    add_test(NAME d2_lb_map
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_lb_map.txt"
                     --state-env D2_SNOWMOBILE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_PAD_QUICK_CHORD=1 --env ILLBLEED_D2_LOOK_LOG=1
                     --env ILLBLEED_D2_RIDE_LOG=1
                     --expect "look options: .*RB = Y, LB map 1"
                     --expect "8:\\[d2\\] ride v=[0-9]+ mode [0-9A-F]*A pos .* L 255$"
                     --expect "=1:LB map: LB [(]mode 0x2[)]"
                     --expect "=1:: the map is shown" --expect "=1:: B on the map: back to play"
                     --expect "=1:: the status screen is closed"
                     --expect "=1:\\[overlay\\] Back [+] LB: quick load" --expect "=1:\\[overlay\\] Back [+] RB: quick save"
                     --expect "=1:first-person look outdoors on [(]toggle[)]" --expect "=1:first-person look outdoors off [(]toggle[)]"
                     --expect "=3:\\[overlay\\] quick menu open"
                     --reject "LB map.*(stopped|not opened|not now|not here)" --reject "map item"
                     --reject "LB map: LB [(]mode 0x[0-9A-F]*A[)]")
    add_test(NAME d2_lb_map_off
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_lb_map_off.txt"
                     --state-env D2_SNOWMOBILE_STATE --env ILLBLEED_PRESET=enhanced --env ILLBLEED_LB_MAP=0
                     --reject "LB map")
    set_tests_properties(d2_lb_map d2_lb_map_off PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_lb_map d2_lb_map_off)
    # LB again closes the map LB opened, as B does (on foot: the state rides,
    # the script gets off first)
    add_test(NAME d2_lb_map_toggle
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_lb_map_toggle.txt"
                     --state-env D2_SNOWMOBILE_STATE --env ILLBLEED_PRESET=enhanced
                     --expect "=1:: the map is shown" --expect "=1:: LB on the map: closed as B"
                     --expect "=1:: the status screen is closed"
                     --reject "LB map.*(stopped|not opened|not now|not here)")
    # ... and LB acts only in field play: the ending (mode 0x10000; a player's
    # report replayed, D2_ENDING_CLOCK_REPLAY = a copy of report 225150's
    # folder; SKIPs without) refuses it silently and never plays a Start (0.5.7
    # played one: "LB (mode 0x10000) ... not opened (the game's Start refused)")
    add_test(NAME d2_lb_map_ending
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_ENDING_CLOCK_REPLAY
                     --expect "2:LB map: not now [(]mode 0x10000[)]" --reject "LB map: LB [(]mode"
                     --reject "not opened" --reject "map cannot be opened")
    # the outdoor (Follow) camera on disc 3's snow field (area 0x13; d2_game.c
    # fc_open_area): the zones that cut to a set view in 0.5.7 keep the follow
    # camera (players' reports replayed: D2_FOLLOWCAM2_REPLAY = a copy of
    # report 210705's folder, zone 10 (mode 8); D2_FOLLOWCAM3_REPLAY = report
    # 211858's, zones 12 and 13 (mode 6); SKIP without)
    add_test(NAME d2_outdoor_camera_disc3
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_FOLLOWCAM2_REPLAY --env ILLBLEED_D2_CAM_LOG=1
                     --expect "camera zone 10 [(]mode 8.*area kind 19.*the follow camera stays"
                     --reject "free camera eases back to the game's [(]camera mode 8C08A77C[)]")
    add_test(NAME d2_outdoor_camera_disc3b
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_FOLLOWCAM3_REPLAY --env ILLBLEED_D2_CAM_LOG=1
                     --expect "camera zone 12 [(]mode 6.*area kind 19.*the follow camera stays"
                     --reject "it cut to camera mode 8C08989A")
    set_tests_properties(d2_outdoor_camera_disc3 d2_outdoor_camera_disc3b PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_outdoor_camera_disc3 d2_outdoor_camera_disc3b)
    # no pops after a Start stop in the middle of a fast-forwarded scene (the
    # scene sound x2, d2_game.c D2_FF_SCENE_RATE; x3 left 27 in these 5 s):
    # D2_FF_STOP_REPLAY = a copy of report 221745's folder (SKIP without);
    # the player's own stop at 872936, and a stop at 870000 with two ADX
    # streams played (the tape cut there, Start pressed).  Recorded headless
    # through the null audio's WAV (d2_replay_check.py --pops)
    add_test(NAME d2_ff_stop_no_pops
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_FF_STOP_REPLAY
                     --expect "=1:cutscene fast-forward off [(]Start[)]" --expect "fast-forward: scene sound x2"
                     --reject "scene sound x3" --pops 872936:5:0)
    add_test(NAME d2_ff_stop_no_pops2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_FF_STOP_REPLAY --stop 870000
                     --expect "=1:vblank 870000: cutscene fast-forward off [(]Start[)].* 2 ADX streams"
                     --reject "scene sound x3" --pops 870000:5:0)
    set_tests_properties(d2_ff_stop_no_pops d2_ff_stop_no_pops2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ff_stop_no_pops d2_ff_stop_no_pops2)
    # the fast-forward in the ending (d2_game.c in_ending): event 7 I26GM after
    # the final boss's scene runs on through event 8 I27GM (scene sound x2)
    # and stops when I27GM's padflag goes 1 (vblank 982351), the moment the
    # game takes an A press: the fast-forward never presses it.  The player's
    # A (added at 983000) then starts event 9 I28BACK.  No pops in the 2 s of
    # stream after the stop.  (D2_ENDING_NOFF_REPLAY = a copy of report
    # 223855's folder, a 30-vblank Start hold added at 975000.)  From event 10
    # I31PROBLEM (the player's own hold in D2_ENDING_STAFF_REPLAY = a copy of
    # report 224548's) through the staff roll, stopping as its word goes 0 at
    # the Millennium Countdown Clock (event 11), where a later hold (1015000)
    # starts nothing.  SKIP without the folders
    add_test(NAME d2_ending_ff_i26gm
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_ENDING_NOFF_REPLAY --stop 975000:30 --press 983000:4:6 --end 984000
                     --env ILLBLEED_D2_MODE_LOG=1
                     --expect "=1:vblank 9750[0-9][0-9]: cutscene fast-forward on [(]Start held[)]"
                     --expect "mode 0x10000 .* event 8$"
                     --expect "=1:vblank 9786[0-9][0-9]: fast-forward: scene sound x2"
                     --expect "=1:vblank 9823[0-9][0-9]: cutscene fast-forward off [(]event 8 I27GM takes A now[)]"
                     --expect "vblank 9830[0-9][0-9]: mode .* event 9$"
                     --reject "vblank 98[0-2][0-9]+: mode .* event 9$"
                     --reject "fast-forward off [(]the scene ended[)]"
                     --pops 982360:2:0)
    add_test(NAME d2_ending_ff_staff
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_ENDING_STAFF_REPLAY --stop 1015000:30 --end 1016000 --env ILLBLEED_D2_MODE_LOG=1
                     --expect "=1:vblank 9975[0-9][0-9]: cutscene fast-forward on [(]Start held[)]"
                     --expect "mode 0x0 .* staff roll 1 .* event 10$"
                     --expect "=1:vblank 1013[0-9][0-9][0-9]: cutscene fast-forward off [(]the scene ended[)]"
                     --expect "mode 0x10000 .* staff roll 0 .* event 11$"
                     --reject "vblank 101[0-9]+: cutscene fast-forward on" --reject "fast-forward off [(]control[)]")
    set_tests_properties(d2_ending_ff_i26gm d2_ending_ff_staff PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ending_ff_i26gm d2_ending_ff_staff)
    # ... event 9 I28BACK (since 0.6.2; report 222733's holds did nothing): the
    # dates counting back run to the movie after them, the same guest state as
    # watched 100 vblanks into it (D2_ENDING_REWIND_STATE = a copy of that
    # report's savestate.ilbstate; SKIPs without)
    add_test(NAME d2_ending_rewind_ff
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ending_rewind_ff.txt"
                     --compare "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ending_rewind_watched.txt"
                     --state-env D2_ENDING_REWIND_STATE
                     --env ILLBLEED_CUTSCENE_FAST_FORWARD=1 --env ILLBLEED_D2_MODE_LOG=1
                     --expect "=1:cutscene fast-forward on [(]Start held[)]"
                     --expect "=1:cutscene fast-forward off [(]the scene ended[)]"
                     --expect "the movie starts"
                     --reject "stopped responding")
    # the final boss's dark phase (d2_game.c boss_dark; report 222733), from a
    # state as it starts (D2_BOSS_DARK_STATE; SKIPs without): a hold runs its
    # opening wait and the voice and stops at the player's wait, where a hold
    # starts nothing and the COMPACT is not used for him; once he used it, a
    # hold runs to the fight going on.  The same guest state as watched with
    # the scene's sound at its own speed, the same story with it at x2
    add_test(NAME d2_boss_dark_ff
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_boss_dark_ff.txt"
                     --compare "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_boss_dark_watched.txt"
                     --state-env D2_BOSS_DARK_STATE
                     --env ILLBLEED_CUTSCENE_FAST_FORWARD=1 --env ILLBLEED_D2_MODE_LOG=1
                     --env ILLBLEED_FF_FAST_SCENES=0
                     --expect "=1:cutscene fast-forward on [(]Start held[)]"
                     --expect "=1:cutscene fast-forward off [(]control[)]"
                     --expect "still waiting for the COMPACT"
                     --reject "stopped responding")
    add_test(NAME d2_boss_dark_end_ff
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_boss_dark_end_ff.txt"
                     --compare "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_boss_dark_end_watched.txt"
                     --state-env D2_BOSS_DARK_STATE
                     --env ILLBLEED_CUTSCENE_FAST_FORWARD=1 --env ILLBLEED_D2_MODE_LOG=1
                     --expect "=1:cutscene fast-forward on [(]Start held[)]"
                     --expect "=1:cutscene fast-forward off [(]control[)]"
                     --expect "the fight goes on"
                     --reject "stopped responding"
                     --env ILLBLEED_FF_FAST_SCENES=0)
    add_test(NAME d2_boss_dark_end_sound
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_boss_dark_end_ff.txt"
                     --compare "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_boss_dark_end_watched.txt"
                     --state-env D2_BOSS_DARK_STATE
                     --env ILLBLEED_CUTSCENE_FAST_FORWARD=1 --env ILLBLEED_D2_MODE_LOG=1
                     --expect "=1:cutscene fast-forward on [(]Start held[)]"
                     --expect "=1:cutscene fast-forward off [(]control[)]"
                     --expect "the fight goes on"
                     --reject "stopped responding"
                     --expect "fast-forward: scene sound x2"
                     --progress fight.bin)
    set_tests_properties(d2_ending_rewind_ff d2_boss_dark_ff d2_boss_dark_end_ff d2_boss_dark_end_sound
                         PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ending_rewind_ff d2_boss_dark_ff d2_boss_dark_end_ff d2_boss_dark_end_sound)
    # a replay is independent of the display it runs on (dc-runtime replay.c:
    # the report's aspect, from the tape or system.txt): report 100613
    # (D2_ASPECT_REPLAY = a copy of its folder with system.txt; SKIP without),
    # recorded at 16:9 with aspect "auto", went out of step (647 changes, the
    # first pad change at vblank 16654 a vblank late) when a headless run took
    # a remote session's 1512x950 display as the output.  The same output
    # size now plays it at 16:9, in step
    add_test(NAME d2_replay_aspect
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_ASPECT_REPLAY --in-step --env ILLBLEED_OUTPUT_SIZE=1512x950
                     --expect "=1:\\[replay\\] aspect 16:9, the report's"
                     --reject "aspect auto: output")
    set_tests_properties(d2_replay_aspect PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_replay_aspect)
    # the ending's clock (event 11) with the console's clock pinned
    # (ILLBLEED_RTC; D2_ENDING_CLOCK_STATE = a copy of report 224548's
    # replay-base.ilbstate, the staff roll fast-forwarded to the clock; SKIPs
    # without): it reads the pinned date and time (2000-07-15 12:00, its
    # date words at 0x8C3C8C30) and counts down to 2001; started on
    # 2000-12-31 23:59:12 it turns to 2001-01-01 and the game sets its
    # new-century word (0x8C3C8C58, the greeting under the clock).  The host's
    # local time is never read when the clock is pinned (no "[rtc] ... local
    # time" line).  The pins are ILLBLEED_RTC values for this state: the RTC
    # runs on guest time from the state's cycle count (~16,903 s at the clock)
    add_test(NAME d2_ending_clock
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ending_clock.txt"
                     --state-env D2_ENDING_CLOCK_STATE --env ILLBLEED_RTC=963645502
                     --expect "cutscene fast-forward on [(]Start held[)]" --expect "=1:the clock reads 2000-07-15$"
                     --expect "=1:the clock reads 12:00:15$" --expect "=1:no new-century greeting$"
                     --reject "\\[rtc\\] the console's clock: the host's local time")
    add_test(NAME d2_ending_clock_2001
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ending_clock_2001.txt"
                     --state-env D2_ENDING_CLOCK_STATE --env ILLBLEED_RTC=978290249
                     --expect "=1:the clock reads 23:59$" --expect "=1:no greeting before midnight$"
                     --expect "=1:the clock reads 2001-01-01$" --expect "=1:the game's new-century word is set$"
                     --expect "=1:it stays set$"
                     --reject "\\[rtc\\] the console's clock: the host's local time")
    set_tests_properties(d2_ending_clock d2_ending_clock_2001 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ending_clock d2_ending_clock_2001)
    # the final boss at 16:9 (players' reports replayed: D2_FINAL_BOSS_REPLAY =
    # a copy of report 223217's folder, D2_FINAL_BOSS2_REPLAY = report
    # 223308's; SKIP without): the fight's darkening fan (pvr_rlist.c
    # screen_fan) is stretched with the world, and no 2D layer that reaches
    # past the 4:3 frame's sides (half its width or wider) or covers it is left
    # in the 4:3 centre (the 0.5.8 4:3 box; ILLBLEED_WIDE_2D_LOG counts them).
    # Report 223308 also has the fight's afterimage: the scene rendered to a
    # texture (VRAM 0x6C6800, 512x480 written) drawn back over the frame as a
    # full-frame translucent 2D quad (512x512, alpha FF -> 33) for about 2 s;
    # since 0.5.9 it is stretched with the world and samples the render's
    # high-resolution picture with its wide columns (dc-runtime pvr_rlist.c
    # pvr_rtt_wide_copy): no full-frame 2D layer is left, and every draw of
    # it samples the GPU picture (none "left as decoded").  _control: with the fans left 2D
    # (ILLBLEED_SCREEN_FANS=0) the same count must see them boxed
    add_test(NAME d2_final_boss_wide
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_FINAL_BOSS_REPLAY --env ILLBLEED_ASPECT=16:9 --env ILLBLEED_OUTPUT_SIZE=1280x720
                     --env ILLBLEED_WIDE_2D_LOG=60
                     --expect "\\[wide2d\\] 60 renders: screen fans stretched [1-9][0-9]* [(]in [1-9]"
                     --reject "2D left in the 4:3 centre: [1-9][0-9]* past its edge"
                     --reject "2D left in the 4:3 centre: [0-9]+ past its edge, [1-9][0-9]* full-frame")
    add_test(NAME d2_final_boss_wide2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_FINAL_BOSS2_REPLAY --env ILLBLEED_ASPECT=16:9 --env ILLBLEED_OUTPUT_SIZE=1280x720
                     --env ILLBLEED_COMBAT_AIMING=0   # (recorded before the modern aiming: the fight goes as it did)
                     --env ILLBLEED_WIDE_2D_LOG=60
                     --expect "\\[wide2d\\] 60 renders: screen fans stretched [1-9][0-9]* [(]in [1-9]"
                     --expect "=1:render to texture at high resolution: .* sampled from the GPU picture 12[0-9] [(]12[0-9] draws[)], left as decoded: a draw outside what was rendered 0,"
                     --reject "2D left in the 4:3 centre: [1-9][0-9]* past its edge"
                     --reject "2D left in the 4:3 centre: [0-9]+ past its edge, [1-9][0-9]* full-frame")
    set_tests_properties(d2_final_boss_wide d2_final_boss_wide2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_final_boss_wide d2_final_boss_wide2)
    add_test(NAME d2_final_boss_wide_control
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_FINAL_BOSS_REPLAY --env ILLBLEED_ASPECT=16:9 --env ILLBLEED_OUTPUT_SIZE=1280x720
                     --env ILLBLEED_WIDE_2D_LOG=60 --env ILLBLEED_SCREEN_FANS=0
                     --expect "2D left in the 4:3 centre: [1-9][0-9]* past its edge"
                     --reject "screen fans stretched [1-9]")
    set_tests_properties(d2_final_boss_wide_control PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_final_boss_wide_control)
    set_tests_properties(d2_lb_map_toggle d2_lb_map_ending PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_lb_map_toggle d2_lb_map_ending)    # the first-person look outdoors (d2_game.c ofp_input), same card as
    # d2_free_camera: a Y press keeps the view, the right stick turns it to
    # the game's clamp (yaw -30 right, pitch 30 up), R3 centres, Y leaves
    add_test(NAME d2_first_person_outdoors
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_first_person_outdoors.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_LOOK_LOG=1
                     --expect "first-person look outdoors on [(]toggle[)]" --expect "first person outdoors on"
                     --expect "look outdoors v=.* yaw -30.00 pitch 0.00" --expect "look outdoors v=.* yaw -30.00 pitch 30.00"
                     --expect "first-person look outdoors centred [(]R3[)]"
                     --expect "first-person look outdoors off [(]toggle[)]" --expect "first person outdoors off"
                     --reject "outdoors released" --reject "first-person look on [(]toggle[)]")
    set_tests_properties(d2_first_person_outdoors PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_first_person_outdoors)
    # the mouse (d2_game.c look_mouse / aim_mouse): the outdoor look turns to
    # the game's clamp with it; in the first outdoor fight it puts the sight
    # where it points, at once, and it stays (its waits check the game's values)
    add_test(NAME d2_mouse_look_aim
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_mouse_look_aim.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_COMBAT_MOUSE_SENS=40 --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0 --env ILLBLEED_D2_LOOK_LOG=1 --env ILLBLEED_COMBAT_EDGE_TURN=0 --env ILLBLEED_COMBAT_AIMING=0
                     --expect "look outdoors v=.* mouse [(]1.76 -?0.00 deg[)]" --expect "the encounter"
                     --expect "mouse aim: the mouse moves the fight's sight" --expect "the sight followed"
                     --expect "mouse aim: the pad's stick takes the sight at"
                     --expect "the sight stayed where the pad left it"
                     --expect "vblank [0-9]+: done" --reject "pushed past the" --reject "stopped responding")
    set_tests_properties(d2_mouse_look_aim PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_mouse_look_aim)
    # the mouse pushed past the border in a fight: B for a target on the right,
    # the sight in the centre after the turn; no target there, no turn
    add_test(NAME d2_combat_edge_turn
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_combat_edge_turn.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_COMBAT_MOUSE_SENS=40 --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0 --env ILLBLEED_D2_LOOK_LOG=1
                     --expect "=1:pushed past the right border: B, the next target" --expect "pushed past the right border: no target there"
                     --expect "=1:aim: the turn is over, the sight in the centre" --expect "vblank [0-9]+: done"
                     --reject "stopped responding")
    set_tests_properties(d2_combat_edge_turn PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_combat_edge_turn)
    # Combat aiming Modern (Enhanced): the stick moves the sight, which stays
    add_test(NAME d2_combat_stick
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_combat_stick.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0 --env ILLBLEED_D2_LOOK_LOG=1
                     --expect "the pad's stick moves the fight's sight" --expect "the D-pad takes the sight at"
                     --expect "vblank [0-9]+: done" --reject "stopped responding")
    set_tests_properties(d2_combat_stick PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_combat_stick)
    # the handgun, whose sight the game holds on a target: the stick and the
    # mouse take it, a turn gives it back, a stick held through the turn waits
    add_test(NAME d2_handgun_aim
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_handgun_aim.txt"
                     --state-env D2_DISC4_BOSS_STATE --env ILLBLEED_PRESET=enhanced --env ILLBLEED_CHEAT_INVINCIBLE=1
                     --expect "=2:the pad's stick moves the fight's sight" --expect "=1:mouse aim: pushed past the right border: B, the next target"
                     --expect "=1:aim: the game holds the sight again [(]the next target[)]"
                     --expect "=1:aim: the game holds the sight again [(]the edge's target[)]"
                     --expect "vblank [0-9]+: done" --reject "stopped responding")
    set_tests_properties(d2_handgun_aim PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_handgun_aim)
    # the mouse look in the cabin: A leaves it alone where the view has nothing
    # to examine and examines where it has (D2_CABIN4_STATE: a state exploring
    # disc 4's cabin at view 0xDD)
    add_test(NAME d2_mouse_look_examine
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_mouse_look_examine.txt"
                     --state-env D2_CABIN4_STATE
                     --env ILLBLEED_PRESET=enhanced
                     --expect "=2:mouse look: on" --expect "=1:mouse look: ended by a direction"
                     --expect "=1:mouse look: ended by A" --expect "vblank [0-9]+: done")
    set_tests_properties(d2_mouse_look_examine PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_mouse_look_examine)
    # the keyboard and mouse layout (d2_keys.c): in a fight and its menus, and
    # on the snowmobile and in the menus on foot (the waits check the game's
    # values; the ride log's L: the brake, never the stick's walk)
    add_test(NAME d2_keys_fight
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_keys_fight.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_COMBAT_MOUSE_SENS=40 --env ILLBLEED_PRESET=enhanced --env ILLBLEED_MOVEMENT=0
                     --expect "keys: fight" --expect "3:keys: menu" --expect "the sight is where the mouse left it"
                     --expect "vblank [0-9]+: done" --reject "keys: snowmobile" --reject "stopped responding")
    add_test(NAME d2_keys_ride
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_keys_ride.txt"
                     --state-env D2_SNOWMOBILE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_RIDE_LOG=1
                     --expect "8:\\[d2\\] ride v=[0-9]+ mode [0-9A-F]*A pos .* L 255$"
                     --expect "=2:keys: snowmobile" --expect "=2:keys: menu" --expect "vblank [0-9]+: done"
                     --reject "keys: fight" --reject "mouse look: on" --reject "first-person look")
    set_tests_properties(d2_keys_fight d2_keys_ride PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_keys_fight d2_keys_ride)
    # turning to the next target: A / D, LB / RB (bumper_steps), the bumpers in
    # the lists and a bumper held across the change; Original: LB / RB are L / R
    # (D2_DISC4_BOSS_STATE: a state at disc 4's opening boss, vblank 883,016)
    add_test(NAME d2_fight_turns
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_fight_turns.txt"
                     --state-env D2_DISC4_BOSS_STATE --env ILLBLEED_PRESET=enhanced --env ILLBLEED_CHEAT_INVINCIBLE=1
                     --expect "vblank [0-9]+: done" --reject "LB map" --reject "stopped responding")
    add_test(NAME d2_fight_bumpers_off
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_fight_bumpers_off.txt"
                     --state-env D2_DISC4_BOSS_STATE --env ILLBLEED_PRESET=original --env ILLBLEED_CHEAT_INVINCIBLE=1
                     --expect "vblank [0-9]+: done" --reject "stopped responding")
    set_tests_properties(d2_fight_turns d2_fight_bumpers_off PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_fight_turns d2_fight_bumpers_off)
    # modern movement (d2_game.c move_input), same card, the game's own
    # turn speed: up walks away from the camera (also turned with the right
    # stick), right goes right, down turns her round; each push's last
    # stretch within 15 degrees of the stick's heading.  A push straight back
    # from her (179 degrees off) steers her round, on the stick's heading in
    # under 120 vblanks, with no turn round of the game's (since 0.4.2: that
    # is back + B).  The first push (78 degrees off) is on the stick's
    # heading in under 50 vblanks, never over 5 degrees past it; a 0.15 tilt
    # walks.  Tank (Original): nothing converted.
    add_test(NAME d2_modern_move
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_modern_move.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_FREECAM_MODE=hold --env ILLBLEED_D2_MOVE_LOG=1
                     --expect "6:modern move ends [(]stick let go[)]: moved .* off ([0-9]|1[0-4]) degrees"
                     --expect "on the stick's heading after ([0-9]|[1-9][0-9]|1[01][0-9]) vblanks [(]from 179 degrees off"
                     --reject "turn round"
                     --expect "on the stick's heading after ([0-9]|[1-4][0-9]) vblanks [(]from 7[0-9] degrees off"
                     --expect "moved ([4-9][0-9]|[1-9][0-9][0-9]+) [(]tilt 0[.]15[)]"
                     --reject "past the stick's heading by ([5-9]|[1-9][0-9]+)[.]"
                     --reject "off (1[5-9]|[2-9][0-9]|1[0-9][0-9]) degrees")
    set_tests_properties(d2_modern_move PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    add_test(NAME d2_modern_move_tank
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_modern_move.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=original --env ILLBLEED_D2_MOVE_LOG=1 --reject "modern move")
    set_tests_properties(d2_modern_move_tank PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    # (both with Outdoor camera: Game's angles: with Follow, Enhanced's own,
    # the game's set views outside the plane are not used and there is no cut)
    # through a cut of the game's set camera outside the crashed plane (the
    # 0.4.1 play test: a state there, D2_PLANE_OUTSIDE_STATE, a copy is used;
    # SKIPs without one): the stick held toward the camera keeps her walking
    # (0.4.0 turned her round), and the stick behind her just after a cut
    # turns her on the spot (no turn round)
    add_test(NAME d2_modern_move_cut
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_modern_move_cut.txt"
                     --state-env D2_PLANE_OUTSIDE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_MOVE_LOG=1
                     --env ILLBLEED_OUTDOOR_CAMERA=0
                     --expect "2:camera cut [(]mode 8C08989A -> 8C089782"
                     --expect "modern move ends [(]stick let go[)]: moved ([3-9][0-9][0-9]|[0-9][0-9][0-9][0-9]+) .* off [0-9] degrees"
                     --expect "2:modern move ends [(]stick let go[)]"
                     --reject "modern move ends [(]not on foot" --reject "turn round")
    set_tests_properties(d2_modern_move_cut PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    # the same play test's case as it happened: the first report's save state
    # (D2_TURN180_REPORT_STATE, a copy is used; SKIPs without one) and the
    # owner's stick after it (from the second report): the push toward the
    # camera held through the cut keeps converting and she walks on toward
    # the camera (0.4.0: "not on foot", the tank's turn round)
    add_test(NAME d2_modern_move_report
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_modern_move_report.txt"
                     --state-env D2_TURN180_REPORT_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_MOVE_LOG=1
                     --env ILLBLEED_OUTDOOR_CAMERA=0
                     --expect "camera cut [(]mode 8C08989A -> 8C089782.*the push keeps"
                     --expect "modern move ends [(]stick let go[)]: moved [0-9]+ .*[(]lately ([4-9][0-9]|[1-9][0-9][0-9]) at -1[5-8][0-9][.]"
                     --reject "modern move ends [(]not on foot" --reject "turn round starts")
    set_tests_properties(d2_modern_move_report PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_modern_move d2_modern_move_tank d2_modern_move_cut
         d2_modern_move_report)
    # the free camera turned during a push steers it, the same with W and a
    # pad's stick held "straight" with a lean and a wobble, turned with the
    # mouse or the right stick (0.4.2's play test: the view drifted away from
    # her heading: a turn steered her by T, the game's own follow camera then
    # swung the view T further).  Same card; freecam hold (the owner's) and
    # return; each push ends on its heading with the view on it
    foreach(fcmode hold return)
      add_test(NAME d2_modern_move_camera_${fcmode}
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                       --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_modern_move_camera.txt"
                       --card-env D2_FREE_ROAM_CARD
                       --env ILLBLEED_PRESET=enhanced --env ILLBLEED_FREECAM_MODE=${fcmode} --env ILLBLEED_D2_MOVE_LOG=1
                         --expect "4:the free camera turned the push by"
                       --expect "2:turned the push by 6[0-6] degrees" --expect "2:turned the push by 4[0-8] degrees"
                       --reject "turned the push by .*[(]off ([4-9]|[1-9][0-9]+) degrees"
                       --reject "the stick ([3-9]|[1-9][0-9]+) degrees off it on screen"
                       --reject "modern move ends [(]not on foot")
      set_tests_properties(d2_modern_move_camera_${fcmode} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
      list(APPEND D2_GAME_TESTS d2_modern_move_camera_${fcmode})
    endforeach()
    # Outdoor camera (d2_game.c fc_zone): outside the crashed plane, the same
    # walk as d2_modern_move_cut.  Follow (Enhanced): the area zones' set
    # views are turned into the follow camera, never the move to a set view;
    # Game's angles (the Original preset's; here with the rest of Enhanced, the
    # right-stick camera logging its modes): the game's set views as on the Dreamcast
    add_test(NAME d2_outdoor_follow
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_modern_move_cut.txt"
                     --state-env D2_PLANE_OUTSIDE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_CAM_LOG=1
                     --expect "camera zone 1[3-9] [(]mode 6, .*: the follow camera stays [(]outdoor camera[)]"
                     --expect "camera mode 8C0886FC [(]follow[)]"
                     --reject "camera mode 8C089782" --reject "free camera back to the game's")
    set_tests_properties(d2_outdoor_follow PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    add_test(NAME d2_outdoor_game_angles
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_modern_move_cut.txt"
                     --state-env D2_PLANE_OUTSIDE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_OUTDOOR_CAMERA=0 --env ILLBLEED_D2_CAM_LOG=1
                     --expect "camera mode 8C089782" --reject "the follow camera stays")
    set_tests_properties(d2_outdoor_game_angles PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_outdoor_follow d2_outdoor_game_angles)
    # the rifle's scope at 16:9 (a state looking through it, D2_SCOPE_STATE, a
    # copy is used; SKIPs without one): black beside the 4:3 centre while the
    # scope's mask is drawn, the wide picture again after B
    add_test(NAME d2_scope_pillar
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_scope_pillar.txt"
                     --state-env D2_SCOPE_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_ASPECT=16:9 --env ILLBLEED_D2_WIDE_LOG=1
                     --expect "1:the rifle's scope is up [(]black beside the 4:3 centre[)]"
                     --expect "1:the rifle's scope is down")
    set_tests_properties(d2_scope_pillar PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_scope_pillar)
    # walking into the Mountain Hut at 16:9 (a state outside its door,
    # D2_HUT_DOOR_STATE, a copy is used; SKIPs without one): the door's
    # transition draws the scope mask's two 2D draws without the rifle; the
    # picture must stay wide (no "scope is up")
    add_test(NAME d2_hut_door_wide
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_hut_door_wide.txt"
                     --state-env D2_HUT_DOOR_STATE
                     --env ILLBLEED_ASPECT=16:9 --env ILLBLEED_D2_WIDE_LOG=1
                     --expect "1:the scope's mask draws without the rifle raised [(]mode 0x00001002[)]: not the scope"
                     --expect "cutscene zoom on"
                     --reject "the rifle's scope is up")
    set_tests_properties(d2_hut_door_wide PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_hut_door_wide)
    # the flashlight beam with its near ring behind the camera (a state in the
    # Level Up pan, D2_BEAM_STATE, a copy is used; SKIPs without one): the
    # ring's true w from the game's projection (d2_game.c mod_vertex_entry),
    # the 92-triangle volume cut at the camera, never left clamped
    add_test(NAME d2_flashlight_beam
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_flashlight_beam.txt"
                     --state-env D2_BEAM_STATE
                     --env ILLBLEED_MV_LOG=8
                     --expect "OPMV 92 tris"
                     --expect "near-clamped volumes so far: cut [1-9][0-9]*, .*placed from the game's w [1-9]"
                     --reject "left as they are [1-9]")
    set_tests_properties(d2_flashlight_beam PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_flashlight_beam)
    # the truck cutscene's motion blur (a 640x480 RGB565 render to texture
    # blended back each frame) sampled from the render's GPU picture, at 2x
    # and 16:9, from a state beside the truck's cab door (D2_TRUCK_STATE, a
    # copy is used; SKIPs without one); with ILLBLEED_RTT_HIRES=0 the VRAM copy
    add_test(NAME d2_truck_rtt
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_truck_rtt.txt"
                     --state-env D2_TRUCK_STATE
                     --env ILLBLEED_ASPECT=16:9 --env ILLBLEED_SCALE=2 --env ILLBLEED_RENDERER=vulkan
                     --env ILLBLEED_MOVEMENT=1
                     --expect "render [0-9]+ to texture at VRAM 0x[0-9A-F]+: frame 640x480, written [[]0,640[)]x[[]0,480[)], 2048 bytes a row, pack mode 1: its GPU picture kept"
                     --expect "render to texture at high resolution: [1-9][0-9]* renders kept; .* sampled from the GPU picture [1-9][0-9]* [(][1-9][0-9]* draws[)], left as decoded: a draw outside what was rendered 0, second parameter set 0, no capture 0"
                     --reject "[[]vk[]] render submission failed")
    set_tests_properties(d2_truck_rtt PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
    list(APPEND D2_GAME_TESTS d2_truck_rtt)
    # a burst of 8 slow GPU renders (ILLBLEED_TEST_GPU_SLOW, ~50 ms each on an
    # RTX 3070) in real time (not FAST: unpaced, any GPU falls behind), from a state in a 3D scene (D2_GPU_BURST_STATE,
    # a copy is used; SKIPs without one): held by the renders in flight, no
    # wait of 20 ms or more for one (needs a Vulkan device)
    add_test(NAME d2_gpu_burst
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_gpu_burst.txt"
                     --state-env D2_GPU_BURST_STATE
                     --env ILLBLEED_FAST=0 --env ILLBLEED_RENDERER=vulkan --env ILLBLEED_TEST_GPU_SLOW=60:8:550
                     --env ILLBLEED_VK_GPU_LOG=20
                     --expect "up to 12 in flight"
                     --expect "8:render GPU time"
                     --reject "render fence wait ([2-9][0-9]|[0-9]{3,})[.]")
    set_tests_properties(d2_gpu_burst PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_gpu_burst)
    # the camera's photo viewfinder (d2_game.c vf_input, look_mouse), from a
    # state aiming through it (D2_VIEWFINDER_STATE, a copy is used; SKIPs
    # without one): the right stick turns it to the game's clamp, R3 centres,
    # a light push turns it part of the way, the mouse turns it, the left
    # stick still does, A takes the photo and the view stays during the shot
    # (the script's waits check the game's yaw / pitch); inverted up / down;
    # with the right-stick look off the right stick does nothing
    add_test(NAME d2_viewfinder
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_viewfinder.txt"
                     --state-env D2_VIEWFINDER_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_LOOK_LOG=1
                     --expect "photo viewfinder aiming" --expect "photo viewfinder centred [(]R3[)]"
                     --expect "viewfinder v=.* stick [(]-1.00 -?0.00[)] yaw 8.00" --expect "viewfinder v=.* mouse"
                     --expect "the photo is taken" --reject "first-person look")
    set_tests_properties(d2_viewfinder PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    add_test(NAME d2_viewfinder_invert
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_viewfinder_invert.txt"
                     --state-env D2_VIEWFINDER_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_LOOK_INVERT_Y=1 --env ILLBLEED_D2_LOOK_LOG=1
                     --expect "viewfinder v=.* stick [(]-?0.00 1.00[)] .*pitch -")
    set_tests_properties(d2_viewfinder_invert PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    add_test(NAME d2_viewfinder_off
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_viewfinder_off.txt"
                     --state-env D2_VIEWFINDER_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_CAM1P_FREELOOK=0 --env ILLBLEED_D2_LOOK_LOG=1
                     --expect "photo viewfinder aiming" --reject "viewfinder v=")
    set_tests_properties(d2_viewfinder_off PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_viewfinder d2_viewfinder_invert d2_viewfinder_off)
    # the quick turn (d2_game.c move_input): the stick held back + B is the
    # game's own turn round, its B kept from the game; B alone reaches the game
    # and turns nothing; straight back alone steers round; Tank passes it all
    add_test(NAME d2_quick_turn
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_quick_turn.py" --exe $<TARGET_FILE:illbleed>
                     --card-env D2_FREE_ROAM_CARD)
    set_tests_properties(d2_quick_turn PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_quick_turn)
    # the 0.3.0 features together, same card, 16:9 Enhanced: modern movement
    # and the right-stick camera outdoors, the MAP from the quick list, then
    # walk to the first random encounter and fight it out (its enemies reach
    # coroutine resume points the tank route's fight does not; d2_route_check
    # fails on any interpreted entry)
    add_test(NAME d2_modern_encounter
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_modern_encounter.txt"
                     --card-env D2_FREE_ROAM_CARD
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_ASPECT=16:9 --env ILLBLEED_D2_MOVE_LOG=1
                     --env ILLBLEED_FREECAM_MODE=return   # (the route walks along the camera eased back)
                     --expect "map item: the map is shown" --expect "modern move ends"
                     --expect "the encounter" --expect "the fight is over"
                     --reject "main loop's stack moved" --reject "unknown syscall target"
                     --reject "unresolved indirect call" --reject "stopped responding")
    set_tests_properties(d2_modern_encounter PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1200)
    list(APPEND D2_GAME_TESTS d2_modern_encounter)
    # cutscene fast-forward (d2_game.c): the opening fast-forwarded and watched
    # reach the first fight with the same guest-state hash (taken once normal
    # frames are drawn again), most of the renders skipped while it ran
    add_test(NAME d2_cutscene_fast_forward
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_cutscene_fast_forward.txt"
                     --compare "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_cutscene_watched.txt"
                     --env ILLBLEED_FF_FAST_SCENES=0
                     --expect "cutscene fast-forward on [(]Start held[)]"
                     --expect "cutscene fast-forward off [(]control[)]: [0-9]+ vblanks in [0-9.]+ s [(][0-9.]+x real time[)]"
                     --expect "pvr. fast-forward: [0-9]+ renders drawn, [1-9][0-9]* skipped")
    set_tests_properties(d2_cutscene_fast_forward PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_cutscene_fast_forward)
    # its controls (d2_game.c): a 20-vblank Start press still pauses (the
    # scene's pause flag), R3 starts it at once and Start stops it (no pause),
    # a 30-vblank Start hold starts it (the hold is 24) and it runs to control;
    # the skip indicators (overlay.cpp) are drawn headless: the hold ring and
    # the ">>", with the game's glyph read from the disc (d2_glyph.c)
    add_test(NAME d2_cutscene_ff_controls
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_cutscene_ff_controls.txt"
                     --env "ILLBLEED_OVERLAY_TEST_SKIP=${CMAKE_BINARY_DIR}/d2_skip_indicator"
                     --expect "skip indicator: the game's chevron glyph"
                     --expect "skip indicator drawn: hold [(]the game's glyph[)]"
                     --expect "skip indicator drawn: fast-forward [(]the game's glyph[)]"
                     --expect "cutscene fast-forward on [(]R3[)]"
                     --expect "cutscene fast-forward off [(]Start[)]"
                     --expect "cutscene fast-forward on [(]Start held[)]"
                     --expect "cutscene fast-forward off [(]control[)]")
    set_tests_properties(d2_cutscene_ff_controls PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_cutscene_ff_controls)
    # ... and none in the game's own pause (d2_game.c ff_paused): Start held in
    # the paused scene unpauses it and starts no hold; a later hold still does
    add_test(NAME d2_ff_paused
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ff_paused.txt"
                     --expect "=1:the game's pause is up"
                     --expect "=1:Start in the game's pause: passed on"
                     --expect "=1:the game's pause is let go"
                     --expect "=1:cutscene fast-forward on [(]Start held[)]"
                     --reject "cutscene fast-forward off"
                     # with an output (the null device): the sound fades out while
                     # fast-forwarding (ff_audio = muted by default; audio_out.c)
                     --env ILLBLEED_AUDIO=null
                     --expect "=1:fast-forward: the sound fades out [(]ff_audio = muted[)]")
    set_tests_properties(d2_ff_paused PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ff_paused)
    # a scene that starts outdoors keeps the on-foot bit (mode mask 0x2022):
    # the Start hold runs it through to the player's control (report 111614)
    add_test(NAME d2_ff_outdoors
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ff_outdoors.txt"
                     --state-env D2_SCENE_OUTDOORS_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_CUTSCENE_FAST_FORWARD=1
                     --expect "cutscene fast-forward on [(]Start held[)]"
                     --expect "cutscene fast-forward off [(]control[)]" --expect "vblank [0-9]+: done")
    # the rifle's scope: the mouse turns it, less when zoomed in, the wheel
    # and W / S zoom (report 111825)
    add_test(NAME d2_scope_mouse
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_scope_mouse.txt"
                     --state-env D2_SCOPE_AIM_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_LOOK_LOG=1 --env ILLBLEED_COMBAT_MOUSE_SENS=20
                     --expect "keys: scope" --expect "scope v=.* pitch 0.533 yaw -40.353 zoom 0 "
                     --expect "scope v=.* pitch -8.267 yaw -40.353 zoom 2000 "
                     --expect "scope v=.* pitch -8.267 yaw -50.131 zoom 1000 "
                     --expect "scope v=.* pitch -8.267 yaw -50.131 zoom 3000 "
                     --expect "scope v=.* pitch -8.267 yaw -50.131 zoom 0 " --expect "vblank [0-9]+: done")
    # the scope with the pad (1.0.2): RB / LB zoom as R / L, R3 snaps in / out
    add_test(NAME d2_scope_pad
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_scope_pad.txt"
                     --state-env D2_SCOPE_AIM_STATE
                     --env ILLBLEED_PRESET=enhanced --env ILLBLEED_D2_LOOK_LOG=1
                     --expect "R3 in the scope: zoom in [(]500 of " --expect "R3 in the scope: zoom out [(]1265 of 1265[)]"
                     --expect "vblank [0-9]+: done")
    set_tests_properties(d2_ff_outdoors d2_scope_mouse d2_scope_pad PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ff_outdoors d2_scope_mouse d2_scope_pad)
    # the start screen (overlay.cpp draw_start), drawn by the overlay test at
    # each frame dump with a key pressed on its first frame and Quit
    # selected: the pad's Start starts the game whichever item is selected;
    # A (the control) picks the selected item
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/start_screen_press")
    foreach(_press start a)
      if(_press STREQUAL "start")
        set(_pick Start)
        set(_not Quit)
      else()
        set(_pick Quit)
        set(_not Start)
      endif()
      add_test(NAME start_screen_press_${_press}
               COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                       --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/start_screen_press.txt"
                       --env "ILLBLEED_DUMP_FRAMES=${CMAKE_BINARY_DIR}/start_screen_press" --env ILLBLEED_DUMP_EVERY=60
                       --env ILLBLEED_OVERLAY_TEST=start --env ILLBLEED_OVERLAY_TEST_PRESS=${_press}
                       --env ILLBLEED_OVERLAY_TEST_START_SEL=3
                       --expect "the start screen picks ${_pick}$" --reject "the start screen picks ${_not}")
      set_tests_properties(start_screen_press_${_press} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
      list(APPEND D2_GAME_TESTS start_screen_press_${_press})
    endforeach()
    # Settings in D2's accent (0.6.1): the theme takes the descriptor's ice
    # blue (overlay.cpp accent_init), not Settings' orange.  The Controls page
    # with the advanced rows is dumped into d2_settings_accent/ to look at
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/d2_settings_accent")
    add_test(NAME d2_settings_accent
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_settings_accent.txt"
                     --env "ILLBLEED_DUMP_FRAMES=${CMAKE_BINARY_DIR}/d2_settings_accent" --env ILLBLEED_DUMP_EVERY=60
                     --env ILLBLEED_OVERLAY_TEST=controls --env ILLBLEED_SHOW_ADVANCED=1
                     --expect "=1:\\[overlay\\] accent: the game's [(]9CD6F2[)]" --reject "accent: orange")
    set_tests_properties(d2_settings_accent PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_settings_accent)
    # ... and the unpause's Start lets the pause go even where the pause word
    # stays 1 after it (a player's report replayed, D2_PAUSELOCK_REPLAY = a
    # copy of report 204047's folder; SKIPs without): a short Start pauses, the
    # next unpauses, and the player's following 60-vblank hold starts the
    # fast-forward (0.5.7 passed every later Start on as the pause's); since
    # 1.0.2 the pause is let go when the scene's sound runs again
    add_test(NAME d2_ff_pause_lock
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_PAUSELOCK_REPLAY --end 470900
                     --expect "=1:the game's pause is up" --expect "=1:the game's pause is let go [(]the scene's sound runs[)]"
                     --expect "=1:vblank 4707[0-9][0-9]: cutscene fast-forward on [(]Start held[)]")
    set_tests_properties(d2_ff_pause_lock PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ff_pause_lock)
    # the cabin (report 20261220-155721, D2_PAUSECABIN_REPLAY; SKIPs without):
    # the pause word read 1 while the scene waited, so a Start that let the
    # scene run was taken for the pause and the next one, which paused it, for
    # the unpause; the hold after it ran the fast-forward under the pause.
    # Now the pause is let go by the scene's sound, the hold comes while the
    # scene runs, and no fast-forward starts once the game is paused
    add_test(NAME d2_ff_pause_cabin
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_replay_check.py" --exe $<TARGET_FILE:illbleed>
                     --replay-env D2_PAUSECABIN_REPLAY --end 978618
                     --expect "=1:vblank 9778[0-9][0-9]: the game's pause is let go [(]the scene's sound runs[)]"
                     --expect "=1:vblank 9778[0-9][0-9]: cutscene fast-forward on [(]Start held[)]"
                     --expect "=0:vblank 9779[4-9][0-9]: cutscene fast-forward on")
    set_tests_properties(d2_ff_pause_cabin PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ff_pause_cabin)
    # a sound flashback (the event task 0x8C053BF8: a still picture and an ADX
    # stream, no scene bit) is fast-forwarded too, through to control, with the
    # state watching gives (D2_SOUNDFB_STATE, a state taken while one plays;
    # SKIPs without: a player's state is never in the repository)
    add_test(NAME d2_sound_flashback_ff
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_sound_flashback_ff.txt"
                     --compare "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_sound_flashback_watched.txt"
                     --state-env D2_SOUNDFB_STATE --env ILLBLEED_FF_FAST_SCENES=0
                     --expect "cutscene fast-forward on [(]Start held[)]"
                     --expect "=1:cutscene fast-forward off [(]control[)]"
                     --reject "cutscene fast-forward off [(]the scene ended[)]")
    set_tests_properties(d2_sound_flashback_ff PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_sound_flashback_ff)
    # (those two compare the fast-forward with watching by the whole state's
    # hash, so they run with the faster scene sound off.)  The faster scene
    # fast-forward (d2_game.c ff_rate, on by default): the same flashback
    # fast-forwarded with the scene sound 2x (0.5.7: 3x) and without (the compared run,
    # ILLBLEED_FF_FAST_SCENES=0) reaches control with the same story (the
    # progress fields of a RAM dump, tools/d2_progress_compare.py) and the
    # same AICA registers at control and 300 vblanks on (nothing stuck), in
    # fewer guest frames (D2_SOUNDFB_STATE; SKIPs without)
    add_test(NAME d2_ff_fast_scenes
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ff_fast_scenes.txt"
                     --compare "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ff_fast_scenes.txt"
                     --state-env D2_SOUNDFB_STATE --env ILLBLEED_FF_FAST_SCENES=1
                     --compare-env ILLBLEED_FF_FAST_SCENES=0 --progress ctl.bin --hash-area aica
                     --expect "=1:fast-forward: scene sound x2" --expect "=1:fast-forward: scene sound x1"
                     --expect "=1:cutscene fast-forward off [(]control[)]"
                     --reject "cutscene fast-forward off [(]the scene ended[)]")
    set_tests_properties(d2_ff_fast_scenes PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_ff_fast_scenes)
    # a state loaded during the fast-forward: it ends without a vblank count
    # or speed (the count went back: 0.5.6 printed it wrapped)
    add_test(NAME d2_ff_state_load
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_ff_state_load.txt"
                     --state-env D2_SOUNDFB_STATE
                     --expect "cutscene fast-forward on [(]Start held[)]"
                     --expect "cutscene fast-forward off [(]state load[)]$"
                     --expect "the state loaded"
                     --reject "off [(]state load[)]: [0-9]+ vblanks")
    set_tests_properties(d2_ff_state_load PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_ff_state_load)
    # the fast-forward at the GPU's pace (pvr_display.c FF_GPU_AHEAD /
    # FF_INFLIGHT): a GPU slowed to ~50 ms a render (ILLBLEED_TEST_GPU_SLOW,
    # Vulkan), the flashback fast-forwarded to control with the pace and with
    # the 0.5.6 way: pictures are skipped while the GPU is behind, and the
    # state 180 vblanks into play is the same, its picture (fb) included
    add_test(NAME d2_ff_gpu_pace
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_sound_flashback_ff.txt"
                     --compare "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_sound_flashback_ff.txt"
                     --state-env D2_SOUNDFB_STATE
                     --env ILLBLEED_TEST_GPU_SLOW=0:1000000:600 --env ILLBLEED_RENDERER=vulkan
                     --compare-env ILLBLEED_FF_GPU_PACE=0
                     --expect "fast-forward: [0-9]+ renders drawn, [0-9]+ skipped [(][1-9][0-9]* of them with the GPU behind[)]"
                     --expect "=1:cutscene fast-forward off [(]control[)]")
    set_tests_properties(d2_ff_gpu_pace PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_ff_gpu_pace)
    # widescreen (d2_wide.c): the golden route at 4:3 and 16:9 side by side,
    # the pictures compared (play: the 4:3 centre the same, 3D to the edges;
    # cutscenes: zoomed to fill) and the game's state the same
    add_test(NAME d2_widescreen
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_widescreen_check.py" --exe $<TARGET_FILE:illbleed>)
    set_tests_properties(d2_widescreen PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_widescreen)
    # disc changes by hand, 1 -> 4 -> 1: the title's Opening Movie asks for disc
    # 4, the movie plays from it, Start Game asks for disc 1 and the game starts
    add_test(NAME d2_disc_141
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_disc_141.txt"
                     --env ILLBLEED_AUTO_DISC=0
                     --expect "on disc 4" --expect "back on disc 1" --reject "stopped responding")
    set_tests_properties(d2_disc_141 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_disc_141)
    # the story's change from disc 1 to disc 2: disc 1's last event forced in
    # its last scene (D2_SOUNDFB_STATE; SKIPs without), the continue task asks
    # for disc 2, the automatic swap puts it in and play goes on from disc 2
    add_test(NAME d2_disc_change_12
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_disc_change_12.txt"
                     --state-env D2_SOUNDFB_STATE
                     --expect "the game asks for disc 2 [(]disc 1 in[)]" --expect "tray closed with disc 2"
                     --expect "=1:the change-disc screen hidden" --expect "=1:the change-disc screen gone after [0-9]+ vblanks"
                     --expect "control on disc 2"
                     --reject "is not in the set" --reject "stopped responding")
    set_tests_properties(d2_disc_change_12 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    # ... and a state loaded while that screen is hidden takes the cover off at
    # once (d2_game.c swap_cover_load; code review REVIEW-D2-1 #11): the scene's
    # state saved before the poke, loaded back on the screen
    add_test(NAME d2_disc_change_load
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --env ILLBLEED_MOVIE_SKIP=1 --env ILLBLEED_CUTSCENE_FAST_FORWARD=1   # Original's are off (0.6.1)
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_disc_change_load.txt"
                     --state-env D2_SOUNDFB_STATE
                     --expect "the game asks for disc 2 [(]disc 1 in[)]" --expect "=1:the change-disc screen hidden"
                     --expect "=1:the change-disc screen's cover off [(]state load[)]"
                     --reject "the change-disc screen gone after" --reject "tray closed with disc 2"
                     --reject "is not in the set" --reject "stopped responding")
    set_tests_properties(d2_disc_change_load PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_disc_change_load)
    # ... and the way a player meets it, from a player's state before the gas
    # can (D2_DISC1END_STATE and its card D2_DISC1END_CARD; SKIPs without):
    # disc 1's last scenes and movie unpaced, the change-disc screen hidden
    # (unpaced, the picture covered) while disc 2 goes in, disc 2's first scene
    add_test(NAME d2_disc_change_12_real
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_disc_change_12_real.txt"
                     --state-env D2_DISC1END_STATE --card-env D2_DISC1END_CARD --timeout 3000
                     --expect "the game asks for disc 2 [(]disc 1 in[)]" --expect "tray closed with disc 2"
                     --expect "=1:the change-disc screen hidden" --expect "=1:the change-disc screen gone after [0-9]+ vblanks"
                     --expect "a scene from disc 2"
                     --reject "is not in the set" --reject "stopped responding")
    set_tests_properties(d2_disc_change_12_real PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 3200)
    list(APPEND D2_GAME_TESTS d2_disc_change_12 d2_disc_change_12_real)
    # disc 2 -> 3 from a player's state over the floor hatch near disc 2's end
    # (D2_DISC2END_STATE and its card D2_DISC2END_CARD; SKIPs without): the
    # hatch, the stairs, the corridor and the board scripted, disc 2's last
    # movie, the change-disc screen hidden while disc 3 goes in, the current
    # disc (S+4) 3, disc 3's first scene
    add_test(NAME d2_disc_change_23
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_disc_change_23.txt"
                     --state-env D2_DISC2END_STATE --card-env D2_DISC2END_CARD --timeout 1500
                     --expect "the game asks for disc 3 [(]disc 2 in[)]" --expect "tray closed with disc 3"
                     --expect "=1:the change-disc screen hidden" --expect "=1:the change-disc screen gone after [0-9]+ vblanks"
                     --expect "the current disc is 3" --expect "disc 3's scene runs on"
                     --reject "is not in the set" --reject "stopped responding")
    set_tests_properties(d2_disc_change_23 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_disc_change_23)
    # disc 3 -> 4 from a player's quick save in the dark scene after disc 3's
    # last boss (D2_DISC3END_STATE and its card D2_DISC3END_CARD; SKIPs
    # without): disc 3's last movie, the change-disc screen hidden while disc 4
    # goes in, the current disc (S+4) 4, disc 4's first scene in its area 0x25
    add_test(NAME d2_disc_change_34
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_disc_change_34.txt"
                     --state-env D2_DISC3END_STATE --card-env D2_DISC3END_CARD --timeout 1500
                     --expect "the game asks for disc 4 [(]disc 3 in[)]" --expect "tray closed with disc 4"
                     --expect "=1:the change-disc screen hidden" --expect "=1:the change-disc screen gone after [0-9]+ vblanks"
                     --expect "the current disc is 4" --expect "disc 4's area 0x25" --expect "disc 4's scene runs on"
                     --reject "is not in the set" --reject "stopped responding")
    set_tests_properties(d2_disc_change_34 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)
    list(APPEND D2_GAME_TESTS d2_disc_change_34)
    # a new game from the title with a later disc in (the owner, 0.6.1: "it
    # asked to switch to disc 1"): the automatic swap puts disc 1 in and the
    # opening starts with no button; the change-disc screen stays hidden while
    # it fades out in the new game's first mode (up to 0.6.1 the cover came off
    # 95 vblanks after the request, with ~95 of the screen still to come).
    # States in play on discs 2, 3 and 4 (D2_DISC2END_STATE, D2_DISC3_STATE,
    # D2_DISC4_STATE; each SKIPs without).  Swap off: the console's prompt
    foreach(d2_disc 2 3 4)
        if(d2_disc EQUAL 2)
            set(d2_disc_state D2_DISC2END_STATE)
        else()
            set(d2_disc_state D2_DISC${d2_disc}_STATE)
        endif()
        add_test(NAME d2_new_game_disc${d2_disc}
                 COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                         --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_new_game.txt"
                         --state-env ${d2_disc_state}
                         --expect "=1:the game asks for disc 1 [(]disc ${d2_disc} in[)]" --expect "tray closed with disc 1"
                         --expect "=1:the change-disc screen hidden"
                         --expect "=1:the change-disc screen gone after [23][0-9][0-9] vblanks"
                         --expect "the current disc is 1" --expect "the opening runs"
                         --reject "is not in the set" --reject "stopped responding")
        set_tests_properties(d2_new_game_disc${d2_disc} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
        list(APPEND D2_GAME_TESTS d2_new_game_disc${d2_disc})
    endforeach()
    add_test(NAME d2_new_game_auto_off
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_route_check.py" --exe $<TARGET_FILE:illbleed>
                     --script "${CMAKE_SOURCE_DIR}/tools/input_scripts/d2_new_game_auto_off.txt"
                     --state-env D2_DISC4_STATE --env ILLBLEED_AUTO_DISC=0
                     --expect "automatic disc swap off" --expect "still waiting for disc 1"
                     --reject "the change-disc screen hidden" --reject "tray open")
    set_tests_properties(d2_new_game_auto_off PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
    list(APPEND D2_GAME_TESTS d2_new_game_auto_off)
    # the save corpus (tools/d2_corpus_check.py; docs/DEVELOPING.md "Save
    # corpus"): copies of players' states in the folder D2_CORPUS names, each
    # played for 30 s; SKIPs without it (never in the repository)
    add_test(NAME d2_corpus
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/d2_corpus_check.py" --exe $<TARGET_FILE:illbleed>)
    set_tests_properties(d2_corpus PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 3600)
    list(APPEND D2_GAME_TESTS d2_corpus)
  endif()
endif()

# the runtime's own tests need the runtime's sources (not with SH4RT_PREBUILT)
if(NOT SH4RT_PREBUILT)
# ---- GD-ROM image + BIOS syscall HLE test (args: [disc.gdi] [extracted/files]; SKIPs without an image) ----
add_executable(test_gdrom ${RT}/runtime/tests/test_gdrom.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_gdrom PRIVATE sh4rt)
add_test(NAME test_gdrom COMMAND test_gdrom "" "${CMAKE_SOURCE_DIR}/extracted/files")
set_tests_properties(test_gdrom PROPERTIES SKIP_RETURN_CODE 77)

# ---- D2's own menu sounds (ui_sound_d2.c: COMMON.OSB parser, then the player's disc; SKIPs without one) ----
if(EXISTS "${RT}/runtime/src/ui_sound.c")
add_executable(test_ui_sound_d2 runtime/tests/test_ui_sound_d2.c ${RT}/runtime/tests/stub_funcs.c)
target_include_directories(test_ui_sound_d2 PRIVATE ${SH4RT_SRC_DIRS})
target_link_libraries(test_ui_sound_d2 PRIVATE sh4rt)
# the disc part only in a D2 build: another game's tree has that game's disc,
# without COMMON.OSB (the parser part runs everywhere; the disc part SKIPs)
if(GAME STREQUAL "d2")
  add_test(NAME test_ui_sound_d2 COMMAND test_ui_sound_d2 "${CMAKE_SOURCE_DIR}/extracted/files/1ST_READ.BIN")
else()
  add_test(NAME test_ui_sound_d2 COMMAND test_ui_sound_d2)
endif()
set_tests_properties(test_ui_sound_d2 PROPERTIES SKIP_RETURN_CODE 77)
endif()

# ---- VMU save icon of a game other than Illbleed (saveicon.c; synthetic data) ----
add_executable(test_saveicon ${RT}/runtime/tests/test_saveicon.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_saveicon PRIVATE sh4rt)
add_test(NAME test_saveicon COMMAND test_saveicon)

# ---- "Smooth out the original's slowdowns" (framepace.c): the lightened cost and the interval rule ----
add_executable(test_framepace ${RT}/runtime/tests/test_framepace.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_framepace PRIVATE sh4rt)
add_test(NAME test_framepace COMMAND test_framepace)

# ---- Maple bus test (controller, VMU, Jump Pack frames; scratch VMU image in the build dir) ----
add_executable(test_maple ${RT}/runtime/tests/test_maple.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_maple PRIVATE sh4rt)
add_test(NAME test_maple COMMAND test_maple)
# the memory-card filesystem and Settings > Saves' card management (synthetic
# cards, plus a read-only look at testdata/vmu_after_clear.bin; scratch in the build dir)
add_executable(test_vmufs ${RT}/runtime/tests/test_vmufs.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_vmufs PRIVATE sh4rt)
add_test(NAME test_vmufs COMMAND test_vmufs "${CMAKE_SOURCE_DIR}/testdata/vmu_after_clear.bin")
set_tests_properties(test_vmufs PROPERTIES TIMEOUT 120)
# the pad's reader and motor threads over fake XInput functions (no real pad)
add_executable(test_padthreads ${RT}/runtime/tests/test_padthreads.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_padthreads PRIVATE sh4rt)
add_test(NAME test_padthreads COMMAND test_padthreads)
set_tests_properties(test_padthreads PROPERTIES TIMEOUT 60)

add_executable(test_stallwatch ${RT}/runtime/tests/test_stallwatch.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_stallwatch PRIVATE sh4rt)
add_test(NAME test_stallwatch COMMAND test_stallwatch)
set_tests_properties(test_stallwatch PROPERTIES TIMEOUT 60)
# input scripts (ILLBLEED_INPUT_SCRIPT / ILLBLEED_INPUT_RECORD): parser, scheduler, recorder
add_executable(test_input_script ${RT}/runtime/tests/test_input_script.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_input_script PRIVATE sh4rt)
add_test(NAME test_input_script COMMAND test_input_script)
# the updater: versions, SHA256SUMS.txt, release JSON, zip names, URLs (no network)
# its own updater.c with the test hook (the linker then never takes the runtime's copy)
add_executable(test_updater ${RT}/runtime/tests/test_updater.c ${RT}/runtime/tests/stub_funcs.c ${RT}/runtime/src/updater.c)
target_compile_definitions(test_updater PRIVATE STILLBLEED_UPDATER_TEST)
target_include_directories(test_updater PRIVATE ${SH4RT_SRC_DIRS} ${RT}/third_party/libchdr/deps/miniz-3.1.2)
target_link_libraries(test_updater PRIVATE sh4rt)
add_test(NAME test_updater COMMAND test_updater "${RT}/tests/updater")
# its download, verification and unpacking against a local HTTP server (127.0.0.1 only)
if(WIN32)
  add_test(NAME test_update_flow
           COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tests/updater/test_update_flow.py"
                   --tool $<TARGET_FILE:test_updater> --work "${CMAKE_BINARY_DIR}/test_update_flow")
  set_tests_properties(test_update_flow PROPERTIES TIMEOUT 300)
endif()
# the game (and so a release) is built without the updater's test hook
if(NOT STILLBLEED_UPDATER_TEST)
  set(_hook_files "$<TARGET_FILE:sh4rt>")
  if(TARGET illbleed)
    set(_hook_files "$<TARGET_FILE:illbleed>;${_hook_files}")
  endif()
  add_test(NAME updater_no_test_hook
           COMMAND ${CMAKE_COMMAND} "-DFILES=${_hook_files}"
                   -P "${RT}/tests/updater/no_test_hook.cmake")
endif()
# settings presets (Original / Enhanced / Custom), ini migration, first launch
add_executable(test_settings ${RT}/runtime/tests/test_settings.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_settings PRIVATE sh4rt)
add_test(NAME test_settings COMMAND test_settings)
# the stack-drift check at the safe points (stackdrift.c, coverage.h)
add_executable(test_stackdrift ${RT}/runtime/tests/test_stackdrift.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_stackdrift PRIVATE sh4rt)
add_test(NAME test_stackdrift COMMAND test_stackdrift)
if(WIN32)
  # Settings help text: every row of D2's Settings screen has its description
  # (overlay.cpp overlay_settings_rows), Illbleed-only rows are not on D2's
  add_executable(test_settings_help ${RT}/runtime/tests/test_settings_help.c ${RT}/runtime/tests/stub_funcs.c)
  target_link_libraries(test_settings_help PRIVATE sh4rt)
  add_test(NAME test_settings_help COMMAND test_settings_help)
  set_tests_properties(test_settings_help PROPERTIES TIMEOUT 60 ENVIRONMENT "ILLBLEED_INI=none")
endif()
# reproducible builds: no two runtime/src files define a static function with
# one name (tools/check_static_names.py; docs/DEVELOPING.md "Reproducible builds")
find_program(ILLBLEED_PYTHON NAMES python3 python)
if(ILLBLEED_PYTHON)
  add_test(NAME static_names_unique
           COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/check_static_names.py"
                   "${RT}/runtime/src" "${CMAKE_SOURCE_DIR}/runtime/src")
  set_tests_properties(static_names_unique PROPERTIES TIMEOUT 60)
  # the assists' lists (each game's table, Settings' own list, the gameplay
  # notice's) name the same assists (tools/assists_lists_check.py)
  add_test(NAME assists_lists_agree COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/assists_lists_check.py")
  set_tests_properties(assists_lists_agree PROPERTIES TIMEOUT 60)
  # the runtime split (docs/RUNTIME_SPLIT.md): no shared file tests which game
  # runs outside tools/game_split_waivers.txt
  add_test(NAME game_split
           COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/check_game_split.py"
                   "${RT}/runtime/src" "${RT}/runtime/include" "${CMAKE_SOURCE_DIR}/runtime/src" "${CMAKE_SOURCE_DIR}/runtime/include")
  set_tests_properties(game_split PROPERTIES TIMEOUT 60)
  if(EXISTS "${CMAKE_SOURCE_DIR}/tools/public_snapshot.py")   # not in the public tree itself
  # the public repository's tree, made from HEAD in memory, passes its scan: no private names, no pictures
  # but the owner's own, no game data
  add_test(NAME public_snapshot_scan COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/public_snapshot.py")
  set_tests_properties(public_snapshot_scan PROPERTIES TIMEOUT 120)
  # the release's names are config/d2/package.json's, in the game and in the documents
  add_test(NAME d2_package_names COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/check_package_names.py")
  set_tests_properties(d2_package_names PROPERTIES TIMEOUT 60)
  # a game's own package README and DISCLAIMER: none of STILLBLEED's words, its "Reporting bugs"
  add_test(NAME package_docs COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/check_package_docs.py")
  set_tests_properties(package_docs PROPERTIES TIMEOUT 60)
  # the findings skill's copy here is the same as the runtime's canonical one
  # (tools/skill_sync.py; SKIPs without the submodule)
  add_test(NAME skill_in_sync COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/skill_sync.py")
  set_tests_properties(skill_in_sync PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  endif()
  # control-flow checks (coverage.h, docs/DEVELOPING.md "Control-flow checks"):
  # the coverage maps' merge tool, and every function that plays tricks with
  # the stack or PR is an unwind, a returns-twice function or reviewed
  add_test(NAME coverage_merge COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/test_coverage_merge.py")
  set_tests_properties(coverage_merge PROPERTIES TIMEOUT 60)
  if(GAME STREQUAL "d2")
    add_test(NAME scan_stack_pr_d2
             COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tools/scan_stack_pr.py"
                     "${CMAKE_SOURCE_DIR}/extracted/files/1ST_READ.BIN" --game d2
                     --baseline "${CMAKE_SOURCE_DIR}/config/d2/stack_pr_reviewed.txt")
    set_tests_properties(scan_stack_pr_d2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
  endif()
endif()

# the pad's Back shortcuts: Settings on a clean release, a chord closes it again, L withheld
add_executable(test_padcombo ${RT}/runtime/tests/test_padcombo.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_padcombo PRIVATE sh4rt)
add_test(NAME test_padcombo COMMAND test_padcombo)

# D2 widescreen: D2's on-screen test (0x8C08F946) sees the 16:9 side areas
# as on screen, and the x it hands back is widened (d2_wide.c)
add_executable(test_d2wide runtime/tests/test_d2wide.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_d2wide PRIVATE sh4rt)
add_test(NAME test_d2wide COMMAND test_d2wide)

# D2's texts on the shared screens (game_d2.c k_d2_text): the calibration in plain wording
add_executable(test_d2_text runtime/tests/test_d2_text.c ${RT}/runtime/tests/stub_funcs.c)
target_include_directories(test_d2_text PRIVATE ${SH4RT_SRC_DIRS})
target_link_libraries(test_d2_text PRIVATE sh4rt)
add_test(NAME test_d2_text COMMAND test_d2_text)

# files with the runtime's first names, for a game with names of its own
if(WIN32)
  add_executable(test_oldnames ${RT}/runtime/tests/test_oldnames.c ${RT}/runtime/tests/stub_funcs.c)
  target_link_libraries(test_oldnames PRIVATE sh4rt)
  add_test(NAME test_oldnames COMMAND test_oldnames)
endif()

# the game's installer texts (product_game.h from its package.json, through
# dc-runtime tools/setup/product.h): no STILLBLEED / Illbleed, "discs" for a
# set, no placeholder support link
if(TARGET game-setup)
  add_executable(test_game_product runtime/tests/test_game_product.c)
  target_include_directories(test_game_product PRIVATE "${CMAKE_BINARY_DIR}/product" ${RT}/tools/setup)
  target_compile_definitions(test_game_product PRIVATE PRODUCT_GAME_HEADER)
  add_test(NAME test_game_product COMMAND test_game_product)
endif()

# renderer / presenter choice and the Vulkan crash guard (rendersel.c)
add_executable(test_rendersel ${RT}/runtime/tests/test_rendersel.c ${RT}/runtime/src/rendersel.c)
target_include_directories(test_rendersel PRIVATE ${SH4RT_INCLUDE_DIRS})
add_test(NAME test_rendersel COMMAND test_rendersel)
if(WIN32)
  # the Direct3D 11 presenter offscreen (hidden window, hardware and WARP)
  add_executable(test_d3d11 ${RT}/runtime/tests/test_d3d11.c ${RT}/runtime/tests/stub_funcs.c)
  target_link_libraries(test_d3d11 PRIVATE sh4rt)
  add_test(NAME test_d3d11 COMMAND test_d3d11)
  set_tests_properties(test_d3d11 PROPERTIES TIMEOUT 120)
endif()
if(MSVC)
  # runtime/src/d3d11_abi.h against the Windows SDK's d3d11.h / dxgi1_6.h (the
  # runtime does not use llvm-mingw's Wine-derived ones); compile-time checks, MSVC/clang-cl only
  add_executable(test_d3d11_abi ${RT}/runtime/tests/test_d3d11_abi.c)
  target_include_directories(test_d3d11_abi PRIVATE ${SH4RT_SRC_DIRS})
  add_test(NAME test_d3d11_abi COMMAND test_d3d11_abi)
endif()

add_executable(test_kbm ${RT}/runtime/tests/test_kbm.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_kbm PRIVATE sh4rt)
add_test(NAME test_kbm COMMAND test_kbm)

add_executable(test_titlereset ${RT}/runtime/tests/test_titlereset.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_titlereset PRIVATE sh4rt)
add_test(NAME test_titlereset COMMAND test_titlereset)

add_executable(test_menujump ${RT}/runtime/tests/test_menujump.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_menujump PRIVATE sh4rt)
add_test(NAME test_menujump COMMAND test_menujump)
add_executable(test_mapzoom ${RT}/runtime/tests/test_mapzoom.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_mapzoom PRIVATE sh4rt)
add_test(NAME test_mapzoom COMMAND test_mapzoom)
add_executable(test_minigame ${RT}/runtime/tests/test_minigame.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_minigame PRIVATE sh4rt)
add_test(NAME test_minigame COMMAND test_minigame)
# bug reports: path redaction, system.txt formatters, the PNG encoder
add_executable(test_bugreport ${RT}/runtime/tests/test_bugreport.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_bugreport PRIVATE sh4rt)
add_test(NAME test_bugreport COMMAND test_bugreport)
# the bug report's replay tape (replay.h): order, several polls a vblank, text round trip, limits
add_executable(test_replay ${RT}/runtime/tests/test_replay.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_replay PRIVATE sh4rt)
add_test(NAME test_replay COMMAND test_replay)
# save states: the quick-save backup rotation and its failure paths
add_executable(test_savestate ${RT}/runtime/tests/test_savestate.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_savestate PRIVATE sh4rt)
add_test(NAME test_savestate COMMAND test_savestate)
# disc images: malformed .gdi, .cue and .chd files are refused cleanly (synthetic files in the build dir)
add_executable(test_discimg ${RT}/runtime/tests/test_discimg.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_discimg PRIVATE sh4rt)
add_test(NAME test_discimg COMMAND test_discimg)
# the installed game data reads byte for byte what the disc image reads: a
# synthetic image always, the player's disc (every sector, .gdi and a .cue
# beside it) when extracted/disc_image.txt names one (else SKIP); writes
# about 1.2 GB into the build dir for a moment
add_executable(test_discdata ${RT}/runtime/tests/test_discdata.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_discdata PRIVATE sh4rt)
add_test(NAME test_discdata COMMAND test_discdata "${CMAKE_BINARY_DIR}" WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(test_discdata PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)
# the session log keeps writing its file while the original output never reads
add_executable(test_logfile ${RT}/runtime/tests/test_logfile.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_logfile PRIVATE sh4rt)
add_test(NAME test_logfile COMMAND test_logfile)
set_tests_properties(test_logfile PROPERTIES TIMEOUT 120)
# the watchdog's signs of a game that stopped (SR.BL held, calls to no code, no renders)
add_executable(test_watchdog ${RT}/runtime/tests/test_watchdog.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_watchdog PRIVATE sh4rt)
add_test(NAME test_watchdog COMMAND test_watchdog)
# the installer's build-cache clear: path refusals (roots, profile, LOCALAPPDATA),
# the launcher's folder kept, junctions removed as links (scratch folders in the build dir)
if(WIN32)
  add_executable(test_setup_cache ${RT}/tools/setup/test_cacheclean.c ${RT}/tools/setup/cacheclean.c ${RT}/tools/setup/util.c)
  target_include_directories(test_setup_cache PRIVATE ${RT}/tools/setup)
  target_compile_definitions(test_setup_cache PRIVATE _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
  target_link_libraries(test_setup_cache PRIVATE bcrypt)
  add_test(NAME test_setup_cache COMMAND test_setup_cache "${CMAKE_BINARY_DIR}/test_setup_cache")
  # the installer's VMU-icon-to-ICO converter and icon locator, on a made-up
  # icon and a synthetic boot file (no game data)
  add_executable(test_setup_vmuicon ${RT}/tools/setup/test_vmuicon.c ${RT}/tools/setup/vmuicon.c ${RT}/tools/setup/miniz_setup.c)
  target_include_directories(test_setup_vmuicon PRIVATE ${RT}/tools/setup ${LIBCHDR_INCLUDES})
  target_compile_definitions(test_setup_vmuicon PRIVATE _CRT_SECURE_NO_WARNINGS)
  add_test(NAME test_setup_vmuicon COMMAND test_setup_vmuicon)
  # D2: the icon found in the player's own boot file the way D2's setup looks
  # for it (package.json vmu_icon "vms"); skipped (77) without extracted\
  if(GAME STREQUAL "d2")
    add_test(NAME test_setup_vmuicon_d2_boot
             COMMAND test_setup_vmuicon "${CMAKE_SOURCE_DIR}/extracted/files/1ST_READ.BIN" vms)
    set_tests_properties(test_setup_vmuicon_d2_boot PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  # the setup window's install folder checks, in-place detection, the
  # Installed apps entry's values and the uninstall's keep-saves selection
  # (scratch folders in the build dir; no registry, no shortcuts)
  add_executable(test_setup_install ${RT}/tools/setup/test_install.c ${RT}/tools/setup/install.c ${RT}/tools/setup/util.c)
  target_include_directories(test_setup_install PRIVATE ${RT}/tools/setup)
  target_compile_definitions(test_setup_install PRIVATE _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
  target_link_libraries(test_setup_install PRIVATE bcrypt shell32 ole32 advapi32)
  add_test(NAME test_setup_install COMMAND test_setup_install "${CMAKE_BINARY_DIR}/test_setup_install")
endif()
# the installer's disc and game-data paths (review 4 A-2, A-3, A-7) on a
# synthetic disc, with a stand-in for the built game (no game data, no compiler,
# no network; everything under the build dir)
if(WIN32 AND TARGET stillbleed-setup AND ILLBLEED_PYTHON)
  add_executable(test_setup_fakegame ${RT}/tools/setup/test_fakegame.c)
  target_compile_definitions(test_setup_fakegame PRIVATE _CRT_SECURE_NO_WARNINGS)
  add_test(NAME test_setup_flow
           COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tests/setup/test_setup_flow.py"
                   --setup $<TARGET_FILE:stillbleed-setup> --fakegame $<TARGET_FILE:test_setup_fakegame>
                   --work "${CMAKE_BINARY_DIR}/test_setup_flow")
  set_tests_properties(test_setup_flow PROPERTIES TIMEOUT 600)
  # a game on several discs (D2): the set found beside disc 1, every disc
  # checked and installed, a wrong or missing disc refused (fake two-disc set)
  add_test(NAME test_setup_set
           COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tests/setup/test_setup_set.py"
                   --setup $<TARGET_FILE:stillbleed-setup-hooks> --work "${CMAKE_BINARY_DIR}/test_setup_set")
  set_tests_properties(test_setup_set PROPERTIES TIMEOUT 600)
  # the shipped setups are built without the test hooks (the -hooks copies,
  # the positive control, have them)
  set(_setups "$<TARGET_FILE:stillbleed-setup>")
  set(_hooked "$<TARGET_FILE:stillbleed-setup-hooks>")
  if(TARGET game-setup)
    list(APPEND _setups "$<TARGET_FILE:game-setup>")
    list(APPEND _hooked "$<TARGET_FILE:game-setup-hooks>")
  endif()
  add_test(NAME setup_no_test_hook
           COMMAND ${CMAKE_COMMAND} "-DFILES=${_setups}" "-DHOOKED=${_hooked}"
                   -P "${RT}/tests/setup/no_test_hook.cmake")
  if(TARGET game-setup)   # the same with the game's own names (config/<game>/package.json)
    add_test(NAME test_setup_set_game
             COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tests/setup/test_setup_set.py"
                     --setup $<TARGET_FILE:game-setup-hooks> --work "${CMAKE_BINARY_DIR}/test_setup_set_game"
                     --game-exe "${_game_exe}")
    set_tests_properties(test_setup_set_game PROPERTIES TIMEOUT 600)
  endif()
  # STILLBLEED.exe --apply-update (the in-game updater's install: backup, the new
  # setup, the swap, the check, the rollback) with a stand-in setup, on a made-up install
  if(TARGET STILLBLEED)
    add_executable(test_setup_fakesetup ${RT}/tools/setup/test_fakesetup.c)
    target_compile_definitions(test_setup_fakesetup PRIVATE _CRT_SECURE_NO_WARNINGS)
    if(MINGW)
      target_link_options(test_setup_fakesetup PRIVATE -municode)   # wmain
    endif()
    add_test(NAME test_apply_update
             COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tests/updater/test_apply_update.py"
                     --stub $<TARGET_FILE:STILLBLEED> --fakesetup $<TARGET_FILE:test_setup_fakesetup>
                     --work "${CMAKE_BINARY_DIR}/test_apply_update")
    set_tests_properties(test_apply_update PROPERTIES TIMEOUT 300)
    # STILLBLEED.exe --headless --install-dir / --uninstall (the setup window's
    # flows without a window): a copy into another folder, shortcuts, the
    # Installed apps entry (a test key under HKCU, removed again), the update
    # of an install, the uninstall keeping or deleting the saves (the window's
    # pages as PNGs: STILLBLEED.exe --ui-shot <dir>, by hand; it opens windows)
    add_test(NAME test_install_flow
             COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tests/setup/test_install_flow.py"
                     --stub $<TARGET_FILE:STILLBLEED-hooks> --fakesetup $<TARGET_FILE:test_setup_fakesetup>
                     --work "${CMAKE_BINARY_DIR}/test_install_flow")
    set_tests_properties(test_install_flow PROPERTIES TIMEOUT 300)
    if(TARGET game-stub)   # an install with the game's earlier names, upgraded
      add_test(NAME test_old_names
               COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tests/setup/test_old_names.py"
                       --stub $<TARGET_FILE:game-stub-hooks> --fakesetup $<TARGET_FILE:test_setup_fakesetup>
                       --package "${_pkg_desc}" --work "${CMAKE_BINARY_DIR}/test_old_names")
      set_tests_properties(test_old_names PROPERTIES TIMEOUT 300)
    endif()
    # the shipped stubs without their test hooks (the -hooks copies have them)
    set(_stubs "$<TARGET_FILE:STILLBLEED>")
    set(_stubs_hooked "$<TARGET_FILE:STILLBLEED-hooks>")
    if(TARGET game-stub)
      list(APPEND _stubs "$<TARGET_FILE:game-stub>")
      list(APPEND _stubs_hooked "$<TARGET_FILE:game-stub-hooks>")
    endif()
    add_test(NAME setup_no_test_hook_stub
             COMMAND ${CMAKE_COMMAND} "-DFILES=${_stubs}" "-DHOOKED=${_stubs_hooked}"
                     "-DHOOKS=STILLBLEED_TEST_UNINSTALL_KEY;STILLBLEED_TEST_OLD_UNINSTALL_KEY;STILLBLEED_TEST_SHORTCUTS"
                     -P "${RT}/tests/setup/no_test_hook.cmake")
  endif()
endif()
# the release gate's and make_release's own checks (review 4 A-7, A-8, A-9):
# the disc choice, link removal, promote's order, the release folder check,
# the commit in the build info; no build, everything under the build dir
if(WIN32 AND ILLBLEED_PYTHON AND EXISTS "${CMAKE_SOURCE_DIR}/tools/gate.py")
  add_test(NAME test_gate
           COMMAND "${ILLBLEED_PYTHON}" -I "${CMAKE_SOURCE_DIR}/tests/gate/test_gate.py"
                   --work "${CMAKE_BINARY_DIR}/test_gate" --cmake "${CMAKE_COMMAND}")
  set_tests_properties(test_gate PROPERTIES TIMEOUT 120)
endif()

# ---- translated gdFs against the GD-ROM HLE (links the game's generated
#      objects; args: <1ST_READ.BIN> [disc.gdi] [extracted/files]; SKIPs (77)
#      without a disc image) ----
if(NOT SH4RT_TESTS_ONLY AND NOT GAME)
  add_executable(test_gdfs runtime/tests/test_gdfs.c $<TARGET_OBJECTS:illbleed_gen>)
  target_include_directories(test_gdfs PRIVATE "${GEN_DIR}")
  target_link_libraries(test_gdfs PRIVATE sh4rt)
  add_test(NAME test_gdfs COMMAND test_gdfs "${CMAKE_SOURCE_DIR}/extracted/files/1ST_READ.BIN" ""
           "${CMAKE_SOURCE_DIR}/extracted/files")
  set_tests_properties(test_gdfs PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
endif()

# ---- ARM7 (AICA sound CPU) interpreter test ----
add_executable(test_arm7 ${RT}/runtime/tests/test_arm7.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_arm7 PRIVATE sh4rt)
add_test(NAME test_arm7 COMMAND test_arm7)
# ARM7 translation vs interpreter (and the lockstep check) on a synthetic
# program, generated and translated at build time (no game data)
set(_arm7x_t "${CMAKE_BINARY_DIR}/arm7x/arm7x_test")
add_custom_command(OUTPUT "${_arm7x_t}_image.c"
  COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tests/arm7x/make_test_image.py" "${_arm7x_t}.bin" "${_arm7x_t}_entries.txt"
  COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/recomp/arm7_recomp.py" --raw --drv "${_arm7x_t}.bin"
          --entries "${_arm7x_t}_entries.txt" --out "${_arm7x_t}_image.c" --symbol arm7x_test_image
  DEPENDS "${RT}/tests/arm7x/make_test_image.py" "${RT}/recomp/arm7_recomp.py"
  COMMENT "Translating the ARM7 test program")
add_executable(test_arm7x ${RT}/runtime/tests/test_arm7x.c "${_arm7x_t}_image.c" ${RT}/runtime/tests/stub_funcs.c)
target_include_directories(test_arm7x PRIVATE ${SH4RT_SRC_DIRS})
target_link_libraries(test_arm7x PRIVATE sh4rt)
add_test(NAME test_arm7x COMMAND test_arm7x)
# AICA registers/timers/voices + MANATEE.DRV boot on the ARM7 (exits 77, skipped, without the file)
add_executable(test_aica ${RT}/runtime/tests/test_aica.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_aica PRIVATE sh4rt)
add_test(NAME test_aica COMMAND test_aica "${CMAKE_SOURCE_DIR}/extracted/files/AMAZON/MANATEE.DRV")
set_tests_properties(test_aica PROPERTIES SKIP_RETURN_CODE 77)
# menu sounds (ui_sound.h): the built-in set, the mix, the volume, the off
# setting, the SAMPLE.MLT parser (the player's file when there is one)
add_executable(test_ui_sound ${RT}/runtime/tests/test_ui_sound.c ${RT}/runtime/tests/stub_funcs.c)
target_include_directories(test_ui_sound PRIVATE ${SH4RT_SRC_DIRS})
target_link_libraries(test_ui_sound PRIVATE sh4rt)
add_test(NAME test_ui_sound COMMAND test_ui_sound "${CMAKE_SOURCE_DIR}/extracted/files/AMAZON/SAMPLE.MLT")

# ---- PowerVR2: TA decoder, render list, software rasteriser, framebuffer/scan-out ----
add_executable(test_ta ${RT}/runtime/tests/test_ta.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_ta PRIVATE sh4rt)
add_test(NAME test_ta COMMAND test_ta)
# texture decoder: per-format fast loops vs the per-texel reference on random
# VRAM, every format; VRAM write generations
add_executable(test_texdecode ${RT}/runtime/tests/test_texdecode.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_texdecode PRIVATE sh4rt)
add_test(NAME test_texdecode COMMAND test_texdecode)
# display modes: mode choice, automatic internal resolution, Alt+Enter and the
# windowed / borderless / exclusive state machine with fake display operations
add_executable(test_display ${RT}/runtime/tests/test_display.c ${RT}/runtime/src/display_modes.c)
target_include_directories(test_display PRIVATE ${SH4RT_INCLUDE_DIRS})
add_test(NAME test_display COMMAND test_display)
# the pipeline cache file across versions (pipecache.h): keys kept over a
# shader change, dropped for another key layout, old files read
add_executable(test_pipecache ${RT}/runtime/tests/test_pipecache.c ${RT}/runtime/src/pipecache.c)
target_include_directories(test_pipecache PRIVATE ${SH4RT_INCLUDE_DIRS})
add_test(NAME test_pipecache COMMAND test_pipecache)
# GPU (Vulkan) vs software backend on test_ta's scenes, saved as render lists
# by test_ta; SKIPs (passes) without a Vulkan 1.3 device.  Also takes
# directories of game render lists (ILLBLEED_RLIST_DUMP) by hand.
add_executable(test_gpu ${RT}/runtime/tests/test_gpu.c ${RT}/runtime/tests/stub_funcs.c)
target_link_libraries(test_gpu PRIVATE sh4rt)
add_test(NAME test_ta_rlists COMMAND test_ta --rlist-dir "${CMAKE_BINARY_DIR}/ta_rlists")
set_tests_properties(test_ta_rlists PROPERTIES FIXTURES_SETUP ta_rlists)
add_test(NAME test_gpu COMMAND test_gpu --check "${CMAKE_BINARY_DIR}/ta_rlists")
set_tests_properties(test_gpu PROPERTIES FIXTURES_REQUIRED ta_rlists SKIP_RETURN_CODE 77)
add_test(NAME test_gpu_synthetic COMMAND test_gpu --check --synthetic --out "${CMAKE_BINARY_DIR}/gpu_synthetic")
set_tests_properties(test_gpu_synthetic PROPERTIES SKIP_RETURN_CODE 77)
# the per-pixel lists grow when the old and the new buffer never fit at once
# (pvr_vk.c oit_ensure's test hook): the old one is freed, the new size made
# alone, and the synthetic translucency scenes still match their oracle
add_test(NAME test_gpu_oit_grow_alone COMMAND test_gpu --check --synthetic --out "${CMAKE_BINARY_DIR}/gpu_oit_grow_alone")
set_tests_properties(test_gpu_oit_grow_alone PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "ILLBLEED_VK_TEST_OIT_GROW_FAIL=1"
                     PASS_REGULAR_EXPRESSION "per-pixel lists of [0-9]+ fragments made after the old"
                     FAIL_REGULAR_EXPRESSION "cannot allocate per-pixel lists;translucency dropped;[1-9][0-9]* failures")
# the per-pixel lists grow with deferred renders in flight (test_gpu
# run_oit_grow): the old buffer retired and freed on the worker, no wait for
# the GPU on the render thread, every picture bit-identical; and the same with
# ILLBLEED_VK_RETIRE=0 (the wait-and-free path, as up to 0.5.3).  By hand:
# test_gpu --scale 7 --grow-mib 1184 --oit-grow (the owner's 900 -> 1,184 MiB)
add_test(NAME test_gpu_oit_grow COMMAND test_gpu --check --oit-grow)
set_tests_properties(test_gpu_oit_grow PROPERTIES SKIP_RETURN_CODE 77
                     PASS_REGULAR_EXPRESSION "per-pixel lists grown from [0-9.]+ to [0-9.]+ MiB: [0-9.]+ ms on the render thread \\(allocation [0-9.]+ ms, no wait for the GPU\\)"
                     FAIL_REGULAR_EXPRESSION "FAIL;wait-and-free path;[1-9][0-9]* failures")
add_test(NAME test_gpu_oit_grow_wait COMMAND test_gpu --check --oit-grow)
set_tests_properties(test_gpu_oit_grow_wait PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "ILLBLEED_VK_RETIRE=0"
                     PASS_REGULAR_EXPRESSION "the wait for the idle GPU and the free included"
                     FAIL_REGULAR_EXPRESSION "FAIL;[1-9][0-9]* failures")
# old + new never fit at once (the test hook) with renders in flight: the
# wait-and-free fallback, logged, pictures still bit-identical
add_test(NAME test_gpu_oit_grow_fallback COMMAND test_gpu --check --oit-grow)
set_tests_properties(test_gpu_oit_grow_fallback PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "ILLBLEED_VK_TEST_OIT_GROW_FAIL=1"
                     PASS_REGULAR_EXPRESSION "old \\+ new did not fit at once: the wait-and-free path"
                     FAIL_REGULAR_EXPRESSION "FAIL;[1-9][0-9]* failures")
# an overflowed render drawn again with later renders in flight into its slot
# (test_gpu run_oit_redo; code review D2-1 M1): one redraw, into the scratch
# slot, every readback its own scene's, each slot its newest picture
add_test(NAME test_gpu_oit_redo COMMAND test_gpu --check --oit-redo)
set_tests_properties(test_gpu_oit_redo PROPERTIES SKIP_RETURN_CODE 77
                     PASS_REGULAR_EXPRESSION "round 2: 2 renders in flight over slots 0 / 1, the first overflowed: 1 redraw\\(s\\), 0 into the scratch"
                     FAIL_REGULAR_EXPRESSION "FAIL;[1-9][0-9]* failures")
# the presenter's display gamma: shader = table, identity (bit-identical) at 1.00
add_test(NAME test_gpu_present COMMAND test_gpu --present)
set_tests_properties(test_gpu_present PROPERTIES SKIP_RETURN_CODE 77)

# ---- SH-4 interpreter fallback (own function table, no stub_funcs.c) ----
add_executable(test_interp ${RT}/runtime/tests/test_interp.c)
target_link_libraries(test_interp PRIVATE sh4rt)
add_test(NAME test_interp COMMAND test_interp)
# ---- shadow checker on store-queue code: faithful and faulty translated twins,
#      the ILLBLEED_SHADOW_FAULT=sq positive control, replay (own function table) ----
add_executable(test_shadow ${RT}/runtime/tests/test_shadow.c)
target_link_libraries(test_shadow PRIVATE sh4rt)
add_test(NAME test_shadow COMMAND test_shadow "${CMAKE_BINARY_DIR}/test_shadow_out")
endif()   # NOT SH4RT_PREBUILT

# The tests that start the game or run its translated code with the runtime
# are headless by themselves: a plain `ctest` (no variables set by hand) never
# opens a window, polls the pad or keyboard, or opens the sound device.  Their
# scripts may set more (golden.py starts from an ILLBLEED_-free environment).
# The other tests are left alone on purpose: test_kbm, test_padcombo and the
# like check host-input and window behaviour that these variables turn off,
# and set what they need themselves (test_maple, test_aica).
set(ILLBLEED_HEADLESS_ENV "ILLBLEED_WINDOW=0;ILLBLEED_HOST_INPUT=0;ILLBLEED_AUDIO=null")
foreach(_t golden_boot_to_gameplay savestate_roundtrip quickmenu_equiv headless_no_window vmucards_save_b1 test_gdfs ${D2_GAME_TESTS})
  if(TEST ${_t})
    set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT ${ILLBLEED_HEADLESS_ENV})
  endif()
endforeach()
# the test's name for the coverage maps it keeps (D2_COVERAGE_DIR:
# tools/d2_route_check.py coverage_name; tests share scripts)
foreach(_t ${D2_GAME_TESTS})
  if(TEST ${_t})
    set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT "D2_TEST_NAME=${_t}")
  endif()
endforeach()

# ---- hardware oracle: probe discs 6-10 run through this runtime and compared with
#      what the owner's Dreamcast produced (tools/dc_timing_probe/oracle.py; README
#      "Hardware oracle").  Fails only on a NEW difference from the console; known
#      ones are listed with their d2.md fix-list item in oracle_expect.json (disc
#      10's with hardware-probes.md's "p10.N"). ----
if(NOT SH4RT_PREBUILT AND ILLBLEED_PYTHON)
  add_executable(probe_harness ${RT}/tools/dc_timing_probe/harness/probe_harness.c ${RT}/runtime/tests/stub_funcs.c)
  target_compile_definitions(probe_harness PRIVATE PROBE_HARNESS_WITH_SH4RT)
  target_link_libraries(probe_harness PRIVATE sh4rt)
  # disc 10 (ARM7 / AICA timing, TA sizes, render-done times) has no pictures: the
  # software renderer only
  add_test(NAME oracle_probe10
           COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tools/dc_timing_probe/oracle.py"
                   --disc 10 --harness $<TARGET_FILE:probe_harness> --work "${CMAKE_BINARY_DIR}/oracle")
  set_tests_properties(oracle_probe10 PROPERTIES TIMEOUT 300 LABELS oracle PROCESSORS 1
                       ENVIRONMENT "${ILLBLEED_HEADLESS_ENV};ILLBLEED_INI=none;ILLBLEED_RENDERER=software;ILLBLEED_PVR_THREADS=1;ILLBLEED_TEX_THREADS=1")
  foreach(_disc 6 7 8 9)
    add_test(NAME oracle_probe${_disc}
             COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tools/dc_timing_probe/oracle.py"
                     --disc ${_disc} --harness $<TARGET_FILE:probe_harness> --work "${CMAKE_BINARY_DIR}/oracle")
    set_tests_properties(oracle_probe${_disc} PROPERTIES TIMEOUT 300 LABELS oracle PROCESSORS 1
                         ENVIRONMENT "${ILLBLEED_HEADLESS_ENV};ILLBLEED_INI=none;ILLBLEED_RENDERER=software;ILLBLEED_PVR_THREADS=1;ILLBLEED_TEX_THREADS=1")
    # the same discs through the Vulkan renderer (1x, no MSAA, per-pixel
    # translucency on), against its own record of known differences
    # (oracle_expect.json "differ_vulkan"); skipped without a Vulkan device
    add_test(NAME oracle_vk_probe${_disc}
             COMMAND "${ILLBLEED_PYTHON}" -I "${RT}/tools/dc_timing_probe/oracle.py"
                     --disc ${_disc} --harness $<TARGET_FILE:probe_harness> --work "${CMAKE_BINARY_DIR}/oracle"
                     --renderer vulkan)
    set_tests_properties(oracle_vk_probe${_disc} PROPERTIES TIMEOUT 300 LABELS "oracle;vulkan" PROCESSORS 1
                         SKIP_RETURN_CODE 77
                         ENVIRONMENT "${ILLBLEED_HEADLESS_ENV};ILLBLEED_INI=none;ILLBLEED_PVR_THREADS=1;ILLBLEED_TEX_THREADS=1")
  endforeach()
endif()
