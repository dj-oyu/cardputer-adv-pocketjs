cmake_minimum_required(VERSION 3.22)
# quickjs-ng and kobako_guest are vendored under components/ (default search
# path, no EXTRA_COMPONENT_DIRS needed). Every app draws through Kasane
# (main/ui/kasane); the Rust UI core, its QuickJS binding and the rgb565
# renderer are no longer part of the image, so nothing is built out of the
# PocketJS (third-party) checkout that once lived in .cache/pocketjs.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(cardputer_kobako)
if(IDF_TARGET STREQUAL "esp32s3" AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # Prefer smaller instruction sequences when the Xtensa linker relaxes calls.
    idf_build_get_property(_kobako_elf EXECUTABLE)
    target_link_options(${_kobako_elf} PRIVATE "-Wl,--size-opt")
endif()
# lwIP's DNS and ARP tables (docs/platform/lwip-resource-review.md K3). No
# Kconfig for either and lwipopts.h leaves both to opt.h's #ifndef defaults
# (4 and 10), which only dns.c and etharp.c read. A station that asks for one
# NTP host and one HTTP host at a time, behind one gateway, needs 2 and 4:
# -552 B and -144 B of .bss.
idf_component_get_property(_lwip_lib lwip COMPONENT_LIB)
target_compile_definitions(${_lwip_lib} PRIVATE DNS_TABLE_SIZE=2 ARP_TABLE_SIZE=4)
if(CONFIG_AYATSURI_P384_G_TABLE)
    include("${CMAKE_SOURCE_DIR}/tools/ayatsuri/p384_table.cmake")
endif()
# Profile-guided QuickJS (docs/vm/qjs-pgo.md), off by default.
include("${CMAKE_SOURCE_DIR}/tools/pgo/qjs_pgo.cmake")
if(CONFIG_KOBAKO_QJS_PGO)
    kobako_qjs_pgo(use "${CMAKE_SOURCE_DIR}/tools/pgo/qjs")
endif()
add_custom_target(flash_budget ALL
    COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/check_flash.py" "${CMAKE_BINARY_DIR}/cardputer_kobako.bin"
    DEPENDS gen_project_binary VERBATIM)
# DRAM is the scarcer budget on a part with no PSRAM, and until this existed
# nobody was adding up what each capability took. Static only -- reading the
# device needs a serial port and a build must not want one -- and it writes
# nothing when a rebuild moved no memory, so the log is a list of the changes
# rather than of the builds.
add_custom_target(memory_log ALL
    COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/memlog.py"
            --map "${CMAKE_BINARY_DIR}/cardputer_kobako.map"
            --log "${CMAKE_BINARY_DIR}/memory.jsonl" --only-changes
    DEPENDS gen_project_binary VERBATIM)
# Stack accesses beyond the 1,020-byte reach of l32i/s32i: each costs 1-2 extra
# instructions (docs/perf/pie-simd.md 3.9). Report only for now, over main/'s
# objects; a function that gains far accesses against tools/frame_lint_baseline.txt
# is marked NEW or GREW.
add_custom_target(frame_lint ALL
    COMMAND "${PYTHON}" "${CMAKE_SOURCE_DIR}/tools/frame_lint.py"
            "--objdump=${CMAKE_OBJDUMP}" --far-only
            --baseline "${CMAKE_SOURCE_DIR}/tools/frame_lint_baseline.txt"
            "${CMAKE_BINARY_DIR}/esp-idf/main"
    DEPENDS gen_project_binary VERBATIM)
