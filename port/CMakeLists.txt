cmake_minimum_required(VERSION 3.24)

project(orphen_native_port LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ORPHEN_PORT_FETCH_SDL2 "Download SDL2 with CMake FetchContent when SDL2 is not installed" ON)

find_package(OpenGL REQUIRED)

find_package(SDL2 CONFIG QUIET)
if(NOT TARGET SDL2::SDL2)
    find_package(SDL2 QUIET)
endif()

if(NOT TARGET SDL2::SDL2 AND NOT TARGET SDL2 AND NOT SDL2_FOUND AND ORPHEN_PORT_FETCH_SDL2)
    include(FetchContent)

    set(SDL_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    set(SDL2_DISABLE_INSTALL ON CACHE BOOL "" FORCE)

    FetchContent_Declare(
        SDL2
        URL https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(SDL2)
endif()

# FFmpeg's libavcodec, for the MV3 movies' MPEG-2 video. It stands in for the
# PS2's IPU and Sony's libmpeg, so nothing about it is ported -- see
# src/harness/mpeg2_video_decoder.h. Optional: without it the port still builds
# and FUN_002F1808 logs each movie instead of playing it.
#
# On Windows the default is BtbN's prebuilt LGPL shared build. The URL tracks
# the 8.1 branch, whose ABI is fixed, so a refreshed zip still links. Point
# ORPHEN_PORT_FFMPEG_ROOT at any tree with include/, lib/ and bin/ to use a
# local copy instead.
option(ORPHEN_PORT_FETCH_FFMPEG "Download a prebuilt LGPL FFmpeg for movie playback (Windows)" ON)
set(ORPHEN_PORT_FFMPEG_ROOT "" CACHE PATH "An FFmpeg dev tree (include/, lib/, bin/) to use instead of downloading one")
set(ORPHEN_PORT_FFMPEG_URL
    "https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-n8.1-latest-win64-lgpl-shared-8.1.zip"
    CACHE STRING "Where ORPHEN_PORT_FETCH_FFMPEG downloads FFmpeg from")

set(ORPHEN_FFMPEG_DIR "${ORPHEN_PORT_FFMPEG_ROOT}")
if(NOT ORPHEN_FFMPEG_DIR AND WIN32 AND ORPHEN_PORT_FETCH_FFMPEG)
    include(FetchContent)
    FetchContent_Declare(
        ffmpeg_prebuilt
        URL "${ORPHEN_PORT_FFMPEG_URL}"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    # The zip has no CMakeLists.txt, so this only downloads and unpacks it.
    FetchContent_MakeAvailable(ffmpeg_prebuilt)
    set(ORPHEN_FFMPEG_DIR "${ffmpeg_prebuilt_SOURCE_DIR}")
endif()

set(ORPHEN_HAVE_FFMPEG OFF)
if(ORPHEN_FFMPEG_DIR)
    find_path(ORPHEN_AVCODEC_INCLUDE_DIR libavcodec/avcodec.h
        PATHS "${ORPHEN_FFMPEG_DIR}/include" NO_DEFAULT_PATH)
    find_library(ORPHEN_AVCODEC_LIBRARY avcodec
        PATHS "${ORPHEN_FFMPEG_DIR}/lib" NO_DEFAULT_PATH)
    find_library(ORPHEN_AVUTIL_LIBRARY avutil
        PATHS "${ORPHEN_FFMPEG_DIR}/lib" NO_DEFAULT_PATH)
    if(ORPHEN_AVCODEC_INCLUDE_DIR AND ORPHEN_AVCODEC_LIBRARY AND ORPHEN_AVUTIL_LIBRARY)
        set(ORPHEN_HAVE_FFMPEG ON)
        # avcodec imports swresample as well, so all three have to sit beside
        # the exe or it will not start at all.
        file(GLOB ORPHEN_FFMPEG_DLLS
            "${ORPHEN_FFMPEG_DIR}/bin/avcodec-*.dll"
            "${ORPHEN_FFMPEG_DIR}/bin/avutil-*.dll"
            "${ORPHEN_FFMPEG_DIR}/bin/swresample-*.dll")
    endif()
else()
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(ORPHEN_FFMPEG_PC IMPORTED_TARGET libavcodec libavutil)
        if(ORPHEN_FFMPEG_PC_FOUND)
            set(ORPHEN_HAVE_FFMPEG ON)
        endif()
    endif()
endif()

if(ORPHEN_HAVE_FFMPEG)
    message(STATUS "orphen_port: movie playback enabled (FFmpeg libavcodec)")
else()
    message(STATUS "orphen_port: FFmpeg not found; movies will be logged, not played")
endif()

add_executable(orphen_port)

target_sources(orphen_port
    PRIVATE
        src/main.cpp
    src/harness/audio_device.cpp
    src/harness/audio_device.h
    src/harness/movie_player.cpp
    src/harness/movie_player.h
    src/harness/mpeg2_video_decoder.cpp
    src/harness/mpeg2_video_decoder.h
        src/ported/movie/mv3_stream.cpp
        src/ported/movie/mv3_stream.h
        src/ported/movie/original_movie_session.h
        src/runtime/movie_host.h
    src/harness/battle_scenario.cpp
    src/harness/battle_scenario.h
    src/harness/control_script.cpp
    src/harness/control_script.h
    src/harness/story_map.cpp
    src/harness/story_map.h
    src/harness/story_routes.cpp
    src/harness/story_routes.h
    src/harness/control_server.cpp
    src/harness/control_server.h
    src/harness/debug_text.cpp
    src/harness/debug_text.h
    src/harness/entity_probe.cpp
    src/harness/entity_probe.h
    src/harness/entity_tree.cpp
    src/harness/entity_tree.h
    src/harness/fly_camera.cpp
    src/harness/fly_camera.h
    src/harness/harness_menu.cpp
    src/harness/harness_menu.h
    src/harness/harness_panel.cpp
    src/harness/harness_panel.h
    src/harness/tool_panel.cpp
    src/harness/tool_panel.h
    src/harness/map_pick.cpp
    src/harness/map_pick.h
    src/harness/map_viewer.cpp
    src/harness/map_viewer.h
    src/harness/map_viewer_gallery.cpp
    src/harness/object_gallery_view.h
    src/harness/disc_resource_loader.cpp
    src/harness/disc_resource_loader.h
    src/harness/scene_resource_provider.cpp
    src/harness/scene_resource_provider.h
    src/harness/scene_resource_tree.cpp
    src/harness/scene_resource_tree.h
        src/harness/flat_bin_archive.cpp
        src/harness/flat_bin_archive.h
        src/ported/battle/battle_party.cpp
        src/ported/battle/battle_camera.cpp
        src/ported/battle/battle_encounter.cpp
        src/ported/battle/battle_command_input.cpp
        src/ported/battle/battle_character_update.cpp
        src/ported/battle/battle_target_display.cpp
    src/ported/battle/battle_target_markers.cpp
        src/ported/battle/battle_target_display.h
        src/ported/render/original_hud_quads.h
        src/ported/entity/map_prop_descriptor_table.cpp
        src/ported/entity/map_prop_descriptor_table.h
        src/ported/debug/original_debug_text.cpp
        src/ported/debug/original_debug_text.h
        src/ported/debug/original_position_display.cpp
        src/ported/debug/original_position_display.h
        src/ported/debug/original_player_param_menu.cpp
        src/ported/debug/original_player_param_menu.h
        src/ported/player/original_chest_cutscene.cpp
        src/ported/player/original_chest_cutscene.h
        src/ported/player/original_item_window.cpp
        src/ported/player/original_item_window.h
        src/ported/scene/area_map.cpp
        src/ported/scene/area_map.h
        src/ported/scene/equip_screen.cpp
        src/ported/scene/equip_screen.h
        src/ported/scene/field_menu.cpp
        src/ported/scene/battle_pause.cpp
        src/ported/scene/save_prompt.cpp
        src/ported/scene/field_menu.h
        src/ported/scene/island_map.cpp
        src/ported/scene/island_map.h
        src/ported/scene/title_screen.h
        src/ported/resource/character_stats.cpp
        src/ported/resource/hit_parameter_table.cpp
        src/ported/resource/hit_parameter_table.h
        src/ported/resource/item_database.cpp
        src/ported/resource/item_database.h
        src/ported/sound/original_sequence_player.cpp
        src/ported/sound/original_sequence_player.h
        src/ported/sound/original_sound_bank.cpp
        src/ported/sound/original_sound_bank.h
        src/ported/sound/original_sound_engine.cpp
        src/ported/sound/original_sound_engine.h
        src/ported/sound/original_voice_index.cpp
        src/ported/sound/original_voice_index.h
        src/ported/sound/spu2_reverb.cpp
        src/ported/sound/spu2_reverb.h
        src/ported/sound/spu2_reverb_presets.h
        src/ported/text/original_dialogue_text.cpp
        src/ported/text/original_dialogue_stream.cpp
        src/ported/text/original_dialogue_window.cpp
        src/ported/text/original_dialogue_text.h
        src/ported/text/original_dialogue_stream.h
        src/ported/text/original_dialogue_window.h
        src/ported/render/original_screen_fade.cpp
        src/ported/render/original_screen_fade.h
        src/ported/render/original_letterbox.cpp
        src/ported/render/original_letterbox.h
        src/ported/render/original_fade_track.cpp
        src/ported/render/original_fade_track.h
        src/ported/render/original_depth_blur.cpp
        src/ported/render/original_depth_blur.h
        src/ported/render/original_frame_feedback.cpp
        src/ported/render/original_lens_flare.cpp
        src/ported/render/original_lens_flare.h
        src/ported/render/original_frame_feedback.h
        src/ported/render/original_screen_layers.cpp
        src/ported/render/original_screen_layers.h
        src/ported/render/original_light_table.cpp
        src/ported/render/original_light_table.h
        src/ported/render/original_sprite_pass.cpp
        src/ported/render/original_sprite_pass.h
        src/ported/render/original_shadow.cpp
        src/ported/render/original_shadow.h
        src/ported/render/original_weapon_trail.cpp
        src/ported/render/original_weapon_trail.h
        src/platform/gl_extensions.cpp
        src/platform/gl_extensions.h
        src/platform/sdl_gl_window.cpp
        src/platform/sdl_gl_window.h
    src/ported/resource/mcb_table_loader.cpp
    src/ported/resource/mcb_table_loader.h
    src/ported/resource/mcb_scene_bundle_loader.cpp
    src/ported/resource/mcb_scene_bundle_loader.h
    src/ported/resource/mcb_bundle_record_lookup.cpp
    src/ported/resource/mcb_bundle_record_lookup.h
    src/ported/resource/headerless_lz_decoder.cpp
    src/ported/resource/headerless_lz_decoder.h
    src/ported/resource/bmpa_texture_decoder.cpp
    src/ported/resource/bmpa_texture_decoder.h
    src/ported/resource/mcb_runtime.cpp
    src/ported/resource/mcb_runtime.h
    src/ported/resource/elf_data_reader.cpp
    src/ported/resource/elf_data_reader.h
    src/ported/entity/entity_descriptor_table.cpp
    src/ported/entity/entity_descriptor_table.h
    src/ported/entity/entity_pool.cpp
    src/ported/entity/original_particles.cpp
    src/ported/entity/original_particles.h
    src/ported/entity/original_hit_test.cpp
    src/ported/entity/original_party_weapons.cpp
    src/ported/entity/original_hit_test.h
    src/ported/entity/original_hit_sparks.cpp
    src/ported/entity/original_hit_sparks.h
    src/ported/entity/entity_pool.h
    src/ported/entity/original_element_object.cpp
    src/ported/entity/original_element_object.h
    src/ported/entity/original_entity.h
    src/ported/entity/actor_dispatch_table.cpp
    src/ported/entity/actor_dispatch_table.h
    src/ported/entity/actor_frame_update.cpp
    src/ported/entity/entity_collision.cpp
    src/ported/entity/follower_navmesh.cpp
    src/ported/entity/original_climb_graph.cpp
    src/ported/player/original_player_climb.cpp
    src/ported/player/original_player_push.cpp
    src/ported/player/original_player_slide.cpp
    src/ported/entity/original_battle_enemy.cpp
    src/ported/entity/original_tentacle_monster.cpp
    src/ported/entity/original_field_walker.cpp
    src/ported/entity/original_sand_worm.cpp
    src/ported/entity/original_mimic.cpp
    src/ported/entity/original_ice_cross.cpp
    src/ported/entity/original_grabber.cpp
    src/ported/entity/original_burrower.cpp
    src/ported/entity/original_flock_enemies.cpp
    src/ported/entity/original_bug_swarm.cpp
    src/ported/entity/original_charger.cpp
    src/ported/entity/original_leaper.cpp
    src/ported/entity/original_boneman.cpp
    src/ported/entity/original_leki.cpp
    src/ported/entity/original_summon_stage.cpp
    src/ported/entity/original_boss_camera.cpp
    src/ported/entity/original_crab_boss.cpp
    src/ported/entity/original_mast_boss.cpp
    src/ported/entity/original_mast_boss.h
    src/ported/entity/original_mast_camera.cpp
    src/ported/entity/original_mast_camera.h
    src/ported/entity/original_white_out.cpp
    src/ported/entity/original_white_out.h
    src/ported/entity/original_corridor_boss.cpp
    src/ported/entity/original_corridor_boss.h
    src/ported/entity/original_corridor_camera.cpp
    src/ported/entity/original_corridor_camera.h
    src/ported/entity/original_quaris_aura.cpp
    src/ported/entity/original_quaris_aura.h
    src/ported/entity/original_quaris_boss.cpp
    src/ported/entity/original_quaris_boss.h
    src/ported/entity/original_quaris_camera.cpp
    src/ported/entity/original_quaris_camera.h
    src/ported/entity/original_swarm_crab.cpp
    src/ported/entity/original_bubble_effect.cpp
    src/ported/entity/original_dust_pool.cpp
    src/ported/entity/original_smoke_cloud.cpp
    src/ported/entity/original_spray_particles.cpp
    src/ported/entity/original_fountain_particles.cpp
    src/ported/entity/original_haze_particles.cpp
    src/ported/entity/original_plume_pool.cpp
    src/ported/entity/original_rain_pool.cpp
    src/ported/entity/original_snow_pool.cpp
    src/ported/entity/original_gather_particles.cpp
    src/ported/entity/original_water_splash.cpp
    src/ported/entity/original_enemy_attack.cpp
    src/ported/entity/original_battle_logo.cpp
    src/ported/entity/original_battle_logo.h
    src/ported/entity/original_breakable_prop.cpp
    src/ported/entity/original_breakable_prop.h
    src/ported/entity/original_ice_spikes.cpp
    src/ported/entity/original_ice_spikes.h
    src/ported/entity/original_crusher.cpp
    src/ported/entity/original_crusher.h
    src/ported/entity/original_dart.cpp
    src/ported/entity/original_dart.h
    src/ported/entity/original_pendulum.cpp
    src/ported/entity/original_pendulum.h
    src/ported/entity/original_ship_fire.cpp
    src/ported/entity/original_ship_fire.h
    src/ported/entity/original_field_hp_gauge.cpp
    src/ported/entity/original_field_hp_gauge.h
    src/ported/entity/original_health_bar.cpp
    src/ported/entity/original_status_aura.cpp
    src/ported/entity/party_follower.cpp
    src/ported/entity/entity_path_follow.cpp
    src/ported/entity/player_bandana.cpp
    src/ported/entity/actor_frame_update.h
    src/ported/entity/original_battle_enemy.h
    src/ported/entity/original_summon_stage.h
    src/ported/entity/original_entity_sound.cpp
    src/ported/entity/original_entity_sound.h
    src/ported/entity/actor_trace.cpp
    src/ported/entity/actor_trace.h
    src/ported/player/original_game_over.cpp
    src/ported/player/original_game_over.h
    src/ported/player/original_interaction.cpp
    src/ported/player/original_interaction.h
    src/ported/script/object_registers.cpp
    src/ported/script/object_registers.h
    src/ported/script/scene_command_interpreter.cpp
    src/ported/script/scene_command_interpreter.h
    src/ported/script/scene_script_opcodes.cpp
    src/ported/script/scene_script.cpp
    src/ported/script/scene_script.h
    src/ported/script/script_trace.cpp
    src/ported/script/script_trace.h
    src/ported/psm2/decoded_psm2_loader.cpp
    src/ported/psm2/decoded_psm2_loader.h
    src/ported/psm2/psm2_collision_groups.cpp
    src/ported/psm2/psm2_uv_animation.cpp
    src/ported/psm2/psm2_geometry_builder.cpp
    src/ported/psm2/psm2_geometry_builder.h
    src/ported/psm2/psm2_material_expansion.cpp
    src/ported/psm2/psm2_material_expansion.h
    src/ported/model/psc3_model.cpp
    src/ported/model/psc3_model.h
    src/ported/model/psc3_skeleton.cpp
    src/ported/model/psc3_skeleton.h
    src/ported/model/entity_animation.cpp
    src/ported/model/entity_animation.h
    src/ported/resource/texture_slot_cache.cpp
    src/ported/resource/texture_slot_cache.h
    src/runtime/entity_model_store.cpp
    src/runtime/object_gallery.cpp
    src/runtime/object_gallery.h
    src/runtime/entity_model_store.h
    src/ported/render/original_view_projection.cpp
    src/ported/render/original_view_projection.h
    src/ported/render/original_background_model.cpp
    src/ported/render/original_background_model.h
    src/ported/render/original_map_visibility.cpp
    src/ported/render/original_map_visibility.h
    src/ported/render/original_entity_draw.cpp
    src/ported/render/original_entity_draw.h
    src/ported/render/scene_lighting.h
    src/ported/scene/title_screen.h
    src/ported/original_frame_timing.h
    src/ported/psm2/psm2_runtime.h
    src/ported/player/original_player_controller.cpp
    src/ported/player/original_player_controller.h
    src/ported/camera/original_camera_state.cpp
    src/ported/camera/original_camera_state.h
    src/ported/input/original_analog_stick.cpp
    src/ported/input/original_analog_stick.h
    src/ported/camera/original_field_camera.cpp
    src/ported/camera/original_field_camera.h
    src/ported/camera/original_camera_path.cpp
    src/ported/camera/original_chase_camera.cpp
    src/ported/camera/original_chase_camera.h
    src/ported/camera/original_camera_path.h
        src/runtime/port_runtime.cpp
        src/runtime/port_runtime_equip.cpp
        src/runtime/port_runtime_inspector.cpp
        src/runtime/port_runtime_control.cpp
        src/runtime/port_runtime.h
        src/runtime/original_lead_player.cpp
        src/runtime/original_lead_player.h
        src/runtime/player_view_state.h
        src/runtime/scene_object_view.h
        src/runtime/input_state.h
        src/runtime/psm2_ground_query.cpp
        src/runtime/psm2_ground_query.h
        src/runtime/ps2_memory.h
)

target_include_directories(orphen_port
    PRIVATE
        src
)

set(ORPHEN_SDL2_TARGETS)

if(TARGET SDL2::SDL2main)
    list(APPEND ORPHEN_SDL2_TARGETS SDL2::SDL2main)
elseif(TARGET SDL2main)
    list(APPEND ORPHEN_SDL2_TARGETS SDL2main)
endif()

if(TARGET SDL2::SDL2)
    list(APPEND ORPHEN_SDL2_TARGETS SDL2::SDL2)
elseif(TARGET SDL2)
    list(APPEND ORPHEN_SDL2_TARGETS SDL2)
elseif(SDL2_FOUND)
    target_include_directories(orphen_port PRIVATE ${SDL2_INCLUDE_DIRS})
    list(APPEND ORPHEN_SDL2_TARGETS ${SDL2_LIBRARIES})
else()
    message(FATAL_ERROR "SDL2 was not found. Install SDL2 or configure with -DORPHEN_PORT_FETCH_SDL2=ON.")
endif()

target_link_libraries(orphen_port
    PRIVATE
        ${ORPHEN_SDL2_TARGETS}
        OpenGL::GL
)

# --control-port's loopback socket (src/harness/control_server.cpp).
if(WIN32)
    target_link_libraries(orphen_port PRIVATE ws2_32)
endif()

if(MSVC)
    target_compile_options(orphen_port PRIVATE /W4 /permissive-)
else()
    target_compile_options(orphen_port PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(WIN32 AND TARGET SDL2::SDL2)
    add_custom_command(TARGET orphen_port POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL2::SDL2>
            $<TARGET_FILE_DIR:orphen_port>
    )
endif()

if(ORPHEN_HAVE_FFMPEG)
    target_compile_definitions(orphen_port PRIVATE ORPHEN_PORT_HAVE_FFMPEG=1)
    if(ORPHEN_FFMPEG_PC_FOUND)
        target_link_libraries(orphen_port PRIVATE PkgConfig::ORPHEN_FFMPEG_PC)
    else()
        # SYSTEM so /W4 does not report on FFmpeg's own headers.
        target_include_directories(orphen_port SYSTEM PRIVATE "${ORPHEN_AVCODEC_INCLUDE_DIR}")
        target_link_libraries(orphen_port PRIVATE "${ORPHEN_AVCODEC_LIBRARY}" "${ORPHEN_AVUTIL_LIBRARY}")
        if(ORPHEN_FFMPEG_DLLS)
            add_custom_command(TARGET orphen_port POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${ORPHEN_FFMPEG_DLLS}
                    $<TARGET_FILE_DIR:orphen_port>
            )
        endif()
    endif()
endif()

# Offline music renderer: every SND.BIN resource the music tables name, to WAV,
# through the port's own sequencer. No SDL, no GL.
add_executable(orphen_music_export
    src/harness/music_export_main.cpp
    src/harness/flat_bin_archive.cpp
    src/ported/resource/headerless_lz_decoder.cpp
    src/ported/sound/original_sequence_player.cpp
    src/ported/sound/original_sound_bank.cpp
    src/ported/sound/original_sound_engine.cpp
    src/ported/sound/original_voice_index.cpp
    src/ported/sound/spu2_reverb.cpp
)
target_include_directories(orphen_music_export PRIVATE src)
if(MSVC)
    target_compile_options(orphen_music_export PRIVATE /W4 /permissive-)
endif()
