# MGPU Bridge - Cross-Adapter Bridge, Milestone 0 (Gate P0)
#
# Target: nvngx.dll_mgpu_bridge.addon64  (a ReShade 64-bit add-on, API 20)
# LR179: built under its deployed name - no rename after building.
#
# The .addon64 extension REPLACES .dll - the output is NOT
# mgpu_bridge.addon64.dll. ReShade loads *.addon64 files; a file with the
# wrong name goes green in CI and silently never loads on the rig. CI
# verifies the exact output name for this reason.

cmake_minimum_required(VERSION 3.21)

project(mgpu_bridge CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Source list follows the closed manifest (P0_RECORD.md, section 01):
# T2 adds diag/adapter, T3 adds worker/gpu1_context. runtime_probe lands
# with its own task; assets/ is deployed by hand and never compiled.
# LR117: the add-on's Windows version information (Explorer: hover / Properties >
# Details), from src/version.h.
if(WIN32)
    enable_language(RC)
    set(MGPU_RC_SOURCES src/mgpu_bridge.rc)
endif()
add_library(mgpu_bridge SHARED
    ${MGPU_RC_SOURCES}
    src/dllmain.cpp
    src/diag.cpp
    src/dred.cpp
    src/adapter.cpp
    src/adapter_selection.cpp
    src/worker.cpp
    src/gpu1_context.cpp
    src/nr_compat.cpp
    # P9.1: the lateral acquisition probe. Self-contained - it holds every
    # ReShade event callback the probe needs and nothing else, so
    # gpu1_context.cpp keeps its rule of holding no ReShade types and is
    # not touched by this feature at all.
    src/probe.cpp
    # R101: the calibrator. Reads the parameter block the game already hands
    # DLSS every frame, so acquisition stops being inferred. Self-contained
    # like probe.cpp - it holds the import-table interception and the reader
    # and nothing else, so neither gpu1_context nor probe gains a dependency.
    src/calibrator.cpp
    # R108: the idle screen. Draws with scissored clears only - no shader,
    # no font file, no ImGui - so it renders in exactly the situation where
    # nothing else can: an empty reshade-shaders folder.
    src/screen.cpp
    # SL1: the Streamline interposer probe. Self-contained like the three
    # above - it holds no ReShade types and no gpu1_context types, every
    # interface arrives as a void*, and the whole instrument is one
    # documented QueryInterface. No new link library: version.dll is
    # resolved at run time, the way d3dcompiler_47 already is.
    src/sl_probe.cpp
    # SLT1: the Streamline tag tap. Self-contained like the four above - no
    # ReShade type, no gpu1_context type, no Streamline header and no link
    # library; every Streamline struct is read by byte offset, and every
    # offset is quoted from the public header beside it. OFF unless
    # SLTags= is set in mgpu.ini, so this source compiles into every build
    # and touches nothing in any of them until it is asked for.
    src/sl_tags.cpp
    # 0.3.1 backport (R227). DX11 transport-hop probe, OFF unless Dx11Probe=1.
    # Holds no ReShade type and no gpu1_context type; nothing on GPU 1.
    src/dx11_probe.cpp
    # 0.3.1 backport (R227). The DX11 producer, OFF unless DX11=1 and only
    # ever called from a D3D11 game device; owns a D3D12 device on the game
    # adapter and feeds the existing stream producer. No ReShade type.
    src/dx11_producer.cpp
    # 0.3.1 backport (R253). Motion-vector census for D3D11 titles.
    # Observe-only, OFF unless MVecCensus=1; registers its own ReShade events.
    src/mvec_census.cpp
    # 0.3.1 backport (R279). TexCensus=1 instrument, off by default.
    src/tex_census.cpp
    # 0.3.1 backport (R280). The virtual velocity target for D3D12 titles
    # without an NGX contract; inert on a title that initialises NGX.
    src/mvec_extract.cpp
    # 0.3.1 backport (R208). Optional FP16 input to DLSS-NR, OFF unless
    # NRInput16=4. Holds no gpu1_context type.
    src/nr16.cpp
    src/nr_blend.cpp
    # TC1: temporal stabilisation of the NR output, OFF unless TemporalStab=1/2.
    # Holds no gpu1_context type.
    src/tstab.cpp
    # GD1 (LR277): the depth map from the game's own DLSS call, DepthGrabFromDLSS: 2 = automatic (default), 1, 0 = off.
    src/depth_grab.cpp
    # LR138 (VF1): NVIDIA Video Frame Generation (Maxine VFX SDK, loaded at run time;
    # nothing of NVIDIA's is linked or shipped). FrameGen=5 / VFGFallback=1, OFF by default.
    src/vfg.cpp
    src/vfg_hud.cpp
    # NE1: neural rendering on 1 of every N frames (NrInterval, 1 = every frame).
    # Holds no gpu1_context type.
    src/nrreuse.cpp
    # CP1: CPU cost of the per-frame paths, OFF unless CpuProfile=1.
    src/cpuprof.cpp
    # HK1: hotkeys by polling (no RegisterHotKey), rebindable in the panel.
    src/hotkeys.cpp
    # SS1/VR1/BM1: screenshots, video recording (Media Foundation, loaded at
    # run time), frame-time benchmark. BM2: input replay for the benchmark.
    src/capture.cpp
    src/replay.cpp
    src/framewarp.cpp
    # HD1: HDR output (SDR to HDR10 on the neural card).
    src/hdr.cpp
    # GT1: the neural card's busy time from GPU timestamps (dynamic resolution).
    src/gputime.cpp
    src/dllid.cpp
    src/hookprobe.cpp
    src/gamepresent.cpp
    src/tray.cpp
    src/crashlog.cpp
    # ED1 (LR183): the early neural device (EarlyNeuralDevice=auto|0|1).
    src/early_dev.cpp
    # OF1 (LR187): MVec=estimated, motion estimated from colour on the neural card.
    src/flow_est.cpp
    # SHC (LR220): the shader disk cache (ShaderCache=1).
    src/shader_cache.cpp
    # SH1: a one-time report of how Steam's overlay hooks Present.
    src/steam_hooks.cpp
    src/scaler.cpp
    src/cursormap.cpp
    src/live_panel.cpp
    # SR1 (LR212): the stall recorder, OFF unless StallLog=1.
    src/stall.cpp
    # FL1 (LR241): the flight recorder (FlightRecorder=1).
    src/flight_rec.cpp
)

# PDB1 (LR216): Release builds also write a PDB beside the add-on, so a crash's
# module offsets (the [MGPU][CR1] lines) can be resolved to source. /Zi does not
# change the generated code; /DEBUG would switch the linker to /OPT:NOREF and
# /OPT:NOICF, so REF and ICF are restated to keep the binary the same.
if(MSVC)
    target_compile_options(mgpu_bridge PRIVATE $<$<CONFIG:Release>:/Zi>)
    target_link_options(mgpu_bridge PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>)
endif()

target_include_directories(mgpu_bridge PRIVATE
    "ext/reshade/include"
)

# ---------------------------------------------------------------------------
# P7.1. The overlay panel's only dependency: two ImGui headers.
#
# "ext/reshade/deps/imgui" used to be listed above and did nothing, because CMake
# silently ignores an include directory that does not exist and __has_include
# then just says no - which is how a correct-looking CMakeLists edit produced no
# change at all in the log. ext/reshade is created by CI from the pinned SHA and
# is not in the repo, so nothing was ever there to find.
#
# We do not vendor ReShade and we compile no ImGui source. reshade.hpp supplies
# the whole ImGui API as a table of function pointers the ReShade runtime fills
# in at register_addon time; imgui.h is needed only for the declarations,
# IMGUI_VERSION_NUM and the struct layouts. So the dependency is imgui.h +
# imconfig.h, fetched into the BUILD tree - no submodule, no build step, and
# nothing third-party committed to this repo.
#
# The version is not negotiable: reshade_overlay.hpp #errors on anything but
# 19250 (ImGui 1.92.5), because the function table is a version-numbered struct
# of raw pointers and a near-miss is a silent ABI mismatch. 3912b3d9 is the
# commit ReShade 18deaa52de0c425a78b329e9cb3c497281cd00ec pins at deps/imgui.
#
# If the fetch fails the build still succeeds - it logs NO OVERLAY PANEL IN THIS
# BUILD and the CTRL+ALT+F8/F9/F11 hotkeys remain the control. The configure
# output below says which of the two you are getting, BEFORE you build.
set(MGPU_IMGUI_SHA "3912b3d9a9c1b3f17431aebafd86d2f40ee6e59c")
set(MGPU_IMGUI_DIR "${CMAKE_BINARY_DIR}/ext/imgui")
foreach(_h imgui.h imconfig.h)
    if(NOT EXISTS "${MGPU_IMGUI_DIR}/${_h}")
        file(DOWNLOAD
             "https://raw.githubusercontent.com/ocornut/imgui/${MGPU_IMGUI_SHA}/${_h}"
             "${MGPU_IMGUI_DIR}/${_h}"
             STATUS _mgpu_dl TLS_VERIFY ON)
        list(GET _mgpu_dl 0 _mgpu_code)
        if(NOT _mgpu_code EQUAL 0)
            list(GET _mgpu_dl 1 _mgpu_msg)
            message(WARNING "MGPU: could not fetch ${_h} (${_mgpu_msg}) - building without the overlay panel.")
            file(REMOVE "${MGPU_IMGUI_DIR}/${_h}")
        endif()
    endif()
endforeach()

if(EXISTS "${MGPU_IMGUI_DIR}/imgui.h" AND EXISTS "${MGPU_IMGUI_DIR}/imconfig.h")
    target_include_directories(mgpu_bridge PRIVATE "${MGPU_IMGUI_DIR}")
    message(STATUS "MGPU: overlay panel ENABLED - ImGui headers at ${MGPU_IMGUI_DIR}")
else()
    message(STATUS "MGPU: overlay panel DISABLED - no ImGui headers; hotkeys only.")
endif()
# ---------------------------------------------------------------------------

set_target_properties(mgpu_bridge PROPERTIES
    PREFIX ""
    # LR179: the deployed name straight from the build (it was renamed by hand
    # or by CI). The name must contain "nvngx.dll" - see ARCHITECTURE.md.
    OUTPUT_NAME "nvngx.dll_mgpu_bridge"
    SUFFIX ".addon64"
    # $<1:...> suppresses the per-configuration subdirectory that
    # multi-config generators (including "Visual Studio 17 2022", which
    # CI uses) would otherwise append to RUNTIME_OUTPUT_DIRECTORY: the
    # output is build/nvngx.dll_mgpu_bridge.addon64, not build/Release/...
    # CI locates the artifact by name regardless; this makes the stated
    # path true.
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}>"
)

target_include_directories(mgpu_bridge PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    # CI creates ext/reshade/ from crosire/reshade at the pinned SHA
    # (see .github/workflows/build.yml and VENDOR_LOCK.md).
    ${CMAKE_CURRENT_SOURCE_DIR}/ext/reshade
)

target_compile_definitions(mgpu_bridge PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    UNICODE
    _UNICODE
    # 0.3.1 backport: some games ship an msvcp140.dll older than 14.40 in
    # their folder and the process loads that copy. VS 2022 17.10+ made
    # std::mutex's constructor constexpr; such a build crashes at its first
    # mutex use (0xC0000005) against the old runtime. Microsoft's documented
    # switch for exactly that case.
    _DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR
)

# PR1: the release build. ON = quiet log (warnings, errors and a few setup
# lines; everything with DetailedLog=1) and no developer probes in the panel.
# OFF = the diagnostic build. tools/make_production.py turns it on.
option(MGPU_PRODUCTION "Release build: quiet log, no developer probes" ON)
if(MGPU_PRODUCTION)
    target_compile_definitions(mgpu_bridge PRIVATE MGPU_PRODUCTION=1)
endif()

# dxgi: factory + EnumAdapters1 (T2). d3d12: the private device (T3).
target_link_libraries(mgpu_bridge PRIVATE
    dxgi
    d3d12
    # DL1: SHA-256 and file version of nvngx_dlssnr.dll
    version
    # V49/V51: the ghost mode. DirectComposition, and D3D11 solely to name an
    # adapter to it - nothing is ever drawn with the D3D11 device. Both are
    # also declared with #pragma comment(lib, ...) inside gpu1_context.cpp, so
    # a build made from src/* without this file still links.
    dcomp
    d3d11
    # SS1/VR1: WIC for PNG, the Media Foundation GUIDs (a static library -
    # mfplat/mfreadwrite themselves are loaded at run time).
    windowscodecs
    mfuuid
    ole32
    shell32
)

# P0: warnings visible, not fatal. A compile error costs the same round
# trip as a logic error and teaches less - keep the first-try bar low.
target_compile_options(mgpu_bridge PRIVATE /W3)



option(MGPU_BUILD_TESTS "Build CPU-only adapter policy tests" OFF)
if(MGPU_BUILD_TESTS)
    enable_testing()
    add_executable(mgpu_adapter_selection_test
        tests/adapter_selection_test.cpp
        src/adapter_selection.cpp
    )
    target_include_directories(mgpu_adapter_selection_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    add_test(NAME mgpu_adapter_selection_test
             COMMAND mgpu_adapter_selection_test)
    # ED1 (LR183): early neural device decisions (portable).
    add_executable(mgpu_early_dev_logic_test tests/early_dev_logic_test.cpp)
    target_include_directories(mgpu_early_dev_logic_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_early_dev_logic_test COMMAND mgpu_early_dev_logic_test)
    # OF1 (LR188): the motion estimator's CPU twin on synthetic frames.
    add_executable(mgpu_flow_ref_test tests/flow_ref_test.cpp)
    target_include_directories(mgpu_flow_ref_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_flow_ref_test COMMAND mgpu_flow_ref_test)
    # SO2: the Steam overlay guard's decisions (portable; also builds with g++/clang).
    add_executable(mgpu_steam_guard_test tests/steam_guard_test.cpp)
    target_include_directories(mgpu_steam_guard_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_steam_guard_test COMMAND mgpu_steam_guard_test)
    # FC1: the even frame clock against simulated games (portable).
    add_executable(mgpu_fg_clock_test tests/fg_clock_test.cpp)
    target_include_directories(mgpu_fg_clock_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_fg_clock_test COMMAND mgpu_fg_clock_test)

    add_executable(mgpu_fsr_chain_test tests/fsr_chain_test.cpp)
    target_include_directories(mgpu_fsr_chain_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_fsr_chain_test COMMAND mgpu_fsr_chain_test)
    # NB3: NR / FG-stage timestamp ranges, sample-to-scale attribution and the NR time budget.
    add_executable(mgpu_nb_logic_test tests/nb_logic_test.cpp)
    target_include_directories(mgpu_nb_logic_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_nb_logic_test COMMAND mgpu_nb_logic_test)
    # SF1: failed queue waits / signals, shutdown timeouts, device removal
    add_executable(mgpu_gpu_safety_test tests/gpu_safety_test.cpp)
    target_include_directories(mgpu_gpu_safety_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_gpu_safety_test COMMAND mgpu_gpu_safety_test)
    # EX1 (IN90): the game-closing rule and the device-reference ledger.
    add_executable(mgpu_exit_detect_test tests/exit_detect_test.cpp)
    target_include_directories(mgpu_exit_detect_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_exit_detect_test COMMAND mgpu_exit_detect_test)
    # LR247 (SA2): when a finished frame is announced to the second card.
    add_executable(mgpu_send_sooner_test tests/send_sooner_test.cpp)
    target_include_directories(mgpu_send_sooner_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_send_sooner_test COMMAND mgpu_send_sooner_test)
    find_package(Threads REQUIRED)
    # LR264 (LM1): a mid-frame copy at the moment the next ring slot is handed over.
    add_executable(mgpu_lane_mark_test tests/lane_mark_test.cpp)
    target_include_directories(mgpu_lane_mark_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(mgpu_lane_mark_test PRIVATE Threads::Threads)
    add_test(NAME mgpu_lane_mark_test COMMAND mgpu_lane_mark_test)
    # LR263 (HK17): hotkeys kept from a game that reads raw input.
    add_executable(mgpu_hotkey_hold_test tests/hotkey_hold_test.cpp)
    target_include_directories(mgpu_hotkey_hold_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_hotkey_hold_test COMMAND mgpu_hotkey_hold_test)
    # LR262 (CG1): the vector copy and the HUD-less copy do not keep each other out.
    add_executable(mgpu_copy_gate_test tests/copy_gate_test.cpp)
    target_include_directories(mgpu_copy_gate_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(mgpu_copy_gate_test PRIVATE Threads::Threads)
    add_test(NAME mgpu_copy_gate_test COMMAND mgpu_copy_gate_test)
    # LR260 (HG1): when DLSS 5 starts afresh.
    add_executable(mgpu_history_gate_test tests/history_gate_test.cpp)
    target_include_directories(mgpu_history_gate_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_history_gate_test COMMAND mgpu_history_gate_test)

    # BL1 (LR273): which part of DLSS 5's change is added to the game's picture.
    add_executable(mgpu_nr_blend_test tests/nr_blend_test.cpp)
    target_include_directories(mgpu_nr_blend_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_nr_blend_test COMMAND mgpu_nr_blend_test)
    # NX1/NX2 (LR274): what is kept when a D3D11 game with its own DLSS closes.
    add_executable(mgpu_close11_test tests/close11_test.cpp)
    target_include_directories(mgpu_close11_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_close11_test COMMAND mgpu_close11_test)
    add_executable(mgpu_menu_rest_test tests/menu_rest_test.cpp)
    target_include_directories(mgpu_menu_rest_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_menu_rest_test COMMAND mgpu_menu_rest_test)

    add_executable(mgpu_queue_trim_test tests/queue_trim_test.cpp)
    target_include_directories(mgpu_queue_trim_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_queue_trim_test COMMAND mgpu_queue_trim_test)
    # LR267 (DD1): the depth direction the game announces.
    add_executable(mgpu_depth_dir_test tests/depth_dir_test.cpp)
    target_include_directories(mgpu_depth_dir_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_depth_dir_test COMMAND mgpu_depth_dir_test)
    # LR271: one key set in mgpu.ini, and never a file over the limit.
    add_executable(mgpu_ini_edit_test tests/ini_edit_test.cpp)
    target_include_directories(mgpu_ini_edit_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_ini_edit_test COMMAND mgpu_ini_edit_test)
    # LR271: the pattern lab's reading of the frame pacing lines (the lab is not in every tree).
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/AtomicPatternLab/lab_pacing.hpp" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/lab_pacing_test.cpp")
        add_executable(mgpu_lab_pacing_test tests/lab_pacing_test.cpp)
        target_compile_definitions(mgpu_lab_pacing_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_include_directories(mgpu_lab_pacing_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tools/AtomicPatternLab")
        add_test(NAME mgpu_lab_pacing_test COMMAND mgpu_lab_pacing_test)
    endif()
    # LR258 (SA7): SendSooner in D3D11 games, measured and chosen.
    add_executable(mgpu_sooner_governor_test tests/sooner_governor_test.cpp)
    target_include_directories(mgpu_sooner_governor_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_sooner_governor_test COMMAND mgpu_sooner_governor_test)
    # LR256 (SE2): taking the picture away after a stop.
    add_executable(mgpu_stop_policy_test tests/stop_policy_test.cpp)
    target_include_directories(mgpu_stop_policy_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_stop_policy_test COMMAND mgpu_stop_policy_test)
    # LR252 (FW6): the scene time of a shown frame.
    add_executable(mgpu_scene_time_test tests/scene_time_test.cpp)
    target_include_directories(mgpu_scene_time_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_scene_time_test COMMAND mgpu_scene_time_test)
    # LR250 (SK1): what the seal in a frame's slot says, and what may be shown.
    add_executable(mgpu_seal_check_test tests/seal_check_test.cpp)
    target_include_directories(mgpu_seal_check_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_seal_check_test COMMAND mgpu_seal_check_test)
    # LR1 (LR97): following a vector / depth size or format change in play.
    add_executable(mgpu_vector_hold_test tests/vector_hold_test.cpp)
    target_include_directories(mgpu_vector_hold_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_vector_hold_test COMMAND mgpu_vector_hold_test)
    add_executable(mgpu_live_resize_test tests/live_resize_test.cpp)
    target_include_directories(mgpu_live_resize_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_live_resize_test COMMAND mgpu_live_resize_test)
    # LR100: worker-thread start / stop rules and concurrent stress models.
    find_package(Threads REQUIRED)
    add_executable(mgpu_thread_life_test tests/thread_life_test.cpp)
    target_include_directories(mgpu_thread_life_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(mgpu_thread_life_test PRIVATE Threads::Threads)
    add_test(NAME mgpu_thread_life_test COMMAND mgpu_thread_life_test)
    # LR106: when input replay stops (overlay, Esc without a hook, mouse).
    add_executable(mgpu_replay_rules_test tests/replay_rules_test.cpp)
    target_include_directories(mgpu_replay_rules_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_replay_rules_test COMMAND mgpu_replay_rules_test)
    # NE1: which frames are neural-rendered and which reuse the last one.
    add_executable(mgpu_nr_interval_test tests/nr_interval_test.cpp)
    target_include_directories(mgpu_nr_interval_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_nr_interval_test COMMAND mgpu_nr_interval_test)
    # LR111: the motion-vector extractor's submit sequence under fault injection.
    add_executable(mgpu_mvec_sync_test tests/mvec_sync_test.cpp)
    target_include_directories(mgpu_mvec_sync_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_mvec_sync_test COMMAND mgpu_mvec_sync_test)
    # LR112: the foveated rectangle (all FovNR modes, the screen-area slider).
    add_executable(mgpu_fov_region_test tests/fov_region_test.cpp)
    target_include_directories(mgpu_fov_region_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_fov_region_test COMMAND mgpu_fov_region_test)
    # LR117: version.h's tag, numbers and file version agree.
    add_executable(mgpu_version_test tests/version_test.cpp)
    target_include_directories(mgpu_version_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_version_test COMMAND mgpu_version_test)
    # LR122: predictive frame transport (PredictSend) in a producer/bus/consumer simulation
    add_executable(mgpu_predict_send_test tests/predict_send_test.cpp)
    add_test(NAME mgpu_predict_send_test COMMAND mgpu_predict_send_test)
    # LR125 (FP1): the first in-between frame on the timetable
    add_executable(mgpu_fg_first_test tests/fg_first_test.cpp)
    target_include_directories(mgpu_fg_first_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_fg_first_test COMMAND mgpu_fg_first_test)
    # LR128 (FP5): per-slot screen trim
    add_executable(mgpu_fg_trim_test tests/fg_trim_test.cpp)
    target_include_directories(mgpu_fg_trim_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_fg_trim_test COMMAND mgpu_fg_trim_test)
    # LR131 (PD1): the pacing probe's arithmetic
    add_executable(mgpu_pace_probe_test tests/pace_probe_test.cpp)
    target_include_directories(mgpu_pace_probe_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_pace_probe_test COMMAND mgpu_pace_probe_test)
    # LR136 (GL1): the last in-between frame's advance
    add_executable(mgpu_gen_last_adv_test tests/gen_last_adv_test.cpp)
    target_include_directories(mgpu_gen_last_adv_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_gen_last_adv_test COMMAND mgpu_gen_last_adv_test)
    add_executable(mgpu_dr9_test tests/dr9_test.cpp)
    target_include_directories(mgpu_dr9_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_dr9_test COMMAND mgpu_dr9_test)
    add_executable(mgpu_vfg_fallback_test tests/vfg_fallback_test.cpp)
    target_include_directories(mgpu_vfg_fallback_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_vfg_fallback_test COMMAND mgpu_vfg_fallback_test)
    # LR139 (VF3): VFG's ownership and teardown rules (owned worker, coalescing, bounded
    # release, keep, poison, shutdown during preparation).
    find_package(Threads REQUIRED)
    add_executable(mgpu_vfg_life_test tests/vfg_life_test.cpp)
    target_include_directories(mgpu_vfg_life_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(mgpu_vfg_life_test PRIVATE Threads::Threads)
    add_test(NAME mgpu_vfg_life_test COMMAND mgpu_vfg_life_test)
    # LR149: when the HUD-keep mask's per-pixel history may be trusted
    add_executable(mgpu_vfg_hud_hist_test tests/vfg_hud_hist_test.cpp)
    add_test(NAME mgpu_vfg_hud_hist_test COMMAND mgpu_vfg_hud_hist_test)
    # LR153 (CAD1): when a new frame's copy may start, and how long it may be held
    add_executable(mgpu_copy_after_draw_test tests/copy_after_draw_test.cpp)
    target_include_directories(mgpu_copy_after_draw_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_copy_after_draw_test COMMAND mgpu_copy_after_draw_test)
    # LR154 (GW1): where the game's own window goes
    add_executable(mgpu_game_window_away_test tests/game_window_away_test.cpp)
    target_include_directories(mgpu_game_window_away_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_game_window_away_test COMMAND mgpu_game_window_away_test)
    # LR156-psc2 (PS2): where the hand-off timing comes from (portable).
    add_executable(mgpu_pace_source_test tests/pace_source_test.cpp)
    target_include_directories(mgpu_pace_source_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_pace_source_test COMMAND mgpu_pace_source_test)
    # SHC (LR220): the shader disk cache's key and file format.
    add_executable(mgpu_shader_cache_test tests/shader_cache_test.cpp)
    target_include_directories(mgpu_shader_cache_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_shader_cache_test COMMAND mgpu_shader_cache_test)
    # LV1 / BR2 (LR224): which ReShade runtime may be called, and which chain is the bridge's.
    add_executable(mgpu_live_runtimes_test tests/live_runtimes_test.cpp)
    target_include_directories(mgpu_live_runtimes_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(mgpu_live_runtimes_test PRIVATE Threads::Threads)
    add_test(NAME mgpu_live_runtimes_test COMMAND mgpu_live_runtimes_test)
    # NI1 (LR222): when NVIDIA's runtime may be started early.
    add_executable(mgpu_nr_early_test tests/nr_early_test.cpp)
    target_include_directories(mgpu_nr_early_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_nr_early_test COMMAND mgpu_nr_early_test)
    # FE1 (LR221): when an AMD context made ahead of time may be used.
    add_executable(mgpu_fg_early_test tests/fg_early_test.cpp)
    target_include_directories(mgpu_fg_early_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_fg_early_test COMMAND mgpu_fg_early_test)
    # RB1: the ring made on its own thread - who owns and frees it, whoever wins the race.
    add_executable(mgpu_ring_job_test tests/ring_job_test.cpp)
    target_include_directories(mgpu_ring_job_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    find_package(Threads)
    target_link_libraries(mgpu_ring_job_test PRIVATE Threads::Threads)
    add_test(NAME mgpu_ring_job_test COMMAND mgpu_ring_job_test)
    # LR158: failure injection for HC1 (partial submission) and RG1 (ring-check measurement).
    add_executable(mgpu_hc_rg_policy_test tests/hc_rg_policy_test.cpp)
    target_include_directories(mgpu_hc_rg_policy_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_hc_rg_policy_test COMMAND mgpu_hc_rg_policy_test)
    add_executable(mgpu_dx11_start_test tests/dx11_start_test.cpp)   # LR229: which D3D11 chain is the game
    target_include_directories(mgpu_dx11_start_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_dx11_start_test COMMAND mgpu_dx11_start_test)
    add_executable(mgpu_mv_source_test tests/mv_source_test.cpp)   # LR231: the motion vector line in the HUD
    target_include_directories(mgpu_mv_source_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_mv_source_test COMMAND mgpu_mv_source_test)
    add_executable(mgpu_ngx_targets_test tests/ngx_targets_test.cpp)   # LR230: one hook per NVIDIA function address
    target_include_directories(mgpu_ngx_targets_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(mgpu_ngx_targets_test PRIVATE Threads::Threads)
    add_test(NAME mgpu_ngx_targets_test COMMAND mgpu_ngx_targets_test)
    add_executable(mgpu_lp_policy_test tests/lp_policy_test.cpp)   # LR168: RingLargePages decisions
    target_include_directories(mgpu_lp_policy_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(mgpu_lp_policy_test PRIVATE Threads::Threads)
    add_test(NAME mgpu_lp_policy_test COMMAND mgpu_lp_policy_test)
    # LR139 (VF3): vfg_abi.hpp against NVIDIA's own headers (not in this repository).
    # cmake -DMGPU_VFG_ABI_CUDA_INCLUDE=<CUDA include> -DMGPU_VFG_ABI_SDK_INCLUDE=<VFX SDK nvvfx\include>
    #       [-DMGPU_VFG_ABI_FEATURE_INCLUDE=<features\nvvfxvideoframegeneration\include>]
    if(MGPU_VFG_ABI_CUDA_INCLUDE AND MGPU_VFG_ABI_SDK_INCLUDE)
        add_executable(mgpu_vfg_abi_check tests/vfg_abi_check.cpp)
        target_include_directories(mgpu_vfg_abi_check PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${MGPU_VFG_ABI_CUDA_INCLUDE}" "${MGPU_VFG_ABI_SDK_INCLUDE}")
        if(MGPU_VFG_ABI_FEATURE_INCLUDE)
            target_include_directories(mgpu_vfg_abi_check PRIVATE "${MGPU_VFG_ABI_FEATURE_INCLUDE}")
            target_compile_definitions(mgpu_vfg_abi_check PRIVATE MGPU_VFG_FEATURE_HEADER)
        endif()
        add_test(NAME mgpu_vfg_abi_check COMMAND mgpu_vfg_abi_check)
    endif()
    set_tests_properties(mgpu_thread_life_test PROPERTIES TIMEOUT 60)   # a deadlock fails, never stalls
    # SF2: the real teardown drain on a real D3D12 device (WARP). Windows only.
    if(WIN32)
        add_executable(mgpu_d3d12_drain_itest tests/d3d12_drain_itest.cpp)
        target_include_directories(mgpu_d3d12_drain_itest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_link_libraries(mgpu_d3d12_drain_itest PRIVATE d3d12 dxgi)
        add_test(NAME mgpu_d3d12_drain_itest COMMAND mgpu_d3d12_drain_itest)
        # LR111: the same submit sequence on a real WARP device (stall, failures, removal).
        add_executable(mgpu_mvec_sync_itest tests/mvec_sync_itest.cpp)
        target_include_directories(mgpu_mvec_sync_itest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_link_libraries(mgpu_mvec_sync_itest PRIVATE d3d12 dxgi)
        add_test(NAME mgpu_mvec_sync_itest COMMAND mgpu_mvec_sync_itest)
        set_tests_properties(mgpu_mvec_sync_itest PROPERTIES TIMEOUT 120)   # a blocking wait fails, never stalls
    endif()
endif()

# RG4: isolated experimental ring-transfer benchmark, not shipped by default.
option(MGPU_BUILD_RING_LAB "Build standalone RingLab diagnostic" OFF)
if(MGPU_BUILD_RING_LAB AND WIN32)
    add_subdirectory(tools/ring_lab)
endif()
if(MGPU_BUILD_TESTS)
    add_executable(mgpu_ring_lab_layout_test tests/ring_lab_layout_test.cpp)
    target_include_directories(mgpu_ring_lab_layout_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_ring_lab_layout_test COMMAND mgpu_ring_lab_layout_test)
    add_executable(mgpu_ini_duplicate_test tests/ini_duplicate_test.cpp)   # LR278: every key once in the shipped files
    add_test(NAME mgpu_ini_duplicate_test COMMAND mgpu_ini_duplicate_test "${CMAKE_CURRENT_SOURCE_DIR}")
    add_executable(mgpu_depth_source_test tests/depth_source_test.cpp)   # LR277: DepthGrabFromDLSS rules
    target_include_directories(mgpu_depth_source_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_depth_source_test COMMAND mgpu_depth_source_test)
    add_executable(mgpu_depth_small_test tests/depth_small_test.cpp)   # LR239: SmallDepth rules
    target_include_directories(mgpu_depth_small_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_depth_small_test COMMAND mgpu_depth_small_test)
    add_executable(mgpu_flight_test tests/flight_test.cpp)   # LR241: the flight recorder's ring and verdicts
    target_include_directories(mgpu_flight_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    find_package(Threads REQUIRED)
    target_link_libraries(mgpu_flight_test PRIVATE Threads::Threads)
    add_test(NAME mgpu_flight_test COMMAND mgpu_flight_test)
    add_executable(mgpu_adaptive_ring_policy_test tests/adaptive_ring_policy_test.cpp)
    target_include_directories(mgpu_adaptive_ring_policy_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME mgpu_adaptive_ring_policy_test COMMAND mgpu_adaptive_ring_policy_test)
endif()
