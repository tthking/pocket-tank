cmake_minimum_required(VERSION 3.22.1)
project(pockettank C)

set(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../..")
set(COMMON "${REPO_ROOT}/common")
set(LLM "${COMMON}/llm")
set(SIM "${REPO_ROOT}/sim")

set(TANK_CORE_SRCS
    "${COMMON}/tank.c"
    "${COMMON}/advisor.c"
    "${COMMON}/render.c"
    "${COMMON}/backgrounds.c"
    "${COMMON}/icons.c"
    "${COMMON}/vicons.c"
    "${COMMON}/icons4.c"
    "${COMMON}/progression.c"
    "${COMMON}/setup.c"
    "${COMMON}/audio.c"
    "${COMMON}/notice.c"
    "${COMMON}/sounds.c"
    "${COMMON}/battery.c"
    "${COMMON}/update.c"
    "${COMMON}/wifi_nets.c"
    "${COMMON}/advanced.c"
    "${COMMON}/shelf.c"
    "${COMMON}/boot_show.c"
    "${COMMON}/passport.c"
    "${COMMON}/link.c"
    "${COMMON}/tank_link.c"
    "${COMMON}/collection.c"
    "${COMMON}/gift.c"
    "${COMMON}/sdgift.c"
    "${COMMON}/swap.c"
    "${COMMON}/jelly.c"
    "${COMMON}/octo.c"
    "${COMMON}/octopus.c"
    "${COMMON}/school.c"
    "${COMMON}/piranha_spike.c"
    "${COMMON}/lib_thumbs.c"
    "${COMMON}/lib_pics.c"
    "${COMMON}/xt_notice.c"
)

set(LLM_SRCS
    "${LLM}/q4_model.c"
    "${LLM}/word_tok.c"
    "${LLM}/advisor_core.c"
)

set(PORT_SRCS
    "${SIM}/advisor_llm.c"
    "${SIM}/persist_port_sim.c"
    "${SIM}/net_port_sim.c"
    "android_bridge.c"
)

add_library(pockettank SHARED
    ${TANK_CORE_SRCS}
    ${LLM_SRCS}
    ${PORT_SRCS}
)

target_include_directories(pockettank PRIVATE
    "${COMMON}"
    "${LLM}"
    "${SIM}"
)

target_compile_definitions(pockettank PRIVATE
    _DEFAULT_SOURCE
    _GNU_SOURCE
    POCKET_TANK_NO_PIE
    PT_VERSION="0.4.4-android"
    SOUNDS_BIN="sounds.bin"
)

target_compile_options(pockettank PRIVATE
    -std=c11
    -O2
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-sign-compare
    -Wno-missing-field-initializers
)

set_source_files_properties(${LLM_SRCS} PROPERTIES
    COMPILE_OPTIONS "-O3;-ffast-math"
)

set_source_files_properties("${COMMON}/vicons.c" PROPERTIES
    COMPILE_OPTIONS "-fno-fast-math;-ffp-contract=off"
)

find_library(log-lib log)
find_library(jnigraphics-lib jnigraphics)

target_link_libraries(pockettank
    ${jnigraphics-lib}
    ${log-lib}
    m
)
