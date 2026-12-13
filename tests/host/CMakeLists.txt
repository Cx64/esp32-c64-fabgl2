cmake_minimum_required(VERSION 3.16)
project(esp32_c64_host_tests LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(MAIN_DIR "${CMAKE_CURRENT_LIST_DIR}/../../main")

add_executable(test_c64_host
    "${CMAKE_CURRENT_LIST_DIR}/test_main.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/host_stubs.cpp"
    "${MAIN_DIR}/c64.cpp"
    "${MAIN_DIR}/cpu.cpp"
    "${MAIN_DIR}/cia1.cpp"
    "${MAIN_DIR}/cia2.cpp"
    "${MAIN_DIR}/patches.cpp"
    "${MAIN_DIR}/pla.cpp"
    "${MAIN_DIR}/roms.cpp"
    "${MAIN_DIR}/util.cpp"
    "${MAIN_DIR}/vic.cpp"
    "${MAIN_DIR}/cartridge.cpp"
    "${MAIN_DIR}/savestate.cpp"
    "${MAIN_DIR}/screenshot.cpp"
    "${MAIN_DIR}/disk_writer.cpp"
    "${MAIN_DIR}/mouse_emu.cpp"
    "${MAIN_DIR}/gamepad_emu.cpp"
    "${MAIN_DIR}/kbd_layouts.cpp"
    "${MAIN_DIR}/reSID/reSID.cpp"
    "${MAIN_DIR}/reSID/sid.cpp"
    "${MAIN_DIR}/reSID/reSID/envelope.cc"
    "${MAIN_DIR}/reSID/reSID/extfilt.cc"
    "${MAIN_DIR}/reSID/reSID/filter.cc"
    "${MAIN_DIR}/reSID/reSID/pot.cc"
    "${MAIN_DIR}/reSID/reSID/sid.cc"
    "${MAIN_DIR}/reSID/reSID/version.cc"
    "${MAIN_DIR}/reSID/reSID/voice.cc"
    "${MAIN_DIR}/reSID/reSID/wave.cc"
    "${MAIN_DIR}/reSID/reSID/wave6581_PS_.cc"
    "${MAIN_DIR}/reSID/reSID/wave6581_PST.cc"
    "${MAIN_DIR}/reSID/reSID/wave6581_P_T.cc"
    "${MAIN_DIR}/reSID/reSID/wave6581__ST.cc"
    "${MAIN_DIR}/reSID/reSID/wave8580_PS_.cc"
    "${MAIN_DIR}/reSID/reSID/wave8580_PST.cc"
    "${MAIN_DIR}/reSID/reSID/wave8580_P_T.cc"
    "${MAIN_DIR}/reSID/reSID/wave8580__ST.cc"
)

target_include_directories(test_c64_host PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/stubs"
    "${CMAKE_CURRENT_LIST_DIR}"
    "${MAIN_DIR}"
    "${MAIN_DIR}/reSID"
    "${MAIN_DIR}/reSID/reSID"
)

target_compile_definitions(test_c64_host PRIVATE VERSION="0.19.2" C64_HOST_TEST=1)

target_compile_options(test_c64_host PRIVATE
    -O2
    -g
    -fsanitize=address,undefined
    -fno-omit-frame-pointer
    -fno-strict-aliasing
    -Wno-unused-parameter
    -Wno-unused-variable
    -Wno-unused-but-set-variable
    -Wno-unused-function
    -Wno-char-subscripts
    -Wno-sign-compare
)

target_link_options(test_c64_host PRIVATE
    -fsanitize=address,undefined
)

target_link_libraries(test_c64_host PRIVATE m)
