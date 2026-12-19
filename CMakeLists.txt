cmake_minimum_required(VERSION 3.21)

project(PBLE LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$")
    message(FATAL_ERROR "P.B.L.E. requires an x86-64 target.")
endif()

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(Qt6 6.10.2 EXACT REQUIRED COMPONENTS Widgets GuiPrivate Network)
find_path(Vulkan_INCLUDE_DIR NAMES vulkan/vulkan.h HINTS "$ENV{VULKAN_SDK}/include" REQUIRED)
find_program(PBLE_QSB NAMES qsb HINTS "$ENV{QT_HOST_PATH}" PATH_SUFFIXES bin lib/qt6/bin REQUIRED)

foreach(module IN ITEMS Core Gui Widgets Network)
    get_target_property(library_type Qt6::${module} TYPE)

    if(NOT library_type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "P.B.L.E. requires shared Qt libraries. Qt6::${module} is ${library_type}.")
    endif()
endforeach()

set(core_sources src/core/geometry.cpp src/core/document.cpp)
add_library(pble-core STATIC ${core_sources}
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
target_include_directories(pble-core PUBLIC src/core)

add_library(pble-assets STATIC src/assets/wad3.cpp src/assets/fgd.cpp src/assets/sprite.cpp)
target_include_directories(pble-assets PUBLIC src src/assets)
target_link_libraries(pble-assets PUBLIC pble-core)

add_library(pble-map-io STATIC
    src/io/terrain_groups.cpp
    src/io/map_text.cpp
    src/io/rmf.cpp
    src/io/editor_metadata.cpp
    src/io/map_document.cpp
    src/io/cordon.cpp
    src/io/dxf.cpp
    src/io/pointfile.cpp
    src/io/prefab.cpp
    src/io/recovery_payload.cpp
)
target_include_directories(pble-map-io PUBLIC src)
target_link_libraries(pble-map-io PUBLIC pble-core)

add_library(pble-shell STATIC
    src/platform/resource_file.cpp
    src/app/main_window.cpp
    src/app/application_identity.cpp
    src/app/build_options.cpp
    src/app/build_runner.cpp
    src/app/steam_game_launch.cpp
    src/app/compile_commands.cpp
    src/app/compile_terminal.cpp
    src/app/compile_staging.cpp
    src/app/map_files.cpp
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
    src/app/map_diagnostics.cpp
    src/app/geometry_commands.cpp
    src/app/construction_controls.cpp
    src/app/modeling.cpp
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
set_target_properties(pble-shell PROPERTIES AUTOMOC ON)
target_include_directories(pble-shell PUBLIC src src/app PRIVATE "${Vulkan_INCLUDE_DIR}")
target_link_libraries(pble-shell PUBLIC pble-core Qt6::Widgets
    PRIVATE pble-assets pble-map-io Qt6::GuiPrivate Qt6::Network)

if(WIN32)
    target_link_libraries(pble-shell PRIVATE windowsapp mfplat mfreadwrite mfuuid ole32)
    target_sources(pble-shell PRIVATE src/platform/windows_button_style.cpp src/platform/windows_face_cursor.cpp)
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
        target_sources(pble-shell PRIVATE "${header}" "${code}")
    endforeach()

    target_sources(pble-shell PRIVATE src/platform/wayland_pointer_lock.cpp)
    target_include_directories(pble-shell PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(pble-shell PRIVATE Qt6::WaylandClientPrivate Wayland::Client)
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
        COMMAND "${CMAKE_COMMAND}" -E env QT_QPA_PLATFORM=offscreen "${PBLE_QSB}" -o "${output}" "${input}"
        DEPENDS ${dependencies} VERBATIM)
    set_source_files_properties("${output}" PROPERTIES GENERATED TRUE QT_RESOURCE_ALIAS "${shader}.qsb")
    list(APPEND viewport_shaders "${output}")
endforeach()

qt_add_resources(pble-shell "viewport_shaders" PREFIX "/projectw/shaders" FILES ${viewport_shaders})

set(toolbar_icons
    edit-pivot.png run-map.png entity-preview.png show-sprites.png show-beams.png models-2d.png entity-motion.png
    connections.png transparent-tools.png brush-entity-opacity.png hint-skip.png trigger-brushes.png clip-brushes.png null-faces.png
    sky-preview.png animate-textures.png selection-outline.png
    cut.png copy.png paste.png undo.png redo.png hide.png handles.png auto-select.png
    texture-lock.png uv-lock.png snap-to-vertex.png world-align.png face-align.png
    transform.png align-left.png align-right.png align-top.png align-bottom.png
    flip-h.png flip-v.png rotate-ccw.png rotate-cw.png merge.png
    grid.png 3d-grid.png grid-smaller.png
    grid-larger.png save-views.png load-views.png cordon-toggle.png cordon-bounds.png
    selection.png magnify.png camera.png entity.png block.png face.png apply-texture.png
    decal.png clip.png vertex.png terrain.png
)
set(toolbar_icon_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/app/icons/toolbar")
list(TRANSFORM toolbar_icons PREPEND "${toolbar_icon_dir}/")
qt_add_resources(pble-shell "toolbar_icons" PREFIX "/toolbar" BASE "${toolbar_icon_dir}" FILES ${toolbar_icons})

qt_add_executable(pble WIN32 src/app/main.cpp)
target_link_libraries(pble PRIVATE pble-shell)

if(WIN32)
    target_sources(pble PRIVATE resources/windows/application.rc)
endif()

option(BUILD_TESTING "Build the local PBLE regression suite" OFF)

if(BUILD_TESTING)
    set(PBLE_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests" CACHE PATH "Directory containing the PBLE regression suite")

    if(NOT EXISTS "${PBLE_TEST_DIR}/tests.cmake")
        message(FATAL_ERROR "BUILD_TESTING requires the local regression suite. Set PBLE_TEST_DIR to its directory or configure with BUILD_TESTING=OFF.")
    endif()

    include(CTest)
    include("${PBLE_TEST_DIR}/tests.cmake")
endif()
