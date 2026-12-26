cmake_minimum_required(VERSION 3.22)
project(clipforge LANGUAGES C CXX)

# ---- Shared first-party libraries: git submodules under third_party/ (src_VkCanvasLbLaw, which itself bundles src_VulkanFontEngine).
# Without submodules (not initialised) the siblings ../src_VkCanvasLbLaw etc. are used. Override with -D...=path.
function(cf_default_dir var sub sibling)
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/third_party/${sub}/CMakeLists.txt")
        set(${var} "${CMAKE_CURRENT_LIST_DIR}/third_party/${sub}" PARENT_SCOPE)
    else()
        get_filename_component(_d "${CMAKE_CURRENT_LIST_DIR}/../${sibling}" ABSOLUTE)
        set(${var} "${_d}" PARENT_SCOPE)
    endif()
endfunction()
cf_default_dir(_cf_vkc  src_VkCanvasLbLaw   src_VkCanvasLbLaw)
# The font engine is bundled by the canvas (third_party/src_VkCanvasLbLaw/src_VulkanFontEngine): one copy, no duplicate submodule.
if(EXISTS "${_cf_vkc}/src_VulkanFontEngine/CMakeLists.txt")
    set(_cf_font "${_cf_vkc}/src_VulkanFontEngine")
else()
    get_filename_component(_cf_font "${CMAKE_CURRENT_LIST_DIR}/../src_VulkanFontEngine" ABSOLUTE)
endif()
cf_default_dir(_cf_vkcomp src_VkCompute      src_VkCompute)
set(VK_CANVAS_DIR   "${_cf_vkc}"    CACHE PATH "src_VkCanvasLbLaw checkout (submodule third_party/src_VkCanvasLbLaw)")
set(FONT_ENGINE_DIR "${_cf_font}"   CACHE PATH "src_VulkanFontEngine checkout (bundled by the canvas submodule)")
set(VKC_DIR         "${_cf_vkcomp}" CACHE PATH "src_VkCompute checkout (optional, not used by Clipforge itself)")
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
# Analysis math must not be "improved" by the compiler (same rule as the recorder).
add_compile_options(-ffp-contract=off -fno-math-errno -Wall)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(LIBZIP REQUIRED IMPORTED_TARGET libzip)
pkg_check_modules(SOXR REQUIRED IMPORTED_TARGET soxr)
find_package(nlohmann_json REQUIRED)
find_package(Threads REQUIRED)

# ---------- audio_recorder: the built-in engine's capture library ----------
# NOT a submodule (src_AudioRecorder already embeds audioengine; nesting it here would put an engine inside an engine).
# Found as the sibling checkout ../src_AudioRecorder (clone it with --recurse-submodules). Without it the build
# still works: only the built-in engine is missing, and the CLI says so.
set(CF_INSTALL_DATA_DIR "" CACHE PATH "Where installed profiles/templates live (compiled into the binaries); empty = source tree")
set(CLIPFORGE_RECORDER_DIR "" CACHE PATH "audio_recorder checkout (default: sibling ../src_AudioRecorder, cloned with --recurse-submodules)")
if(NOT CLIPFORGE_RECORDER_DIR)
    foreach(cand ${CMAKE_CURRENT_SOURCE_DIR}/../src_AudioRecorder)
        if(EXISTS ${cand}/CMakeLists.txt AND NOT CLIPFORGE_RECORDER_DIR)
            set(CLIPFORGE_RECORDER_DIR ${cand})
        endif()
    endforeach()
endif()
set(CF_HAVE_RECORDER OFF)
if(CLIPFORGE_RECORDER_DIR AND EXISTS ${CLIPFORGE_RECORDER_DIR}/CMakeLists.txt)
    set(RECORDER_BUILD_APP OFF CACHE BOOL "" FORCE)
    add_subdirectory(${CLIPFORGE_RECORDER_DIR} recorder_build EXCLUDE_FROM_ALL)
    if(TARGET recorder_core)
        set(CF_HAVE_RECORDER ON)
    endif()
endif()
message(STATUS "built-in engine (audio_recorder): ${CF_HAVE_RECORDER}")

# One libFLAC in the process: the recorder's bundled copy when it is present, else the system's.
if(CF_HAVE_RECORDER AND TARGET FLAC)
    add_library(cf_flac INTERFACE)
    target_link_libraries(cf_flac INTERFACE FLAC)
else()
    pkg_check_modules(FLAC REQUIRED IMPORTED_TARGET flac)
    add_library(cf_flac INTERFACE)
    target_link_libraries(cf_flac INTERFACE PkgConfig::FLAC)
endif()

# ---------- core: pure C++, no UI, no capture hardware ----------
add_library(cf_engine STATIC engine/engine.cc engine/process_engine.cc engine/registry_config.cc core/recording.cc core/align_take.cc core/manifest.cc watch/watcher.cc)
if(CF_HAVE_RECORDER)
    target_sources(cf_engine PRIVATE engine/recorder_engine.cc)
    target_link_libraries(cf_engine PUBLIC recorder_core)
    target_compile_definitions(cf_engine PUBLIC CF_HAVE_RECORDER=1)
endif()
target_include_directories(cf_engine PUBLIC engine watch)
target_link_libraries(cf_engine PUBLIC cf_core)

add_library(cf_core STATIC
    core/align.cc
    core/sha256.cc core/pcm.cc core/analysis.cc core/naming.cc
    core/validation.cc core/spec.cc core/template.cc core/library.cc store/store.cc)
target_include_directories(cf_core PUBLIC core store)
target_link_libraries(cf_core PUBLIC cf_flac PkgConfig::SOXR PkgConfig::SQLITE PkgConfig::LIBZIP
    nlohmann_json::nlohmann_json Threads::Threads)

# The command line, the stub engine and the analyzer tool live in the sibling repository test_Clipforge.

# ---------- the application model (no Vulkan; the GUI is a thin view over it) ----------
add_library(cf_app STATIC gui/app_model.cc)
target_include_directories(cf_app PUBLIC gui)
target_link_libraries(cf_app PUBLIC cf_engine)

# Linux (Wayland) glue of the canvas engine: copy of test_VkCanvasLbLaw/glue/linux (recipe in doc_VkCanvasLbLaw). A future
# src_linux_Clipforge keeps its own copy and sets CF_LINUX_GLUE_DIR; until then the working copy is used.
get_filename_component(_cf_glue "${CMAKE_CURRENT_LIST_DIR}/../test_VkCanvasLbLaw/glue/linux" ABSOLUTE)
set(CF_LINUX_GLUE_DIR "${_cf_glue}" CACHE PATH "Wayland glue of the canvas engine (glue/linux)")

# ---------- the GUI: Vulkan + Wayland through the framework audio_recorder carries ----------
option(CLIPFORGE_BUILD_GUI "Build the Vulkan GUI" ON)
if(CLIPFORGE_BUILD_GUI AND CF_HAVE_RECORDER AND EXISTS ${VK_CANVAS_DIR}/app_shell/CMakeLists.txt
   AND EXISTS ${FONT_ENGINE_DIR}/CMakeLists.txt AND EXISTS ${CF_LINUX_GLUE_DIR}/CMakeLists.txt)
    # app_shell is part of the canvas repo (src_VkCanvasLbLaw/app_shell); both it and the font engine are the SHARED
    # checkouts next to the apps (VK_CANVAS_DIR / FONT_ENGINE_DIR, defined at the top of this file).
    set(APP_SHELL_DIR ${VK_CANVAS_DIR}/app_shell)
    set(VCE_WITH_TEXT ON CACHE BOOL "" FORCE)
    add_subdirectory(${VK_CANVAS_DIR} vk_canvas_build)
    set(APP_SHELL_APP_NAME     "clipforge"  CACHE STRING "" FORCE)
    set(APP_SHELL_WIN_CLASS    "ClipforgeMain" CACHE STRING "" FORCE)
    set(APP_SHELL_WINDOW_TITLE "Clipforge"  CACHE STRING "" FORCE)
    set(APP_SHELL_APP_ID       "clipforge"  CACHE STRING "" FORCE)
    add_subdirectory(${APP_SHELL_DIR} app_shell_build)
    # Wayland glue (window, input, app_shell host) is not in the canvas repo any more: working copy in CF_LINUX_GLUE_DIR.
    add_subdirectory(${CF_LINUX_GLUE_DIR} vk_canvas_linux_build)

    include(${RECORDER_SLANGC_CMAKE})
    recorder_resolve_slangc()
    include(${VK_CANVAS_DIR}/cmake/VceShaders.cmake)
    set(SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/assets/shaders)
    # Canvas shaders (incl. composite/tiling/coverage) belong to vk_canvas; only the text shaders stay in the font engine.
    vce_compile_slang(cf_shaders_font ${SHADER_DIR} ${FONT_ENGINE_DIR}/shaders_src text_vert text_frag glyph_area glyph_resolve)
    vce_compile_slang_stage(cf_shaders_compute ${SHADER_DIR} ${VK_CANVAS_DIR}/shaders_src compute tiling coverage)
    vce_compile_slang(cf_shaders_canvas ${SHADER_DIR} ${VK_CANVAS_DIR}/shaders_src composite_vert composite_frag overlay_vert overlay_frag image_vert image_frag shape_vert shape_frag)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/generated)
    configure_file(${RECORDER_MIN_TEXT_SIZE_HEADER} ${CMAKE_CURRENT_BINARY_DIR}/generated/ui_min_text_size.gen.h COPYONLY)

    add_executable(clipforge_gui gui/clipforge_view.cc gui/main.cc)
    set_target_properties(clipforge_gui PROPERTIES OUTPUT_NAME clipforge-gui)
    target_include_directories(clipforge_gui PRIVATE gui ${CMAKE_CURRENT_BINARY_DIR}/generated)
    target_compile_definitions(clipforge_gui PRIVATE CF_DATA_DIR="${CF_INSTALL_DATA_DIR}")
    target_link_libraries(clipforge_gui PRIVATE cf_app app_shell app_shell_wayland vk_canvas_engine vk_canvas_text vk_canvas_wayland Threads::Threads)
    add_dependencies(clipforge_gui cf_shaders_font cf_shaders_compute cf_shaders_canvas)
    add_custom_command(TARGET clipforge_gui POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:clipforge_gui>/assets/fonts
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RECORDER_FONT_FILE} $<TARGET_FILE_DIR:clipforge_gui>/assets/fonts/cmu.ttf)
endif()

# ---------- install: data (profiles, templates) beside the binaries; CLIPFORGE_DATA / CF_DATA_DIR points at it ----------
install(TARGETS cf_core cf_engine ARCHIVE DESTINATION lib)   # the command line and tools install from test_Clipforge
