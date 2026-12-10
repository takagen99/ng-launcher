cmake_minimum_required(VERSION 3.16)
# release version: VERSION in the source root (raised for every release, see CHANGELOG.md)
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/VERSION NGL_VERSION LIMIT_COUNT 1)
project(neogeo_launcher VERSION ${NGL_VERSION} LANGUAGES C CXX)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/VERSION)
# no build-machine paths in the binaries (__FILE__ in asserts, debug info)
add_compile_options(-ffile-prefix-map=${CMAKE_SOURCE_DIR}=. -ffile-prefix-map=${CMAKE_BINARY_DIR}=.)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)

# --- Musashi: m68kops.c/h are generated from m68k_in.c -------------------
set(MUSASHI ${CMAKE_SOURCE_DIR}/third_party/musashi)
# m68kmake runs during the build; when cross-compiling (Windows) a host build of it is passed in
if(CMAKE_CROSSCOMPILING)
  if(NOT NGL_HOST_M68KMAKE)
    message(FATAL_ERROR "cross build: pass -DNGL_HOST_M68KMAKE=<m68kmake built for the build machine>")
  endif()
  get_filename_component(M68KMAKE ${NGL_HOST_M68KMAKE} ABSOLUTE)
  set(M68KMAKE_DEP ${M68KMAKE})
else()
  add_executable(m68kmake ${MUSASHI}/m68kmake.c)
  set(M68KMAKE m68kmake)
  set(M68KMAKE_DEP m68kmake)
endif()
add_custom_command(
  OUTPUT ${CMAKE_BINARY_DIR}/musashi/m68kops.c ${CMAKE_BINARY_DIR}/musashi/m68kops.h
  COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/musashi
  COMMAND ${M68KMAKE} ${CMAKE_BINARY_DIR}/musashi ${MUSASHI}/m68k_in.c
  DEPENDS ${M68KMAKE_DEP} ${MUSASHI}/m68k_in.c)
add_library(musashi STATIC
  ${MUSASHI}/m68kcpu.c ${MUSASHI}/m68kdasm.c ${MUSASHI}/softfloat/softfloat.c
  ${CMAKE_BINARY_DIR}/musashi/m68kops.c ${CMAKE_SOURCE_DIR}/src/musashi_glue_ngl.c)
target_include_directories(musashi PUBLIC ${MUSASHI} ${CMAKE_BINARY_DIR}/musashi ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(musashi PUBLIC MUSASHI_CNF="m68kconf_ngl.h")
target_compile_options(musashi PRIVATE -w)

# --- ymfm (YM2610) --------------------------------------------------------
set(YMFM ${CMAKE_SOURCE_DIR}/third_party/ymfm/src)
add_library(ymfm STATIC ${YMFM}/ymfm_opn.cpp ${YMFM}/ymfm_adpcm.cpp ${YMFM}/ymfm_ssg.cpp)
target_include_directories(ymfm PUBLIC ${YMFM})
target_compile_options(ymfm PRIVATE -w)

# --- libchdr (read CHD images directly) ------------------------------------
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CHDR_WANT_TESTS OFF CACHE BOOL "" FORCE)
set(CHDR_WANT_RAW_DATA_SECTOR ON CACHE BOOL "" FORCE)
# ZIP reader for cartridge sets (MAME/FBNeo) from the same miniz
set(MINIZ_ARCHIVE_APIS ON CACHE BOOL "" FORCE)
set(MINIZ_STDIO ON CACHE BOOL "" FORCE)
# compression for save states
set(MINIZ_DEFLATE_APIS ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/libchdr EXCLUDE_FROM_ALL)

# --- Dear ImGui (MIT): library frontend --------------------------------------
set(IMGUI ${CMAKE_SOURCE_DIR}/third_party/imgui)
add_library(imgui STATIC ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp
  ${IMGUI}/imgui_widgets.cpp ${IMGUI}/backends/imgui_impl_sdl2.cpp ${IMGUI}/backends/imgui_impl_sdlrenderer2.cpp
  ${IMGUI}/backends/imgui_impl_opengl3.cpp)
target_include_directories(imgui PUBLIC ${IMGUI} ${IMGUI}/backends ${SDL2_INCLUDE_DIRS})
target_compile_options(imgui PRIVATE -w)

# --- Port ------------------------------------------------------------------
add_executable(neogeo-launcher
  src/main.c src/bus68k.c src/hle_bios.c src/video.c src/disc.c src/cart.c src/cart_prot.c src/sound.cpp
  src/recomp_rt.c src/savestate.c src/gui.cpp src/settings.cpp src/neoui.cpp src/controls_ui.cpp src/present.cpp src/fullscreen.cpp
  src/platform.c third_party/neogeorecomp/src/cpu.c
  src/studio/mod_apply.c src/widescreen.c src/games/kof98.c src/games/kof94.c src/music.c src/hd.c)   # STUDIO: --mod, widescreen, MP3 music
target_compile_definitions(neogeo-launcher PRIVATE NGL_VERSION="${NGL_VERSION}")
find_package(OpenGL REQUIRED)
target_include_directories(neogeo-launcher PRIVATE src src/studio src/rt third_party/dr_libs third_party/librashader ${CMAKE_SOURCE_DIR}/third_party/libchdr/deps/miniz-3.1.2 third_party/neogeorecomp/include ${SDL2_INCLUDE_DIRS} ${CMAKE_SOURCE_DIR}/third_party/chips/chips)
if(WIN32)
  # no console window; UTF-8 code page and icon from the resource file; runtime DLLs of MinGW linked in
  target_sources(neogeo-launcher PRIVATE packaging/windows/neogeo-launcher.rc)
  find_library(NGL_SDL2_IMPLIB NAMES libSDL2.dll.a REQUIRED)       # import library: SDL2.dll ships next to the .exe
  target_link_libraries(neogeo-launcher PRIVATE musashi ymfm chdr-static miniz imgui OpenGL::GL ${NGL_SDL2_IMPLIB} winmm)
  target_link_options(neogeo-launcher PRIVATE -mwindows -static)   # only SDL2.dll and system DLLs stay dynamic
else()
  target_link_libraries(neogeo-launcher PRIVATE musashi ymfm chdr-static miniz imgui OpenGL::GL ${CMAKE_DL_LIBS} ${SDL2_LIBRARIES} m)
endif()
target_compile_options(neogeo-launcher PRIVATE -Wall -Wno-unused-function)
# Generated game libraries access runtime symbols (ng_cpu, bus_read*, ...)
set_target_properties(neogeo-launcher PROPERTIES ENABLE_EXPORTS ON)
# installed: bundled libraries (AppImage) in ../lib
set_target_properties(neogeo-launcher PROPERTIES INSTALL_RPATH "\$ORIGIN/../lib")

# --- Static recompiler (68k -> C), based on neogeorecomp (MIT) ----
set(NGR ${CMAKE_SOURCE_DIR}/third_party/neogeorecomp)
add_library(musashi_ng STATIC
  ${MUSASHI}/m68kcpu.c ${MUSASHI}/m68kdasm.c ${MUSASHI}/softfloat/softfloat.c
  ${CMAKE_BINARY_DIR}/musashi/m68kops.c)
target_include_directories(musashi_ng PUBLIC ${MUSASHI} ${CMAKE_BINARY_DIR}/musashi ${NGR}/src)
target_compile_definitions(musashi_ng PUBLIC MUSASHI_CNF="ng_musashi_conf.h")
target_compile_options(musashi_ng PRIVATE -w)
add_executable(m68krecomp
  ${NGR}/tools/m68krecomp/main.c ${NGR}/tools/m68krecomp/decode.c
  ${NGR}/tools/m68krecomp/emit.c ${NGR}/tools/m68krecomp/recomp.c
  ${NGR}/src/romload.c ${NGR}/src/musashi_glue.c)
target_include_directories(m68krecomp PRIVATE ${NGR}/include ${NGR}/src ${NGR}/tools/m68krecomp)
target_link_libraries(m68krecomp PRIVATE musashi_ng m)
if(WIN32)
  target_link_options(m68krecomp PRIVATE -static)
endif()
target_compile_options(m68krecomp PRIVATE -w)

# --- Install (also the layout of an AppImage's usr/) -------------------------
# The background translation needs, besides python3 and a C compiler on the system: m68krecomp, the
# script and the runtime headers that generated code includes.
install(TARGETS neogeo-launcher m68krecomp RUNTIME DESTINATION bin)
set(NGL_SHARE share/neogeo-launcher)
install(DIRECTORY third_party/shaders/ DESTINATION ${NGL_SHARE}/shaders)
install(FILES third_party/fonts/PressStart2P-Regular.ttf third_party/fonts/OFL.txt DESTINATION ${NGL_SHARE}/fonts)
install(PROGRAMS tools/recomp_ngcd.py tools/update_launcher.py DESTINATION ${NGL_SHARE}/tools)
install(FILES src/recomp_rt.h DESTINATION ${NGL_SHARE}/src)
install(DIRECTORY src/rt/ DESTINATION ${NGL_SHARE}/src/rt)
install(DIRECTORY third_party/neogeorecomp/include/ DESTINATION ${NGL_SHARE}/third_party/neogeorecomp/include)
if(EXISTS ${CMAKE_SOURCE_DIR}/build/deps/librashader/librashader.so)
  install(FILES build/deps/librashader/librashader.so DESTINATION lib/neogeo-launcher)
endif()

# --- KOF Studio: asset browser and editor on the same core (interpreter only, no translation) ------------
add_executable(kof-studio
  src/studio/app.cpp src/studio/gui.cpp src/studio/cli.c src/studio/core.c src/studio/assets.c
  src/studio/soundlab.c src/studio/mod.c src/studio/trace.c src/studio/kof98.c src/studio/arttemplate.c src/studio/portraits.c src/settings.cpp src/music.c src/hd.c
  src/bus68k.c src/hle_bios.c src/video.c src/disc.c src/cart.c src/cart_prot.c src/sound.cpp
  src/recomp_rt.c src/savestate.c src/platform.c third_party/neogeorecomp/src/cpu.c src/widescreen.c src/games/kof98.c src/games/kof94.c)
target_include_directories(kof-studio PRIVATE src src/studio src/rt third_party/dr_libs third_party/librashader
  ${CMAKE_SOURCE_DIR}/third_party/libchdr/deps/miniz-3.1.2 third_party/neogeorecomp/include ${SDL2_INCLUDE_DIRS}
  ${CMAKE_SOURCE_DIR}/third_party/chips/chips)
if(WIN32)
  target_link_libraries(kof-studio PRIVATE musashi ymfm chdr-static miniz imgui OpenGL::GL ${NGL_SDL2_IMPLIB} winmm comdlg32)
  target_link_options(kof-studio PRIVATE -static)    # console kept: command line actions print there
else()
  target_link_libraries(kof-studio PRIVATE musashi ymfm chdr-static miniz imgui OpenGL::GL ${CMAKE_DL_LIBS} ${SDL2_LIBRARIES} m)
endif()
target_compile_options(kof-studio PRIVATE -Wall -Wno-unused-function)
set_target_properties(kof-studio PROPERTIES ENABLE_EXPORTS ON)
