# WHEN YOU ADD A .c HERE, ADD IT BEFORE THE FIRST CALLER REFERENCES IT.
# Several agents and the owner build against this tree continuously and there is
# no signal that it has gone red except somebody else's build failing. On
# 2026-09-09 opus_net.c existed on disk with every symbol defined, and the SRCS
# row below arrived several minutes after the first call to opus_net_stop() went
# into kobako_av.c. So every object compiled and only the ELF failed -- the most
# confusing possible version of the mistake, because nothing looks wrong until
# the last step, and it blocked an agent whose own work was fine.
#
# The rule: the row lands WITH the new file, before any caller. If a change
# genuinely cannot be split that way, say up front that the tree is going red
# and for roughly how long.
# All source dependencies must be initialized before configure; never fetch here.
if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/../third_party/bmi270/bmi2.c" OR
   NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/../third_party/bmi270/bmi270.c")
    message(FATAL_ERROR
        "BMI270 Git submodule is missing. Run git submodule update --init --checkout "
        "-- third_party/bmi270 (or python tools/prepare_dependencies.py) before building. "
        "CMake never downloads dependencies.")
endif()
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated")
set(KOBAKO_RANDOM_SOURCES "kobako/random_seed.c" "kobako/kobako_random.c")
# The BLE / Opus / SD diagnostic probes (main/*_probe.c). They run at boot when the
# option is on, so the default is OFF: the probes are kept in the tree, the shipped
# firmware does not carry their boot-time work.
option(KOBAKO_PROBES "compile and run the BLE/Opus/SD diagnostic probes at boot" OFF)
set(KOBAKO_PROBE_SOURCES "")
if(KOBAKO_PROBES)
    set(KOBAKO_PROBE_SOURCES "ble_probe.c" "opus_probe.c" "sd_probe.c")
endif()
set(KOBAKO_INPUT_SOURCES "kobako/kobako_input.c")
set(SYSTEM_SOURCES "system/sys_state.c" "system/sys_device.c" "system/sys_clock.c" "system/sys_notify.c" "system/sys_timer.c" "system/sys_ringer.c" "system/sys_wall.c" "kobako/kobako_power.c" "kobako/kobako_clock_source.c" "kobako/kobako_clock.c" "kobako/kobako_mutex_arena.c" "kobako/kobako_av_output_source.c" "kobako/kobako_av_playback_source.c")
set(KASANE_FONT_SOURCES "text/ksn_font.c")
set(KASANE_PET_SOURCES "pet/ksn_pet.c" "pet/ksn_pet_builtin.c")
set(KASANE_SOURCES "ui/kasane/ksn_runtime.c" "ui/kasane/ksn_schema.c" "ui/kasane/ksn_schema_session.c" "ui/kasane/ksn_source.c" "kobako/app_view_assets.c" "kobako/app_view_provider.c" "apps/player/app_music_view.c" "kobako/app_legacy_presenter.c" "kobako/app_notice.c" "kobako/kobako_kasane.c" "ui/kasane/ksn_core.c" "ui/kasane/ksn_view.c" "ui/kasane/ksn_indicator.c" "ui/kasane/ksn_render.c" "ui/kasane/ksn_blend_pie.c" "ui/kasane/ksn_cache.c" "ui/kasane/ksn_modal.c")
list(APPEND KASANE_SOURCES
    "hone/hone_frame.c" "hone/aynm_mesh.c"
    "ayatsuri/ayatsuri_model.c" "ayatsuri/ayatsuri_visibility.c" "ayatsuri/ayatsuri_pose_track.c" "kobako/kobako_ayatsuri_track.c"
    "ayatsuri/compact_opaque.c" "ui/kasane/ksn_mesh_depth.c"
    "kobako/kobako_shiki_frame.c" "kobako/shiki_memstat.c" "kobako/shiki_heap.c" "kobako/kobako_shiki_api.c" "apps/derby/kobako_derby.c" "apps/derby/derby_ser_int.c" "apps/derby/derby_ser_pie.c" "kobako/kobako_shape.c" "kobako/kobako_grid.c" "kobako/kobako_video.c" "kobako/kobako_pixel.c"
    "kobako/kobako_video_stream.c" "kobako/kobako_video_sd_stream.c"
    "ui/kasane/ksn_proc_grid.c" "ui/kasane/ksn_proc_grid_pie.c"
    "ui/kasane/ksn_proc_grid_image.c" "ui/kasane/ksn_proc_grid_resize.c"
    "ui/kasane/ksn_shiki_frame.c" "ui/kasane/ksn_pixel_function.c"
    "ui/kasane/ksn_pixel_span.c"
    "ui/kasane/ksn_shiki.c"
    "ui/kasane/ksn_shiki_jit.c")
# Only the CONFIG_KSN_DEVICE_PROBE diagnostic calls these (ksn_frost.c is its
# frost kernel), and --gc-sections already dropped them from the 4840504 map,
# so building them only for the probe leaves the product image as it was.
if(CONFIG_KSN_DEVICE_PROBE)
    list(APPEND KASANE_SOURCES "ui/kasane/ksn_device_probe.c" "ui/kasane/ksn_frost.c" "ui/kasane/ksn_stress_probe.c")
endif()
# kobako.shikiDebug, the Shiki bench programs and the six diagnostic apps that
# use them (docs/kasane/api-reorg.md sec.4.3). Off in the product image.
set(KOBAKO_SHIKI_DEBUG_APPS "")
if(CONFIG_KOBAKO_SHIKI_DEBUG)
    list(APPEND KASANE_SOURCES "kobako/kobako_shiki.c" "ui/kasane/ksn_shiki_bench.c")
    set(KOBAKO_SHIKI_DEBUG_APPS "../apps/shikitest/shiki_test.js" "../apps/shikitest/shiki_data_test.js" "../apps/shikitest/shiki_api_test.js" "../apps/shikitest/cycle_bench.js" "../apps/shikitest/draw_cost.js" "../apps/meshbench/mesh_bench.js")
endif()
# Private mesh architecture experiments; never implicitly enabled.
option(KASANE_MESH_PREPARED_PROTOTYPE "Retain bounded mesh triangle setup (private experiment)" OFF)
option(KASANE_MESH_EDGE4_PROTOTYPE "Use conservative S3 PIE edge classifier (private experiment)" OFF)
option(KASANE_MESH_Q7_CERTIFIED_PROTOTYPE "Approximate Q7 coverage/color with certified original depth/mask (private experiment)" OFF)
option(KASANE_MESH_Q7_BENCH_PREFLIGHT "Compile benchmark-only numeric and RAM admission probes" OFF)
if(KASANE_MESH_Q7_BENCH_PREFLIGHT AND NOT CONFIG_KOBAKO_SHIKI_DEBUG)
    message(FATAL_ERROR "Q7 benchmark preflight requires CONFIG_KOBAKO_SHIKI_DEBUG=y; enable it only in the benchmark sdkconfig")
endif()
if(KASANE_MESH_Q7_BENCH_PREFLIGHT AND KASANE_MESH_EDGE4_PROTOTYPE)
    message(FATAL_ERROR "Q7 benchmark preflight requires edge4 OFF")
endif()
if(KASANE_MESH_Q7_CERTIFIED_PROTOTYPE)
    if(NOT KASANE_MESH_PREPARED_PROTOTYPE OR KASANE_MESH_EDGE4_PROTOTYPE)
        message(FATAL_ERROR "Q7 certified requires prepared ON and edge4 OFF")
    endif()
endif()
if(KASANE_MESH_Q7_CERTIFIED_PROTOTYPE OR KASANE_MESH_Q7_BENCH_PREFLIGHT)
    list(APPEND KASANE_SOURCES "ui/kasane/ksn_mesh_q7_certified.c")
endif()
if(KASANE_MESH_Q7_BENCH_PREFLIGHT)
    list(APPEND KASANE_SOURCES "ui/kasane/ksn_mesh_q7_preflight.c")
endif()
if(KASANE_MESH_EDGE4_PROTOTYPE AND NOT KASANE_MESH_PREPARED_PROTOTYPE)
    message(FATAL_ERROR "Mesh edge4 requires KASANE_MESH_PREPARED_PROTOTYPE=ON")
endif()
if(KASANE_MESH_PREPARED_PROTOTYPE OR KASANE_MESH_Q7_BENCH_PREFLIGHT)
    list(APPEND KASANE_SOURCES "ui/kasane/ksn_mesh_prepared.c")
endif()
if(KASANE_MESH_EDGE4_PROTOTYPE)
    if(NOT IDF_TARGET STREQUAL "esp32s3")
        message(FATAL_ERROR "Mesh edge4 is verified only for ESP32-S3")
    endif()
    list(APPEND KASANE_SOURCES "ui/kasane/pie_edge4.c" "ui/kasane/pie_edge4_raw.c")
endif()
# Default ON since 2026-10-30: MEGADEMO on the device, send -5 ms/frame,
# turn/render and heap unchanged (docs/perf/kasane-dma-overlap.md).
option(KASANE_DMA_OVERLAP "Copied LCD DMA overlap with next Kasane band" ON)
if(KASANE_DMA_OVERLAP AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    add_compile_definitions(KASANE_DMA_OVERLAP=1)
endif()
option(KASANE_FLOWER_FRAME_PROBE "Measure two captured FLOWER frames on the device" OFF)
option(KASANE_FLOWER_D1_PROBE "Verify fixed FLOWER species and heap-pressure repair on device" OFF)
option(KASANE_FLOWER_ALLOC_FAULT_PROBE "Inject one FLOWER candidate allocation failure after first ACK" OFF)
option(KASANE_FLOWER_AUDIO_PROBE "Alternate FLOWER with a diagnostic audio tone and heap measurements" OFF)
option(KASANE_PROC_JS_DIAGNOSTIC "Log JS procedural present backend counts" OFF)
option(KASANE_MEGADEMO_TRACE "Per-turn MDT trace (JS/render/send/register/draw/heap) and '~' guest heap cap" OFF)
option(KOBAKO_DERBY_COURSE_CACHE "Experimental registered course world-point cache" OFF)
option(KOBAKO_DERBY_PROJECT_BATCH "Experimental double pose/camera/projection batch" OFF)
if(KOBAKO_DERBY_PROJECT_BATCH)
    add_compile_definitions(KOBAKO_DERBY_PROJECT_BATCH=1)
endif()
if(KOBAKO_DERBY_COURSE_CACHE)
    add_compile_definitions(KOBAKO_DERBY_COURSE_CACHE=1)
endif()
set(DERBY_WATCH_SOURCE "../apps/derby/derby_watch.js")
if(KASANE_FLOWER_D1_PROBE)
    list(APPEND KASANE_SOURCES "scene/flower_d1_species_probe.c" "scene/flower_d1_pressure_probe.c")
endif()
list(APPEND KASANE_SOURCES "ui/kasane/ksn_source_pool.c")
list(APPEND KASANE_SOURCES "ui/kasane/ksn_source_pool_adapter.c")
list(APPEND KASANE_SOURCES "ui/kasane/ksn_video_frames.c"
    "ui/kasane/ksn_depth_lines.c")
option(KASANE_P0_PROBE "Instrument Kasane P0 device measurements (not for production)" OFF)
option(KASANE_TEXT_PIE_DEVICE_PROBE "Toggle binary-text PIE over USB for same-image A/B (diagnostic only)" OFF)
if(KASANE_TEXT_PIE_DEVICE_PROBE AND NOT KASANE_P0_PROBE)
    message(FATAL_ERROR "KASANE_TEXT_PIE_DEVICE_PROBE requires KASANE_P0_PROBE")
endif()
# The fixed P0 timing gate excludes copy instrumentation. Opt in explicitly
# for copy studies so a fresh diagnostic build cannot silently change workload.
option(KASANE_P0_COPY_PROBE "Count Kasane logical copies in the P0 diagnostic build" OFF)
option(KASANE_P0_BUS_PROBE "Split LCD transfer phases and SD overlap in P0 diagnostic builds" OFF)
option(KASANE_P2_REPAIR_PROBE "Inject one Kasane LCD send failure and capture repair (not for production)" OFF)
option(KASANE_P5_FAIRNESS_PROBE "Drive a fast native source under the deskclock overlay (diagnostic only)" OFF)
option(KASANE_D6_VIDEO_OVERLAY_PROBE "Run JS video over the native FLOWER backdrop in the deskclock overlay (diagnostic only)" OFF)
option(KASANE_D6_SD_AV_STREAM_PROBE "Run SD KSV1 and SD MP3 together over FLOWER (diagnostic only)" OFF)
option(KASANE_D5_SD_STREAM_PROBE "Replace VIDEO LAB with temporary SD stream diagnostic" OFF)
option(KASANE_D4_PIXEL_APP_PROBE "Replace VIDEO LAB with bounded pixel function APP and inject second-band failure" OFF)
set(KASANE_VIDEO_LAB_SOURCE "../apps/kasane/video_lab.js")
if(KASANE_D5_SD_STREAM_PROBE)
    set(KASANE_VIDEO_LAB_SOURCE "../apps/kasane/video_stream_lab.js")
endif()
option(KASANE_P1_OUTPUT_OVERLAY_PROBE "Enable 33 ms output source while the music overlay remains visible (diagnostic only)" OFF)
option(KASANE_P1_OVERLAY_STAGE_PROBE "Split music overlay source/guest timings (adds diagnostic histogram BSS)" OFF)
option(KASANE_P1_VISIBLE_33MS_PROBE "Render centiseconds from the 33 ms output source in the foreground diagnostic app" OFF)
if(KASANE_P1_OUTPUT_OVERLAY_PROBE AND NOT KASANE_P0_PROBE)
    message(FATAL_ERROR "KASANE_P1_OUTPUT_OVERLAY_PROBE requires KASANE_P0_PROBE")
endif()
if(KASANE_P1_OVERLAY_STAGE_PROBE AND NOT KASANE_P1_OUTPUT_OVERLAY_PROBE)
    message(FATAL_ERROR "KASANE_P1_OVERLAY_STAGE_PROBE requires KASANE_P1_OUTPUT_OVERLAY_PROBE")
endif()
if(KASANE_P1_VISIBLE_33MS_PROBE AND NOT KASANE_P0_PROBE)
    message(FATAL_ERROR "KASANE_P1_VISIBLE_33MS_PROBE requires KASANE_P0_PROBE")
endif()
if(KASANE_P5_FAIRNESS_PROBE AND NOT KASANE_P0_PROBE)
    message(FATAL_ERROR "KASANE_P5_FAIRNESS_PROBE requires KASANE_P0_PROBE")
endif()
option(KASANE_P5_LOWHEAP_PROBE "Reserve 16 KiB internal heap during music overlay playback (diagnostic only)" OFF)
if(KASANE_P5_LOWHEAP_PROBE AND NOT KASANE_P0_PROBE)
    message(FATAL_ERROR "KASANE_P5_LOWHEAP_PROBE requires KASANE_P0_PROBE")
endif()
option(KASANE_P5_NOTICE_PROBE "Post and clear a SYSTEM notice during music overlay playback (diagnostic only)" OFF)
if(KASANE_P5_NOTICE_PROBE AND NOT KASANE_P0_PROBE)
    message(FATAL_ERROR "KASANE_P5_NOTICE_PROBE requires KASANE_P0_PROBE")
endif()
option(KASANE_P5_OVERLAY_REPAIR_PROBE "Inject one partial music overlay LCD transfer failure (diagnostic only)" OFF)
if(KASANE_P5_OVERLAY_REPAIR_PROBE AND NOT KASANE_P0_PROBE)
    message(FATAL_ERROR "KASANE_P5_OVERLAY_REPAIR_PROBE requires KASANE_P0_PROBE")
endif()
option(KASANE_P5_SEND_PHASE_PROBE "Classify overlay send frames during injected repair (diagnostic only)" OFF)
if(KASANE_P5_SEND_PHASE_PROBE AND NOT KASANE_P5_OVERLAY_REPAIR_PROBE)
    message(FATAL_ERROR "KASANE_P5_SEND_PHASE_PROBE requires KASANE_P5_OVERLAY_REPAIR_PROBE")
endif()
option(KASANE_P4_DECODE_CYCLE_PROBE "Measure renderer view decode CPU cycles (diagnostic only)" OFF)
if(KASANE_P4_DECODE_CYCLE_PROBE AND NOT KASANE_P0_PROBE)
    message(FATAL_ERROR "KASANE_P4_DECODE_CYCLE_PROBE requires KASANE_P0_PROBE")
endif()
if(KASANE_P5_OVERLAY_REPAIR_PROBE AND KASANE_P2_REPAIR_PROBE)
    message(FATAL_ERROR "The foreground and overlay repair probes both reserve USB %")
endif()
if(KASANE_P0_BUS_PROBE AND NOT KASANE_P0_PROBE)
    message(FATAL_ERROR "KASANE_P0_BUS_PROBE requires KASANE_P0_PROBE")
endif()
option(KASANE_P1_LCD_ISR_CORE1 "Experiment: pin SPI2 LCD ISR to the UI core" OFF)
if(KASANE_P1_LCD_ISR_CORE1 AND NOT KASANE_P0_BUS_PROBE)
    message(FATAL_ERROR "KASANE_P1_LCD_ISR_CORE1 requires KASANE_P0_BUS_PROBE")
endif()
option(KASANE_P1_OUTPUT_CORE0 "Experiment: pin audio output to core 0" OFF)
if(KASANE_P1_OUTPUT_CORE0 AND NOT KASANE_P0_BUS_PROBE)
    message(FATAL_ERROR "P1 audio affinity experiments require KASANE_P0_BUS_PROBE")
endif()
if(KASANE_P0_PROBE)
    list(APPEND KASANE_SOURCES "ui/kasane/ksn_p0_probe.c" "kobako/kobako_pool_probe.c")
endif()
# ``scene/fxmath.c`` and ``kobako/fir_pie.c`` sit in the first row rather than the
# trailing variables because both are called from files listed beside them (the
# scenes and mp3_decode.c) -- see the note at the top of this file about a row
# arriving after its first caller.
# The QuickJS helpers a JS turn fetches most, in IRAM (main/vm/helper_iram8.lf).
# Fragments register through idf_component_register only, so the list is built here.
set(KOBAKO_LDFRAGMENTS "")
if(CONFIG_KOBAKO_QJS_HELPER_IRAM)
    list(APPEND KOBAKO_LDFRAGMENTS "vm/helper_iram8.lf")
endif()
if(NOT CONFIG_AYATSURI_POSE_DMA_PROBE)
    set(COMPANION_APP_SOURCE "../apps/companion/companion.js")
endif()
option(MSP2807_HOME_DISPLAY "Enable launcher output on an MSP2807 connected to EXT" OFF)
option(MSP2807_HOME_ANIMATION "Render a dedicated animation on the external LCD" ON)
option(MSP2807_LAB "Enable the USB-triggered rectangle comparison on real hardware" OFF)
option(MSP2807_HOME_RATE_LAB "Measure the live MSP2807 home update rate over USB" OFF)
set(MSP2807_SOURCES "")
if(MSP2807_HOME_DISPLAY)
    list(APPEND MSP2807_SOURCES "hal/msp2807.c")
    add_compile_definitions(MSP2807_HOME_DISPLAY=1)
    if(MSP2807_HOME_ANIMATION AND NOT MSP2807_LAB)
        add_compile_definitions(MSP2807_HOME_ANIMATION=1)
    endif()
    if(MSP2807_LAB)
        set_property(SOURCE "hal/msp2807.c" "main.c" APPEND PROPERTY COMPILE_DEFINITIONS MSP2807_LAB=1)
    endif()
    if(MSP2807_HOME_RATE_LAB)
        set_property(SOURCE "hal/msp2807.c" "main.c" APPEND PROPERTY COMPILE_DEFINITIONS MSP2807_HOME_RATE_LAB=1)
    endif()
endif()
idf_component_register(SRCS ${MSP2807_SOURCES} "hal/usb_console.c" "hal/rtc_task.c" "hal/fpu_latency.c" "hal/int_latency.c" "hal/icache_ab.c" "hal/frame_bd.c" "hal/disp.c"
        "text/epub.c" "text/epub_css.c" "text/pjpg_preview.c" "text/pjpg_detail.c" "text/epub_raster.c" "text/epub_png.c" "text/epub_svg.c" "text/epub_resample.c" "ui/epub_reader.c"
        "scene/fxmath.c" "kobako/mp3_decode.c" "kobako/fir_pie.c" "kobako/mp3_feed.c" "kobako/mp3_sd_session.c" "kobako/kobako_memory.c" "main.c" "hal/keyboard_probe.c" "hal/board.c" "hal/lcd_spi.c" "ui/shell.c" "scene/solar_sail.c" "scene/solar_time.c" "scene/scene_mem.c" "scene/stars.c" "app_session.c" "vm/vm_wake.c" "hal/motion.c" "hal/sound.c"
    "hal/keymap.c" "hal/keystate.c" "text/jpfont.c" "text/skk_session.c" "ui/editor.c" "ui/codeedit.c" "ui/vimcmd.c" "text/srcstore.c" "ui/jsconsole.c" "text/jslex.c" "text/textfield.c" "kobako/kobako_api.c" "kobako/kobako_bridge.c" "kobako/app_control.c" "kobako/usb_js_trial.c" "kobako/kobako_storage.c" "kobako/kobako_fs.c" "kobako/kobako_imu.c" "kobako/kobako_av.c" "kobako/opus_feed.c" "kobako/opus_net.c" "kobako/kobako_capture.c" "kobako/kobako_io.c" "kobako/kobako_text.c" "kobako/kobako_app.c" "kobako/kobako_app_load.c" "kobako/kobako_workspace.c" "kobako/kobako_overlay.c" "ui/overlay.c" "ui/overlay_core.c" "kobako/app_registry.c" "kobako/sd_path.c" "kobako/sd_lease.c" "kobako/sd_media.c" "kobako/sd_picker.c" "kobako/file_picker.c" "ui/pickmodal.c" "ui/pickmodal_draw.c" "kobako/kobako_net.c" "kobako/kobako_tls_txfix.c" "kobako/kobako_ble.c" "kobako/wifi_time.c" "kobako/net_service.c" "kobako/net_autosync.c" "kobako/wifi_ui.c" "ui/lessons.c" "ui/tutorial.c" "ui/paint.c"
    "pet/pet_pixels.c" "pet/pet_hub.c" "pet/pet_hub_core.c" "../third_party/bmi270/bmi2.c" "../third_party/bmi270/bmi270.c"
    ${KOBAKO_RANDOM_SOURCES} ${KOBAKO_INPUT_SOURCES} ${KASANE_SOURCES} ${KASANE_FONT_SOURCES} ${KASANE_PET_SOURCES} ${SYSTEM_SOURCES} ${KOBAKO_PROBE_SOURCES}
    INCLUDE_DIRS "." "hal" "kobako" "vm" "pet" "ui" "ui/kasane" "text" "scene" "${CMAKE_BINARY_DIR}/generated" "../third_party/bmi270"
    REQUIRES kobako_guest vfs
             skk_core ime_core
             esp_app_format esp_hw_support esp_driver_spi esp_driver_i2c esp_driver_gpio esp_driver_uart esp_driver_rmt esp_driver_usb_serial_jtag esp_timer esp_partition esp_driver_i2s esp_adc nvs_flash
             esp_wifi esp_netif esp_event lwip esp_http_client esp-tls
             fatfs esp_driver_sdspi sdmmc
             opus minimp3
    EMBED_TXTFILES "../apps/hello/main.js" "../apps/kasane/demo.js" "../apps/kasane/proc_megademo.js" "../apps/kasane/grid_fold.js" "../apps/kasane/grid_lab.js" ${KASANE_VIDEO_LAB_SOURCE} "../apps/imucal/imucal.js" "../apps/pet/pet.js" ${COMPANION_APP_SOURCE} "../apps/deskclock/deskclock.js" "../apps/player/player.js" "../apps/stress/stress.js" ${KOBAKO_SHIKI_DEBUG_APPS} "../apps/lcdcatch/lcd_catch.js" ${DERBY_WATCH_SOURCE} "../apps/bigwave/big_wave.js" "../apps/netcheck/netcheck.js" "../apps/netcheck/tlscycle.js"
    EMBED_FILES "../apps/pet/assets/pets-compact.bin"
    LDFRAGMENTS ${KOBAKO_LDFRAGMENTS})
include("${CMAKE_SOURCE_DIR}/tools/ayatsuri/companion_assets.cmake")
if(NOT CONFIG_AYATSURI_POSE_DMA_PROBE)
    companion_assets(companion_models cardputer_adv.aynm stackchan.aynm
        companion_fox.aytrack companion_owl.aytrack companion_robot.aytrack
        companion_cloud.aytrack companion_human.aytrack)
    foreach(model IN LISTS companion_models)
        target_add_binary_data(${COMPONENT_LIB} "${model}" BINARY)
    endforeach()
    set_property(SOURCE "kobako/kobako_fs.c" APPEND PROPERTY COMPILE_DEFINITIONS KOBAKO_COMPANION_ASSETS=1)
endif()
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=xQueueCreateMutex" "-Wl,--wrap=vQueueDelete")
# The hot/cold layout of the turn-path files (KOBAKO_NATIVE_HOTCOLD,
# docs/vm/qjs-hotcold.md sec.13).
include("${CMAKE_CURRENT_LIST_DIR}/../tools/qjs_hotcold/hotcold.cmake")
kobako_native_hotcold("${CMAKE_CURRENT_LIST_DIR}")
execute_process(COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/make_font.py" "${CMAKE_BINARY_DIR}/generated"
    COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tools/make_font.py")
# The click PCM and the tone sine table used to be built into .bss at boot; they
# depend on nothing but compile-time constants, so they are baked here and land
# in .rodata instead. tools/test_sfx.py diffs the output against the synthesis
# that produced it (main/hal/sfx_synth.h).
execute_process(COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/make_sfx.py" "${CMAKE_BINARY_DIR}/generated"
    COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tools/make_sfx.py")
# The same argument for the home screen's constant scene tables: sine and the
# first wave tables were 1,484 B of .bss built once at the first frame from
# nothing but literals. LEVEL WAVE's light and water tables (about 7.7 KB) are
# now defined in the generator itself. tools/test_scene_tables.py diffs sine
# against the C that used to build it and range-checks the rest.
execute_process(COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/make_scene_tables.py" "${CMAKE_BINARY_DIR}/generated"
    COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tools/make_scene_tables.py")
# The probes live behind the same option as their sources: with KOBAKO_PROBES=OFF the
# firmware compiles and links exactly as before, and main.c's calls are compiled out.
if(KOBAKO_PROBES)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KOBAKO_PROBES=1)
endif()
if(KASANE_FLOWER_FRAME_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_FLOWER_FRAME_PROBE=1)
endif()
if(KASANE_FLOWER_D1_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_FLOWER_D1_PROBE=1)
endif()
if(KASANE_FLOWER_ALLOC_FAULT_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_FLOWER_ALLOC_FAULT_PROBE=1)
endif()
if(KASANE_FLOWER_AUDIO_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_FLOWER_AUDIO_PROBE=1)
endif()
if(KASANE_PROC_JS_DIAGNOSTIC)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_PROC_JS_DIAGNOSTIC=1)
endif()
if(KASANE_MEGADEMO_TRACE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_MEGADEMO_TRACE=1)
endif()
# The kobako.input.keys diagnostic (docs/platform/keystate.md): the key test app
# on USB 'r', and US-framed key injection on the same USB stream. OFF by default
# so the shipping USB byte table and flash layout are unchanged.
option(KOBAKO_KEYTEST "USB 'r' key test app and USB key injection (diagnostic only)" OFF)
if(KOBAKO_KEYTEST)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KOBAKO_KEYTEST=1)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/keytest/keytest.js" TEXT)
endif()
# The evaluation heap probe (docs/vm/spread-eval-oom.md): apps/heapprobe's
# variants, each a separate source started over USB ('Q<index>[,<limit>]\n')
# through the same path a menu app takes, with the guest's heap reported after
# the evaluation. OFF by default: no menu row, no USB byte, no flash.
option(KOBAKO_HEAPPROBE "USB 'Q' evaluation heap probe (diagnostic only)" OFF)
if(KOBAKO_HEAPPROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KOBAKO_HEAPPROBE=1)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/heapprobe/heapprobe.js" TEXT)
    # DERBY WATCH with GK built by the spread again, the source that ran out
    # of heap. Generated into flash rather than patched into a DRAM copy at
    # run time: a 32 KB copy held through the evaluation took the room the
    # Kasane frame needs ("frame allocation failed"), a failure of its own.
    # These variants (spread, flat, split, load3/4) are made from the shipped
    # DERBY WATCH joined into one script at configure time
    # (tools/heapprobe_derby.py: the entry and its chunks, the prog chunk's
    # @shiki functions removed as the build does; Node, which DERBY's @shiki
    # needs anyway). They were made from a copy frozen before the game became
    # chunks (apps/heapprobe/derby_v0, e15e6eb) until Shiki v2.0 removed the
    # float VM that copy drew with. The "derby" variant runs the shipped
    # entry, chunks and all.
    find_program(KOBAKO_NODE node)
    set(_hp_derby "${CMAKE_CURRENT_BINARY_DIR}/hp_src/derby_watch.js")
    execute_process(COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/heapprobe_derby.py" "${KOBAKO_NODE}" "${_hp_derby}"
                    RESULT_VARIABLE _hp_rc)
    if(NOT _hp_rc EQUAL 0)
        message(FATAL_ERROR "KOBAKO_HEAPPROBE: tools/heapprobe_derby.py failed (it needs Node on PATH)")
    endif()
    file(GLOB _hp_derby_srcs "${CMAKE_SOURCE_DIR}/apps/derby/*.js" "${CMAKE_SOURCE_DIR}/apps/derby/chunks.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_hp_derby_srcs}
                 "${CMAKE_SOURCE_DIR}/tools/heapprobe_derby.py")
    set(_hp_spread "${CMAKE_CURRENT_BINARY_DIR}/heapprobe_derby_spread.js")
    file(READ "${_hp_derby}" _hp_src)
    string(FIND "${_hp_src}" "'a d e s r 1 , / tab'.split(' ')" _hp_at)
    if(_hp_at LESS 0)
        message(FATAL_ERROR "KOBAKO_HEAPPROBE: GK's split is gone from derby_watch.js")
    endif()
    string(REPLACE "'a d e s r 1 , / tab'.split(' ')" "[...'adesr1,/', 'tab']" _hp_src "${_hp_src}")
    file(WRITE "${_hp_spread}" "${_hp_src}")
    target_add_binary_data(${COMPONENT_LIB} "${_hp_spread}" TEXT)
    # The same app unwrapped into one global script (flat) and cut into 3 and
    # 4 global scripts (tools/heapprobe_split.py): the chunked-evaluation
    # spike. Directories per count so the file names, and with them the
    # embedded symbols, say which set a chunk belongs to. The chunks are
    # embedded by the kobako.app.load() table below, as local.derby's
    # s3c1..s3c3 and s4c1..s4c4 -- in this image only -- so the spike's
    # __hpLoad(k) and the product's kobako.app.load('s3c1') read the same
    # bytes under the same symbols.
    execute_process(COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/heapprobe_split.py"
                    "${_hp_derby}" 1 "${CMAKE_CURRENT_BINARY_DIR}/hp" --flat
                    RESULT_VARIABLE _hp_rc OUTPUT_QUIET)
    if(NOT _hp_rc EQUAL 0)
        message(FATAL_ERROR "KOBAKO_HEAPPROBE: heapprobe_split.py failed")
    endif()
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_BINARY_DIR}/hp/derby_watch_flat.js" TEXT)
    foreach(_hp_n 3 4)
        set(_hp_dir "${CMAKE_CURRENT_BINARY_DIR}/hp${_hp_n}")
        execute_process(COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/heapprobe_split.py"
                        "${_hp_derby}" ${_hp_n} "${_hp_dir}" RESULT_VARIABLE _hp_rc OUTPUT_QUIET)
        if(NOT _hp_rc EQUAL 0)
            message(FATAL_ERROR "KOBAKO_HEAPPROBE: heapprobe_split.py failed")
        endif()
        foreach(_hp_k RANGE 1 ${_hp_n})
            file(RENAME "${_hp_dir}/derby_watch_c${_hp_k}.js" "${_hp_dir}/hp${_hp_n}_c${_hp_k}.js")
            string(APPEND _hp_list "s${_hp_n}c${_hp_k} hp${_hp_n}/hp${_hp_n}_c${_hp_k}.js\n")
        endforeach()
    endforeach()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/hp_chunks.txt" "app local.derby\n${_hp_list}")
    # kobako.app.load()'s own device check (apps/heapprobe/appload_*.js):
    # the error paths, and DERBY WATCH's first third as `big` for a load from
    # frame(), as HELLO WORLD's chunks -- the identity the small variants run
    # under.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/hp_hello_chunks.txt" "app local.hello\nbig hp3/hp3_c1.js\n")
    list(APPEND KOBAKO_APP_CHUNK_LISTS "${CMAKE_CURRENT_BINARY_DIR}/hp_chunks.txt"
         "${CMAKE_CURRENT_BINARY_DIR}/hp_hello_chunks.txt"
         "${CMAKE_CURRENT_LIST_DIR}/../apps/heapprobe/appload_chunks.txt")
    # Static import (docs/vm/eval-peak.md section 9): one generated program as
    # one script, as three load()ed scripts and as three imported modules
    # (tools/heapprobe_import_gen.py) -- the parts are HELLO WORLD's chunks
    # imps1..3 and impm1..3 -- and the import checks' own small modules.
    set(_hp_imp "${CMAKE_CURRENT_BINARY_DIR}/imp")
    execute_process(COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/heapprobe_import_gen.py"
                    "${_hp_imp}" RESULT_VARIABLE _hp_rc OUTPUT_QUIET)
    if(NOT _hp_rc EQUAL 0)
        message(FATAL_ERROR "KOBAKO_HEAPPROBE: heapprobe_import_gen.py failed")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${CMAKE_SOURCE_DIR}/tools/heapprobe_import_gen.py")
    foreach(_hp_f imp_all.js imp_entry_load.js imp_entry_import.mjs)
        target_add_binary_data(${COMPONENT_LIB} "${_hp_imp}/${_hp_f}" TEXT)
    endforeach()
    list(APPEND KOBAKO_APP_CHUNK_LISTS "${_hp_imp}/imp_chunks.txt"
         "${CMAKE_CURRENT_LIST_DIR}/../apps/heapprobe/import_chunks.txt")
    # Precompiled DERBY WATCH, if the host has made it (WSL:
    #   python3 tools/heapprobe_derby.py node .cache/compile_peak/derby_watch.js
    #   python3 tools/vmtest/compile_peak.py .cache/compile_peak/derby_watch.js --write .cache/compile_peak/derby.bc)
    # from this same quickjs.c. Absent: the derby-bc variants report no loader.
    set(_hp_bc "${CMAKE_SOURCE_DIR}/.cache/compile_peak/derby.bc")
    if(EXISTS "${_hp_bc}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_hp_bc}")
        target_add_binary_data(${COMPONENT_LIB} "${_hp_bc}" BINARY)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE HP_HAVE_BC=1)
    endif()
endif()
# kobako.app.load()'s chunks (main/kobako/app_chunks.h, docs/vm/eval-peak.md
# section 7): every apps/*/chunks.txt, plus any list a diagnostic option above
# appended to KOBAKO_APP_CHUNK_LISTS. An app gains chunks by gaining a
# chunks.txt; nothing in this file names them. The table is generated at
# configure time and records symbols, not lengths, so editing a chunk needs no
# reconfigure -- adding or renaming one does, and the lists are configure
# dependencies for that (GLOB CONFIGURE_DEPENDS catches a new chunks.txt).
file(GLOB _app_chunk_lists CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../apps/*/chunks.txt")
list(APPEND _app_chunk_lists ${KOBAKO_APP_CHUNK_LISTS})
if(KOBAKO_DERBY_PROJECT_BATCH)
    if(KOBAKO_HEAPPROBE)
        message(FATAL_ERROR "DERBY projection batch requires the normal game chunks")
    endif()
    set(_project_input "${CMAKE_SOURCE_DIR}/apps/derby")
    set(_project_out "${CMAKE_BINARY_DIR}/generated/derby_project_batch")
    execute_process(COMMAND "${PYTHON}" -B "${CMAKE_SOURCE_DIR}/tools/derby_project_batch_chunks.py"
                    "${_project_input}" "${_project_out}" COMMAND_ERROR_IS_FATAL ANY)
    get_filename_component(_project_list "${_project_input}/chunks.txt" ABSOLUTE)
    # GLOB may retain main/../apps while _project_input is source-root based.
    # Replace both spellings, as the telemetry composition above does.
    get_filename_component(_project_normal "${CMAKE_CURRENT_LIST_DIR}/../apps/derby/chunks.txt" ABSOLUTE)
    list(REMOVE_ITEM _app_chunk_lists "${_project_input}/chunks.txt" "${_project_list}"
         "${CMAKE_CURRENT_LIST_DIR}/../apps/derby/chunks.txt" "${_project_normal}")
    list(APPEND _app_chunk_lists "${_project_out}/chunks.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${CMAKE_SOURCE_DIR}/tools/derby_project_batch_chunks.py"
                 "${CMAKE_SOURCE_DIR}/tools/games/derby_project_batch.py"
                 "${CMAKE_SOURCE_DIR}/apps/derby/derby_pan.js")
endif()
execute_process(COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/make_app_chunks.py"
                "${CMAKE_BINARY_DIR}/generated" ${_app_chunk_lists}
                COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${CMAKE_SOURCE_DIR}/tools/make_app_chunks.py" ${_app_chunk_lists})
include("${CMAKE_BINARY_DIR}/generated/app_chunks.cmake")
target_sources(${COMPONENT_LIB} PRIVATE "${CMAKE_BINARY_DIR}/generated/app_chunks.c")
# A chunk with @shiki functions (Shiki programs written as JS,
# docs/kasane/shiki-spec.md sec.8) is embedded with them removed: at build
# time tools/kasane_ir/lower_plans.mjs strips them into
# build/generated/apps/<app>/ under the same base name, so the symbol and the
# chunk table do not change, and emit_shiki_rom.mjs compiles them into the
# built-in table. Only then does the build need Node, 16 or later
# (docs/platform/build-environment.md).
if(APP_CHUNK_LOWER)
    find_program(KOBAKO_NODE node)
    set(_node_version "")
    if(KOBAKO_NODE)
        execute_process(COMMAND "${KOBAKO_NODE}" --version OUTPUT_VARIABLE _node_version
                        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    if(NOT _node_version MATCHES "^v([0-9]+)\\." OR CMAKE_MATCH_1 LESS 16)
        string(REPLACE ";" ", " _plans "${APP_CHUNK_PLANS}")
        set(_found "no node on PATH")
        if(KOBAKO_NODE)
            set(_found "${KOBAKO_NODE} is ${_node_version}")
        endif()
        # Searched again at the next configure, after PATH is fixed.
        unset(KOBAKO_NODE CACHE)
        message(FATAL_ERROR "The app chunks ${_plans} have @shiki functions, which the build "
                "compiles with tools/kasane_ir: that needs Node 16 or later on PATH "
                "(${_found}). Install Node (this project's machine uses Volta's Node v24) and put it "
                "on the PATH of the shell that runs idf.py, or pass -DKOBAKO_NODE=<path to node>; "
                "then reconfigure. See docs/platform/build-environment.md.")
    endif()
    set(_kir "${CMAKE_SOURCE_DIR}/tools/kasane_ir")
    set(_lower ${APP_CHUNK_LOWER})
    while(_lower)
        # how: rom:APP (the programs removed; they ship as the table below).
        list(POP_FRONT _lower _src _dst _how)
        string(REGEX REPLACE "^rom:" "" _app "${_how}")
        add_custom_command(OUTPUT "${_dst}"
            COMMAND "${KOBAKO_NODE}" "${_kir}/lower_plans.mjs" --rom "${_app}" --file "${_src}" "${_dst}"
            DEPENDS "${_src}" "${_kir}/lower_plans.mjs" "${_kir}/plan_js.mjs"
            COMMENT "Removing the @shiki functions of ${_src}"
            VERBATIM)
    endwhile()
    # The built-in Shiki programs (docs/kasane/shiki-spec.md sec.9.4
    # register(name)): the rom apps' @shiki functions as a const table in
    # flash, the same way; make_app_chunks.py's empty one otherwise (added
    # below). Not a weak default: in libmain.a it would win over the table.
    if(APP_CHUNK_SHIKI)
        add_custom_command(OUTPUT "${APP_CHUNK_SHIKI_C}"
            COMMAND "${KOBAKO_NODE}" "${_kir}/emit_shiki_rom.mjs" "${APP_CHUNK_SHIKI_C}" ${APP_CHUNK_SHIKI}
            DEPENDS ${APP_CHUNK_SHIKI_SOURCES} "${_kir}/emit_shiki_rom.mjs" "${_kir}/plan_js.mjs"
                    "${_kir}/shiki_compile.mjs" "${_kir}/shiki_q.mjs" "${_kir}/shiki_fix.mjs"
            COMMENT "Compiling the built-in Shiki programs"
            VERBATIM)
    endif()
endif()
target_sources(${COMPONENT_LIB} PRIVATE "${APP_CHUNK_SHIKI_C}")
foreach(_app_chunk IN LISTS APP_CHUNK_FILES)
    target_add_binary_data(${COMPONENT_LIB} "${_app_chunk}" TEXT)
endforeach()
if(KASANE_P0_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P0_PROBE=1)
    if(KASANE_TEXT_PIE_DEVICE_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_TEXT_PIE_DEVICE_PROBE=1)
    endif()
    if(KASANE_P1_OUTPUT_OVERLAY_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P1_OUTPUT_OVERLAY_PROBE=1)
    endif()
    if(KASANE_P1_OVERLAY_STAGE_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P1_OVERLAY_STAGE_PROBE=1)
    endif()
    if(KASANE_P1_VISIBLE_33MS_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P1_VISIBLE_33MS_PROBE=1)
    endif()
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/wall_source_probe.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/pool_source_probe.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/output_source_probe.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/output_source_probe_hidden.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/output_source_probe_dual.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/output_source_probe_long.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/output_source_probe_seek.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/output_source_probe_lowheap.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/playback_source_probe.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/music_bar_probe.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/dirty24_probe.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/text23_probe.js" TEXT)
    if(KASANE_TEXT_PIE_DEVICE_PROBE)
        target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/text_pie_probe.js" TEXT)
    endif()
    if(KASANE_P5_OVERLAY_REPAIR_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P5_OVERLAY_REPAIR_PROBE=1)
    endif()
    if(KASANE_P5_SEND_PHASE_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P5_SEND_PHASE_PROBE=1)
    endif()
    if(KASANE_P4_DECODE_CYCLE_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P4_DECODE_CYCLE_PROBE=1)
    endif()
    if(KASANE_P5_FAIRNESS_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P5_FAIRNESS_PROBE=1)
        target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/overlay_fairness_probe.js" TEXT)
    endif()
    if(KASANE_P5_LOWHEAP_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P5_LOWHEAP_PROBE=1)
    endif()
    if(KASANE_P5_NOTICE_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P5_NOTICE_PROBE=1)
    endif()
    if(KASANE_P0_COPY_PROBE)
        target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/output_source_probe_exhaust.js" TEXT)
    endif()
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/output_source_probe_off.js" TEXT)
    if(KASANE_P0_COPY_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P0_COPY_PROBE=1)
    endif()
endif()
if(KASANE_D6_VIDEO_OVERLAY_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_D6_VIDEO_OVERLAY_PROBE=1)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/overlay_video_probe.js" TEXT)
endif()
if(KASANE_D6_SD_AV_STREAM_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_D6_SD_AV_STREAM_PROBE=1)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/overlay_video_sd_stream_probe.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/video_sd_av_stage.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/video_sd_av_cleanup.js" TEXT)
endif()
if(KASANE_D5_SD_STREAM_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_D5_SD_STREAM_PROBE=1)
endif()
if(KASANE_D4_PIXEL_APP_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_D4_PIXEL_APP_PROBE=1)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/kasane/pixel_lab_probe.js" TEXT)
endif()
if(KASANE_P0_BUS_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P0_BUS_PROBE=1)
endif()
if(KASANE_P2_REPAIR_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P2_REPAIR_PROBE=1)
endif()
if(KASANE_P1_LCD_ISR_CORE1)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P1_LCD_ISR_CORE1=1)
endif()
if(KASANE_P1_OUTPUT_CORE0)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KASANE_P1_OUTPUT_CORE0=1)
endif()
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra)
# The small procedural renderer benefits from speed optimization; the JS engine
# and other components retain the project's size optimization.
target_sources(${COMPONENT_LIB} PRIVATE "scene/flower.c" "scene/flower_species.c" "scene/glass_rain.c" "scene/wave.c" "scene/ocean.c" "scene/garden.c" "scene/canopy_pie.c" "scene/garden_decor_pie.c")
set_source_files_properties(ui/shell.c scene/solar_sail.c scene/flower.c scene/flower_species.c scene/glass_rain.c scene/wave.c scene/ocean.c scene/garden.c scene/canopy_pie.c scene/garden_decor_pie.c PROPERTIES COMPILE_OPTIONS "-O2")
set_source_files_properties(ui/kasane/ksn_shiki_frame.c PROPERTIES COMPILE_OPTIONS "-O2")
# The per-frame render and present path at -O2 (docs/platform/lcd-dma-driver.md
# §9.12): render_ms -10 to -15% on four apps, +12.6 KB flash, +44 B DIRAM.
# -ffp-contract=off keeps float results identical to the -Os build (no fused
# multiply-add). ksn_render.c keeps render_group at -Os by function attribute.
set_source_files_properties(text/ksn_font.c ui/kasane/ksn_render.c ui/kasane/ksn_core.c
    kobako/kobako_kasane.c PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
set_source_files_properties(kobako/kobako_shiki_frame.c PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
# DERBY's series in C must give the JS's draw inputs bit for bit
# (docs/apps/derby-ser-native.md): no fused or reordered floating point.
set_source_files_properties(apps/derby/kobako_derby.c PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
# The ser() PIE kernels (CONFIG_KOBAKO_DERBY_SER_PIE, default y; empty when
# off): their scalar reference is timed against them, at kobako_derby.c's level.
set_source_files_properties(apps/derby/derby_ser_pie.c PROPERTIES COMPILE_OPTIONS "-O2")
# Its integer path (docs/apps/derby-ser-division.md sec.4): integers only but
# for the chord tables' doubles, made once a series.
set_source_files_properties(apps/derby/derby_ser_int.c PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
# kobako.shapes: the same scan conversion on host and device (no fused madd.s).
set_source_files_properties(kobako/kobako_shape.c PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
# Shiki (docs/kasane/shiki-spec.md): integer engine; the only floating point is
# the sec.2.4 conversion of inputs, which must match the host reference bit
# for bit, so no contraction there either.
set_source_files_properties(ui/kasane/ksn_shiki.c PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
if(KOBAKO_DERBY_COURSE_CACHE OR KOBAKO_DERBY_PROJECT_BATCH)
    set_property(SOURCE apps/derby/kobako_derby.c APPEND PROPERTY COMPILE_OPTIONS "-fstack-usage")
endif()

# The VM probe (docs/vm/quickjs-freertos-vm-spec.md sec.5), off by default
# (main/Kconfig.projbuild's CONFIG_QJS_LEAN_PROBE). Both the source file and
# the six workload apps are added ONLY in this branch -- not just guarded by
# #ifdef inside them -- so a normal build embeds none of it: same object
# files, same EMBED_TXTFILES, same DIRAM. The harness is permanent rather than
# something a measuring branch restores from the vm-L0 tag each time: after L1
# trimmed vmprobe.h that tag-restore recipe no longer compiled, and nobody
# noticed because a probe-off build never builds the file. CONFIG_QJS_LEAN_PROBE
# reaches this file as an ordinary CMake variable; ESP-IDF injects every
# sdkconfig value that way for every component's CMakeLists.txt.
if(CONFIG_KOBAKO_VM_SELFTEST)
    target_sources(${COMPONENT_LIB} PRIVATE "../tools/vmtest/lifecycle.c" "../tools/vmtest/guest_lifecycle.c")
endif()

if(CONFIG_QJS_LEAN_OOMPROBE)
    target_sources(${COMPONENT_LIB} PRIVATE "kobako/oomprobe.c")
endif()


if(CONFIG_QJS_LEAN_PROBE)
    target_sources(${COMPONENT_LIB} PRIVATE "kobako/vmprobe.c")
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/vmprobe/sync_loop.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/vmprobe/deep_recursion.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/vmprobe/closures.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/vmprobe/promise_chain.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/vmprobe/io_wait.js" TEXT)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/vmprobe/async_generator.js" TEXT)
    # Not a workload: the contention conditions, evaluated on top of one.
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_LIST_DIR}/../apps/vmprobe/condition.js" TEXT)
endif()

target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_mbedtls_add_tx_buffer" "-Wl,-u,__wrap_esp_mbedtls_add_tx_buffer")

# Compile-time stack evidence for the native endpoint; no runtime instrumentation.
set_property(SOURCE "main.c" "kobako/app_control.c" "kobako/kobako_bridge.c" "kobako/app_control.c"
             APPEND PROPERTY COMPILE_OPTIONS "-fstack-usage")

# Keep managed mesh F32 evaluation and coverage order consistent with host.
set_source_files_properties(ayatsuri/ayatsuri_model.c ayatsuri/ayatsuri_visibility.c ayatsuri/ayatsuri_pose_track.c ui/kasane/ksn_mesh_depth.c PROPERTIES COMPILE_OPTIONS "-O2;-ffp-contract=off")
set_property(SOURCE ui/kasane/ksn_shiki_frame.c APPEND PROPERTY COMPILE_OPTIONS "-ffp-contract=off")


# Preserve the external raw-assembly ABI boundary and exact reference FP order.
if(KASANE_MESH_PREPARED_PROTOTYPE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KSN_MESH_PREPARED_PROTOTYPE=1)
    set_source_files_properties(ui/kasane/ksn_mesh_prepared.c PROPERTIES
        COMPILE_OPTIONS "-O2;-ffp-contract=off;-fno-lto;-fstack-usage")
    set_property(SOURCE kobako/kobako_shiki_frame.c APPEND PROPERTY COMPILE_OPTIONS "-fstack-usage")
endif()
if(KASANE_MESH_EDGE4_PROTOTYPE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KSN_MESH_PREPARED_EDGE4=1)
    set_source_files_properties(ui/kasane/pie_edge4.c ui/kasane/pie_edge4_raw.c PROPERTIES
        COMPILE_OPTIONS "-O2;-ffp-contract=off;-fno-lto;-fstack-usage")
endif()

# Default-OFF Q7 experiment: no PIE leaf, strict arithmetic required for certification.
if(KASANE_MESH_Q7_CERTIFIED_PROTOTYPE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KSN_MESH_Q7_CERTIFIED_PROTOTYPE=1)
endif()
if(KASANE_MESH_Q7_CERTIFIED_PROTOTYPE OR KASANE_MESH_Q7_BENCH_PREFLIGHT)
    set_source_files_properties(ui/kasane/ksn_mesh_q7_certified.c ui/kasane/ksn_mesh_prepared.c ui/kasane/ksn_mesh_depth.c PROPERTIES
        COMPILE_OPTIONS "-O2;-fno-fast-math;-fno-associative-math;-fno-reciprocal-math;-ffp-contract=off;-frounding-math;-fno-lto;-fstack-usage")
endif()

if(KASANE_MESH_Q7_BENCH_PREFLIGHT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KSN_MESH_Q7_BENCH_PREFLIGHT=1)
    set_source_files_properties(ui/kasane/ksn_mesh_q7_preflight.c PROPERTIES
        COMPILE_OPTIONS "-O2;-fno-fast-math;-fno-associative-math;-fno-reciprocal-math;-ffp-contract=off;-frounding-math;-fno-lto;-fstack-usage")
    set_property(SOURCE kobako/kobako_shiki.c APPEND PROPERTY COMPILE_OPTIONS "-fstack-usage")
endif()

# Opt-in trusted-native streaming producer; no actor/model registration.
if(AYATSURI_STREAM_CANDIDATE OR CONFIG_AYATSURI_STREAM_CANDIDATE)
    target_sources(${COMPONENT_LIB} PRIVATE "ayatsuri/ayatsuri_model_stream_candidate.c")
    set_property(SOURCE "ayatsuri/ayatsuri_model_stream_candidate.c" APPEND PROPERTY
        COMPILE_OPTIONS "-O2;-ffp-contract=off;-fno-fast-math;-fstack-usage")
endif()

if(CONFIG_AYATSURI_STREAM_DEVICE_PROBE)
    if(CONFIG_AYATSURI_STREAM_PROBE_DEPTH8)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE AY_STREAM_PROBE_DEPTH_ROWS=8)
    endif()
    target_sources(${COMPONENT_LIB} PRIVATE
        "ayatsuri/ayatsuri_stream_probe_core.c" "ayatsuri/ayatsuri_stream_device_probe.c")
    set_property(SOURCE "ayatsuri/ayatsuri_stream_probe_core.c" "ayatsuri/ayatsuri_stream_device_probe.c"
        APPEND PROPERTY COMPILE_OPTIONS "-O2;-ffp-contract=off;-fno-fast-math;-fstack-usage")
endif()

if(CONFIG_AYATSURI_POSE_DMA_PROBE)
    if(NOT KASANE_DMA_OVERLAP OR CONFIG_AYATSURI_STREAM_DEVICE_PROBE)
        message(FATAL_ERROR "Pet Companion benchmark requires DMA overlap and excludes the synthetic boot probe")
    endif()
    if(CONFIG_AYATSURI_LIVE_DMA_PROBE)
        set(live_asset_dir "${CMAKE_CURRENT_LIST_DIR}/ayatsuri/private/assets/live")
        option(AYATSURI_RASTER_TEST "Show the RGB565 LCD test chart in Pet Companion" OFF)
        if(AYATSURI_RASTER_TEST OR CONFIG_AYATSURI_RASTER_TEST)
            if(NOT EXISTS "${live_asset_dir}/companion_raster_test_pixels.h")
                message(FATAL_ERROR "Generate the raster chart with tools/hone/make_companion_raster_test.py")
            endif()
            target_compile_definitions(${COMPONENT_LIB} PRIVATE AYATSURI_RASTER_TEST=1)
            target_include_directories(${COMPONENT_LIB} PRIVATE "${live_asset_dir}")
        endif()
        option(AYATSURI_TRACK_MODEL "Render a preprojected companion motion track" OFF)
        option(AYATSURI_CHARACTERS "Select Companion characters at run time" OFF)
        set(ay_track_fox OFF)
        set(ay_track_characters OFF)
        if(AYATSURI_TRACK_MODEL OR CONFIG_AYATSURI_TRACK_MODEL)
            set(ay_track_fox ON)
        endif()
        if(AYATSURI_CHARACTERS OR CONFIG_AYATSURI_CHARACTERS)
            set(ay_track_characters ON)
        endif()
        if(ay_track_fox OR ay_track_characters)
            if(CONFIG_AYATSURI_RENDER_TAIL_AB)
                message(FATAL_ERROR "Render-tail A/B requires the live rig provider")
            endif()
            set(live_sources "hone/track_model.c")
            if(ay_track_characters)
                list(APPEND live_sources "hone/track_store.c")
            endif()
            if(ay_track_fox)
                if(NOT EXISTS "${live_asset_dir}/hone_track_asset.h" OR
                   NOT EXISTS "${live_asset_dir}/companion_motion_config.h")
                    message(FATAL_ERROR "Track model requires its exported geometry and motion configuration")
                endif()
                target_compile_definitions(${COMPONENT_LIB} PRIVATE AYATSURI_TRACK_MODEL=1)
                target_include_directories(${COMPONENT_LIB} PRIVATE "${live_asset_dir}")
            endif()
            if(ay_track_characters)
                # Every *.hca in the directory becomes a selectable character, in name order.
                  set(AYATSURI_CHARACTER_DIR "" CACHE PATH "Override directory of *.hcz character assets")
                  if(AYATSURI_CHARACTER_DIR STREQUAL "${CMAKE_SOURCE_DIR}/assets/characters")
                      # The former in-tree default can be left in existing build caches.
                      set(AYATSURI_CHARACTER_DIR "" CACHE PATH "Override directory of *.hcz character assets" FORCE)
                  endif()
                  if(AYATSURI_CHARACTER_DIR)
                      file(GLOB character_images "${AYATSURI_CHARACTER_DIR}/*.hcz")
                  else()
                      companion_assets(character_images cloud.hcz fox.hcz human.hcz)
                  endif()
                list(SORT character_images)
                if(NOT character_images)
                     message(FATAL_ERROR "No character assets in AYATSURI_CHARACTER_DIR")
                endif()
                set(character_externs "")
                set(character_rows "")
                foreach(image IN LISTS character_images)
                    get_filename_component(character_file "${image}" NAME)
                    get_filename_component(character_name "${image}" NAME_WE)
                    string(MAKE_C_IDENTIFIER "${character_file}" character_symbol)
                    string(APPEND character_externs "extern const uint8_t _binary_${character_symbol}_start[];\nextern const uint8_t _binary_${character_symbol}_end[];\n")
                    string(APPEND character_rows "    {\"${character_name}\", _binary_${character_symbol}_start, _binary_${character_symbol}_end},\n")
                    target_add_binary_data(${COMPONENT_LIB} "${image}" BINARY)
                    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${image}")
                endforeach()
                # Optional backdrops: one packed container with every background.
                set(AYATSURI_BACKGROUND_DIR "${CMAKE_SOURCE_DIR}/assets/backgrounds" CACHE PATH "Directory of the backdrop *.hcz")
                file(GLOB background_images "${AYATSURI_BACKGROUND_DIR}/*.hcz")
                list(SORT background_images)
                set(background_externs "")
                set(background_rows "    {\"\", 0, 0}\n")
                set(background_count 0)
                if(background_images)
                    list(GET background_images 0 background_image)
                    get_filename_component(background_file "${background_image}" NAME)
                    string(MAKE_C_IDENTIFIER "${background_file}" background_symbol)
                    set(background_externs "extern const uint8_t _binary_${background_symbol}_start[];\nextern const uint8_t _binary_${background_symbol}_end[];\n")
                    set(background_rows "    {\"backgrounds\", _binary_${background_symbol}_start, _binary_${background_symbol}_end},\n")
                    set(background_count 1)
                    target_add_binary_data(${COMPONENT_LIB} "${background_image}" BINARY)
                    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${background_image}")
                endif()
                list(LENGTH character_images character_count)
                set(character_table "${CMAKE_CURRENT_BINARY_DIR}/ay_character_table.c")
                file(GENERATE OUTPUT "${character_table}" CONTENT
"/* Generated by main/CMakeLists.txt. */
#include \"hone/track_character.h\"
${character_externs}${background_externs}const ay_character_blob ay_character_blobs[] = {
${character_rows}};
const unsigned ay_character_blob_count = ${character_count};
const ay_character_blob ay_background_blob[] = {
${background_rows}};
const unsigned ay_background_blob_count = ${background_count};
")
                list(APPEND live_sources "${character_table}")
                target_compile_definitions(${COMPONENT_LIB} PRIVATE AYATSURI_CHARACTERS=1)
            endif()
        else()
            if(NOT EXISTS "${live_asset_dir}/ay_live_model_fixture.c" OR
               NOT EXISTS "${live_asset_dir}/rig_wrapper.c" OR
               NOT EXISTS "${live_asset_dir}/wrap.c" OR
               NOT EXISTS "${live_asset_dir}/hone_live_model.aynm")
                message(FATAL_ERROR "Live DMA probe requires its authorized model fixture")
            endif()
            set(live_sources
                "${live_asset_dir}/ay_live_model_fixture.c"
                "${live_asset_dir}/rig_wrapper.c"
                "${live_asset_dir}/wrap.c"
                "${CMAKE_SOURCE_DIR}/tools/hone/source_package/native_wedge_lut_candidate.c")
            target_add_binary_data(${COMPONENT_LIB} "ayatsuri/private/assets/live/hone_live_model.aynm" BINARY)
        endif()
        target_sources(${COMPONENT_LIB} PRIVATE ${live_sources})
        if(CONFIG_AYATSURI_COMPANION_NET_PROBE)
            target_sources(${COMPONENT_LIB} PRIVATE "ayatsuri/ayatsuri_companion_net_probe.c"
                "ayatsuri/ayatsuri_https_hw_profile.c")
            foreach(hook IN ITEMS sha_hal_set_mode sha_hal_hash_block sha_hal_hash_dma
                    aes_hal_transform_block aes_hal_transform_dma_start mpi_hal_start_op
                    hmac_hal_start ds_hal_start_sign esp_crypto_shared_gdma_start_axi_ahb
                    esp_crypto_sha_aes_lock_acquire esp_crypto_sha_aes_lock_release mbedtls_ssl_handshake
                    mbedtls_x509_crt_verify_restartable mbedtls_pk_verify_restartable
                    psa_generate_key psa_export_public_key psa_raw_key_agreement mbedtls_mpi_mul_mpi)
                target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${hook}")
            endforeach()
            if(CONFIG_AYATSURI_CERT_HEAP_TRACE)
                target_sources(${COMPONENT_LIB} PRIVATE "ayatsuri/ayatsuri_cert_heap_trace.c")
                target_link_libraries(${COMPONENT_LIB} PRIVATE idf::spi_flash)
                foreach(hook IN ITEMS multi_heap_malloc multi_heap_realloc multi_heap_aligned_alloc_offs)
                    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${hook}")
                endforeach()
            endif()
            if(CONFIG_AYATSURI_CERT_INV_SCRATCH)
                target_sources(${COMPONENT_LIB} PRIVATE "ayatsuri/ayatsuri_cert_inv_scratch.c")
                target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mbedtls_mpi_gcd_modinv_odd")
            endif()
            if(CONFIG_AYATSURI_P384_PROFILE)
                target_sources(${COMPONENT_LIB} PRIVATE "ayatsuri/ayatsuri_p384_profile.c"
                    "ayatsuri/ayatsuri_p384_vector.c")
                foreach(hook IN ITEMS mbedtls_ecdsa_verify mbedtls_ecp_muladd_restartable
                        mbedtls_mpi_add_mpi mbedtls_mpi_sub_mpi)
                    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${hook}")
                endforeach()
                if(NOT CONFIG_AYATSURI_CERT_INV_SCRATCH)
                    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mbedtls_mpi_gcd_modinv_odd")
                endif()
            endif()
            if(CONFIG_AYATSURI_SHA_DMA_PROBE)
                target_sources(${COMPONENT_LIB} PRIVATE "ayatsuri/ayatsuri_sha_dma_probe.c")
                target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=sha_hal_wait_idle")
            endif()
            if(CONFIG_AYATSURI_LCD_GDMA_PRIORITY)
                target_sources(${COMPONENT_LIB} PRIVATE "ayatsuri/ayatsuri_lcd_gdma_load.c")
            endif()
            if(CONFIG_AYATSURI_CHAT_STREAM_PROBE)
                set(chat_json "${live_asset_dir}/chat_json")
                target_sources(${COMPONENT_LIB} PRIVATE "ayatsuri/ayatsuri_chat_stream_probe.c" "${chat_json}/cJSON.c")
                target_include_directories(${COMPONENT_LIB} PRIVATE "${chat_json}")
                set_property(SOURCE "${chat_json}/cJSON.c" APPEND PROPERTY COMPILE_DEFINITIONS CJSON_NESTING_LIMIT=16)
            endif()
        endif()
        target_include_directories(${COMPONENT_LIB} PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}/ayatsuri"
            "${CMAKE_SOURCE_DIR}/tools/ayatsuri/provider"
            "${CMAKE_SOURCE_DIR}/tools/hone/source_package")
        set_property(SOURCE "ayatsuri/ayatsuri_pose_dma_probe.c" APPEND PROPERTY
            COMPILE_DEFINITIONS HONE_PIE_STRIP_COPY=1 AY_COMPANION_COMPACT_HISTORY=1)
        set_property(SOURCE ${live_sources} APPEND PROPERTY
            COMPILE_OPTIONS "-O2;-ffp-contract=off;-fno-fast-math;-fstack-usage;-fno-diagnostics-show-caret;-Wno-misleading-indentation")
    else()
        set(pose_dma_fixture "${CMAKE_CURRENT_LIST_DIR}/ayatsuri/private/assets/ay_pose_dma_fixture.h")
        if(NOT EXISTS "${pose_dma_fixture}")
            message(FATAL_ERROR "Pose DMA probe requires its authorized private fixture")
        endif()
    endif()
    target_sources(${COMPONENT_LIB} PRIVATE "ayatsuri/ayatsuri_pose_dma_probe.c")
    target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_SOURCE_DIR}/tools/hone/native_geometry")
    set_property(SOURCE "ayatsuri/ayatsuri_pose_dma_probe.c" APPEND PROPERTY
        COMPILE_OPTIONS "-O2;-ffp-contract=off;-fno-fast-math;-fstack-usage;-fno-diagnostics-show-caret;-Wno-misleading-indentation")
endif()
