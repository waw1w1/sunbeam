cmake_minimum_required(VERSION 3.20)

project(sunshine_tools)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT DEFINED CMAKE_CUDA_STANDARD)
    set(CMAKE_CUDA_STANDARD 17)
    set(CMAKE_CUDA_STANDARD_REQUIRED ON)
endif()

include_directories("${CMAKE_SOURCE_DIR}")
add_compile_options(${SUNSHINE_COMPILE_OPTIONS})

if(MINGW AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # These standalone utilities have no frame-processing hot path.
    add_compile_options("$<$<CONFIG:Release>:-Os;-ffunction-sections;-fdata-sections>")
    add_link_options("$<$<CONFIG:Release>:-s;-Wl,--gc-sections>")

    # A compatible LLD can also discard unused code from static libraries.
    # Keep the host on its normal linker (Qt and Windowsapp share import thunks).
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64")
        find_program(SUNSHINE_TOOLS_LLD NAMES ld.lld)
        if(EXISTS "${SUNSHINE_TOOLS_LLD}")
            include(CheckLinkerFlag)
            get_filename_component(_lld_dir "${SUNSHINE_TOOLS_LLD}" DIRECTORY)
            set(_lld_flags "-B${_lld_dir}/" -fuse-ld=lld -Wl,--icf=safe)
            check_linker_flag(CXX "${_lld_flags}" SUNSHINE_TOOLS_CAN_USE_LLD)
            if(SUNSHINE_TOOLS_CAN_USE_LLD)
                add_link_options("$<$<CONFIG:Release>:${_lld_flags}>")
            endif()
        endif()
    endif()
endif()

add_library(device_info_common STATIC
        "${CMAKE_SOURCE_DIR}/src/logging_sources.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/windows/utf_utils.cpp"
)
target_link_libraries(device_info_common PRIVATE Boost::log ${CMAKE_THREAD_LIBS_INIT})

add_executable(dxgi-info dxgi.cpp)
target_link_libraries(dxgi-info PRIVATE device_info_common dxgi dxguid)

add_executable(audio-info audio.cpp)
target_link_libraries(audio-info PRIVATE device_info_common ksuser ole32)

add_executable(sunshinesvc sunshinesvc.cpp)
target_link_libraries(sunshinesvc
        ${CMAKE_THREAD_LIBS_INIT}
        wtsapi32
        ${PLATFORM_LIBRARIES})

if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
    add_executable(sunshine-mtt-setup mtt_setup.cpp)
    target_compile_definitions(sunshine-mtt-setup PRIVATE UNICODE _UNICODE)
    target_link_libraries(sunshine-mtt-setup PRIVATE
            setupapi cfgmgr32 newdev crypt32 wintrust shell32 ole32 uuid advapi32 ktmw32)
    if(MINGW)
        target_link_options(sunshine-mtt-setup PRIVATE -municode)
    endif()
endif()
