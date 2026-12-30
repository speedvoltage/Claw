cmake_minimum_required(VERSION 3.21)

project(Claw VERSION 1.0.1 LANGUAGES CXX)
set(CLAW_PRERELEASE "beta-1")

option(CLAW_PACKAGE "Validate the license for distribution" OFF)
if(CLAW_PACKAGE)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" license_text)
    string(REPLACE "\r\n" "\n" license_text "${license_text}")
    string(SHA256 license_hash "${license_text}")
    if(NOT license_hash STREQUAL "ef8b45b20c6c71ee504e1897330251afd6d89182ca5189724afa99e0d595a510")
        message(FATAL_ERROR "LICENSE must contain the approved MIT license for Claw.")
    endif()
endif()

add_custom_target(claw-build-info
    COMMAND "${CMAKE_COMMAND}" "-DVERSION=${PROJECT_VERSION}" "-DPRERELEASE=${CLAW_PRERELEASE}" "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/src/app/build_info.cmake"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/claw_build.h" "${CMAKE_CURRENT_BINARY_DIR}/claw_build.txt"
    VERBATIM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
    message(FATAL_ERROR "Claw requires an x86-64 target.")
endif()

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8 $<$<CONFIG:Release>:/Zi>)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(Qt6 6.10.2 EXACT REQUIRED COMPONENTS Widgets GuiPrivate Network NetworkPrivate)
find_path(Vulkan_INCLUDE_DIR NAMES vulkan/vulkan.h HINTS "$ENV{VULKAN_SDK}/include" REQUIRED)
# Keep existing build directories usable when qsb is outside PATH.
if(DEFINED PBLE_QSB AND NOT DEFINED CLAW_QSB)
    set(CLAW_QSB "${PBLE_QSB}" CACHE FILEPATH "Qt shader baker")
endif()
find_program(CLAW_QSB NAMES qsb HINTS "$ENV{QT_HOST_PATH}" PATH_SUFFIXES bin lib/qt6/bin REQUIRED)

foreach(module IN ITEMS Core Gui Widgets Network)
    get_target_property(library_type Qt6::${module} TYPE)

    if(NOT library_type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "Claw requires shared Qt libraries. Qt6::${module} is ${library_type}.")
    endif()
endforeach()

set(core_sources src/core/geometry.cpp src/core/document.cpp)
add_library(claw-core STATIC ${core_sources}
    src/core/face_texture.cpp
    src/core/entity_editing.cpp
    src/core/entity_links.cpp
    src/core/brush_cuts.cpp
    src/core/brush_carve.cpp
    src/core/brush_geometry_edit.cpp
    src/core/terrain.cpp
    src/core/terrain_surface.cpp
    src/core/brush_vertices.cpp
    src/core/map_organization.cpp
    src/core/map_path_camera.cpp
    src/core/construction_primitives.cpp
    src/core/face_construction.cpp
    src/core/primitives.cpp
)
target_include_directories(claw-core PUBLIC src/core)

add_library(claw-assets STATIC src/assets/wad3.cpp src/assets/fgd.cpp src/assets/sprite.cpp)
target_include_directories(claw-assets PUBLIC src src/assets)
target_link_libraries(claw-assets PUBLIC claw-core)

add_library(claw-map-io STATIC
    src/io/terrain_groups.cpp
    src/io/map_text.cpp
    src/io/map_import.cpp
    src/io/jmf.cpp
    src/io/jmf_write.cpp
    src/io/smf.cpp
    src/io/rmf.cpp
    src/io/editor_metadata.cpp
    src/io/map_document.cpp
    src/io/cordon.cpp
    src/io/dxf.cpp
    src/io/pointfile.cpp
    src/io/prefab.cpp
    src/io/recovery_payload.cpp
)
target_include_directories(claw-map-io PUBLIC src)
target_link_libraries(claw-map-io PUBLIC claw-core)

add_library(claw-shell STATIC
    src/platform/resource_file.cpp
    src/app/main_window.cpp
    src/app/application_identity.cpp
    src/app/editor_settings.cpp
    src/app/settings_storage.cpp
    src/app/settings_json.cpp
    src/app/settings_transfer.cpp
    src/app/settings_profile_transfer.cpp
    src/app/settings_dialog.cpp
    src/app/legacy_settings.cpp
    src/app/build_options.cpp
    src/app/build_runner.cpp
    src/app/steam_game_launch.cpp
    src/app/compile_commands.cpp
    src/app/background_image.cpp
    src/app/compiler_overlay.cpp
    src/app/compile_terminal.cpp
    src/app/compile_staging.cpp
    src/app/map_files.cpp
    src/app/obj_export.cpp
    src/app/editor_layout.cpp
    src/app/sidebar_layout.cpp
    src/app/editor_options.cpp
    src/app/keyboard_shortcuts.cpp
    src/app/keyboard_shortcuts.h
    src/app/diagnostic_commands.cpp
    src/app/decal_view.cpp
    src/app/entity_commands.cpp
    src/app/entity_helpers.cpp
    src/app/entity_motion.cpp
    src/app/asset_browser.cpp
    src/app/pack_directory.cpp
    src/app/asset_gallery.cpp
    src/app/asset_preview.cpp
    src/app/asset_thumbnail.cpp
    src/app/sound_browser.cpp
    src/app/entity_class_search.cpp
    src/app/entity_properties.cpp
    src/app/entity_colors.cpp
    src/app/face_commands.cpp
    src/app/face_inspector.cpp
    src/app/game_profiles.cpp
    src/app/source_archive.cpp
    src/app/brush_repair.cpp
    src/app/map_diagnostics.cpp
    src/app/geometry_commands.cpp
    src/app/text_primitive.cpp
    src/app/construction_controls.cpp
    src/app/geometry_tools.cpp
    src/app/workplane.cpp
    src/app/object_placement.cpp
    src/app/map_window.cpp
    src/app/map_views.cpp
    src/app/object_chooser.cpp
    src/app/terrain_edit.cpp
    src/app/terrain_controls.cpp
    src/app/terrain_sewing.cpp
    src/app/terrain_manual_sew.cpp
    src/app/terrain_interaction.cpp
    src/app/brush_editing.cpp
    src/app/brush_clipboard.cpp
    src/app/editing_commands.cpp
    src/app/edit_handles.cpp
    src/app/organization_commands.cpp
    src/app/auto_visgroups.cpp
    src/app/profile_commands.cpp
    src/app/stock_entity_visuals.cpp
    src/app/skybox_preview.cpp
    src/app/studio_preview.cpp
    src/app/script_preview.cpp
    src/app/recovery_commands.cpp
    src/app/recovery_store.cpp
    src/app/prefab_commands.cpp
    src/app/texture_catalog.cpp
    src/app/texture_commands.cpp
    src/app/texture_recovery.cpp
    src/app/texture_library.cpp
    src/app/path_editing.cpp
    src/app/path_commands.cpp
    src/app/train_playback.cpp
    src/app/tracking_commands.cpp
    src/app/view_state.cpp
    src/app/visgroup_dialog.cpp
    src/render/brush_viewport.cpp
    src/render/material_preview.cpp
    src/render/lighting_materials.cpp
    src/render/lighting_preview.cpp
    src/render/patch_radiosity.cpp
    src/render/bsp_lighting.cpp
    src/render/live_light_compiler.cpp
    src/render/selection_outline.cpp
    src/render/vulkan_setup.cpp
)
set_target_properties(claw-shell PROPERTIES AUTOMOC ON)
add_dependencies(claw-shell claw-build-info)
set_property(SOURCE src/app/main_window.cpp src/app/application_identity.cpp src/platform/windows_diagnostics.cpp
    APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}")
target_include_directories(claw-shell PUBLIC src src/app PRIVATE "${Vulkan_INCLUDE_DIR}")
target_link_libraries(claw-shell PUBLIC claw-core Qt6::Widgets
    PRIVATE claw-assets claw-map-io Qt6::GuiPrivate Qt6::Network Qt6::NetworkPrivate)

target_sources(claw-shell PRIVATE src/app/diagnostics.cpp)
if(WIN32)
    set_property(SOURCE src/platform/windows_diagnostics.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        CLAW_CONFIGURATION="$<CONFIG>")
    target_sources(claw-shell PRIVATE src/platform/windows_diagnostics.cpp)
    add_executable(claw-reporter src/platform/windows_reporter.cpp src/platform/windows_dump.cpp)
    set_target_properties(claw-reporter PROPERTIES OUTPUT_NAME ClawReporter
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_link_libraries(claw-reporter PRIVATE dbghelp psapi comctl32 ole32 shell32 advapi32 user32)

    target_link_libraries(claw-shell PRIVATE windowsapp mfplat mfreadwrite mfuuid ole32)
    target_sources(claw-shell PRIVATE src/platform/windows_button_style.cpp src/platform/windows_face_cursor.cpp)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    enable_language(C)
    find_package(Qt6 6.10.2 EXACT REQUIRED COMPONENTS WaylandClientPrivate)
    find_path(WAYLAND_PROTOCOLS_DIR unstable/relative-pointer/relative-pointer-unstable-v1.xml
        PATH_SUFFIXES share/wayland-protocols REQUIRED)

    foreach(protocol IN ITEMS pointer-constraints relative-pointer)
        set(xml "${WAYLAND_PROTOCOLS_DIR}/unstable/${protocol}/${protocol}-unstable-v1.xml")
        set(header "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-client.h")
        set(code "${CMAKE_CURRENT_BINARY_DIR}/${protocol}-protocol.c")
        add_custom_command(OUTPUT "${header}" "${code}"
            COMMAND Wayland::Scanner client-header "${xml}" "${header}"
            COMMAND Wayland::Scanner private-code "${xml}" "${code}"
            DEPENDS "${xml}" Wayland::Scanner VERBATIM)
        target_sources(claw-shell PRIVATE "${header}" "${code}")
    endforeach()

    target_sources(claw-shell PRIVATE src/platform/wayland_pointer_lock.cpp)
    target_include_directories(claw-shell PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(claw-shell PRIVATE Qt6::WaylandClientPrivate Wayland::Client)
endif()

set(viewport_shaders)

foreach(shader IN ITEMS surface.vert surface.frag overlay.vert overlay.frag grid.vert grid.frag sprite.vert sprite.frag
                        workplane.vert workplane.frag brushmask.frag pointmask.frag outline.vert outline.frag)
    set(input "${CMAKE_CURRENT_SOURCE_DIR}/resources/shaders/${shader}")
    set(output "${CMAKE_CURRENT_BINARY_DIR}/${shader}.qsb")
    set(dependencies "${input}")

    if(shader STREQUAL "surface.frag" OR shader STREQUAL "sprite.frag")
        list(APPEND dependencies "${CMAKE_CURRENT_SOURCE_DIR}/resources/shaders/selection.glsl")
    endif()

    add_custom_command(OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E env QT_QPA_PLATFORM=offscreen "${CLAW_QSB}" -o "${output}" "${input}"
        DEPENDS ${dependencies} VERBATIM)
    set_source_files_properties("${output}" PROPERTIES GENERATED TRUE QT_RESOURCE_ALIAS "${shader}.qsb")
    list(APPEND viewport_shaders "${output}")
endforeach()

qt_add_resources(claw-shell "viewport_shaders" PREFIX "/claw/shaders" FILES ${viewport_shaders})

set(toolbar_icons
    edit-pivot.png run-map.png entity-preview.png show-sprites.png show-beams.png models-2d.png entity-motion.png
    connections.png multi-manager.png transparent-tools.png brush-entity-opacity.png hint-skip.png trigger-brushes.png clip-brushes.png null-faces.png
    sky-preview.png animate-textures.png selection-outline.png
    cut.png copy.png paste.png undo.png redo.png hide.png handles.png auto-select.png
    texture-lock.png uv-lock.png snap-to-vertex.png world-align.png face-align.png
    gizmo.png show-handles.png local-axes.png snap-to-grid.png snap-to-edge.png select-through.png
    transform.png align-left.png align-right.png align-top.png align-bottom.png
    flip-h.png flip-v.png rotate-ccw.png rotate-cw.png merge.png
    grid.png 3d-grid.png grid-smaller.png
    grid-larger.png save-views.png load-views.png cordon-toggle.png cordon-bounds.png
    selection.png magnify.png camera.png entity.png block.png face.png apply-texture.png
    decal.png clip.png vertex.png terrain.png
)
set(toolbar_icon_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/app/icons/toolbar")
list(TRANSFORM toolbar_icons PREPEND "${toolbar_icon_dir}/")
qt_add_resources(claw-shell "toolbar_icons" PREFIX "/toolbar" BASE "${toolbar_icon_dir}" FILES ${toolbar_icons})
qt_add_resources(claw-shell "about_claw" PREFIX "/claw" BASE "resources" FILES resources/about.png resources/sprites.pak)

qt_add_resources(claw-shell "claw_license" PREFIX "/claw" FILES LICENSE)

qt_add_executable(claw WIN32 src/app/main.cpp)
if(MSVC)
    foreach(target IN ITEMS claw claw-reporter)
        target_link_options(${target} PRIVATE "$<$<CONFIG:Release>:/DEBUG:FULL;/OPT:REF;/OPT:ICF;/INCREMENTAL:NO;/PDBALTPATH:%_PDB%>")
    endforeach()
endif()
target_link_libraries(claw PRIVATE claw-shell)

if(CMAKE_GENERATOR MATCHES "^Visual Studio")
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT claw)
    set_target_properties(claw PROPERTIES
        VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:claw>"
        VS_DEBUGGER_ENVIRONMENT "PATH=$<TARGET_FILE_DIR:Qt6::Core>;%PATH%")

    # Peter: I list headers on the startup project so Solution Explorer can show
    # the whole tree without changing which headers Qt processes in claw-shell.
    file(GLOB_RECURSE solution_headers CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h")
    target_sources(claw PRIVATE ${solution_headers})
    source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/src" PREFIX "Header Files" FILES ${solution_headers})
endif()

if(WIN32)
    add_dependencies(claw claw-reporter)
    set_target_properties(claw PROPERTIES OUTPUT_NAME Claw)
    add_dependencies(claw-reporter claw-build-info)
    target_compile_definitions(claw-reporter PRIVATE $<$<COMPILE_LANGUAGE:RC>:CLAW_REPORTER>)
    foreach(target IN ITEMS claw claw-reporter)
        target_sources(${target} PRIVATE resources/windows/application.rc)
    endforeach()
    set_property(SOURCE resources/windows/application.rc APPEND PROPERTY INCLUDE_DIRECTORIES
        "${CMAKE_CURRENT_SOURCE_DIR}/resources" "${CMAKE_CURRENT_BINARY_DIR}")
    set_property(SOURCE resources/windows/application.rc APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/claw.ico" "${CMAKE_CURRENT_BINARY_DIR}/claw_build.h")
else()
    qt_add_resources(claw "application_icon" PREFIX "/claw" BASE "resources" FILES resources/claw.ico)
endif()

option(BUILD_TESTING "Build the local Claw regression suite" OFF)

if(BUILD_TESTING)
    if(DEFINED PBLE_TEST_DIR AND NOT DEFINED CLAW_TEST_DIR)
        set(CLAW_TEST_DIR "${PBLE_TEST_DIR}" CACHE PATH "Directory containing the Claw regression suite")
    endif()
    set(CLAW_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests" CACHE PATH "Directory containing the Claw regression suite")

    if(NOT EXISTS "${CLAW_TEST_DIR}/tests.cmake")
        message(FATAL_ERROR "BUILD_TESTING requires the local regression suite. Set CLAW_TEST_DIR to its directory or configure with BUILD_TESTING=OFF.")
    endif()

    include(CTest)
    include("${CLAW_TEST_DIR}/tests.cmake")
endif()
