# windows specific target definitions
set_target_properties(sunshine PROPERTIES LINK_SEARCH_START_STATIC 1)

# Avoid embedding the checkout path in runtime diagnostics from __FILE__ and source_location.
if(MINGW AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    foreach(host_tool sunshine audio-info dxgi-info)
        target_compile_options(${host_tool} PRIVATE
                "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.>")
    endforeach()
endif()

# The bundled archive registers hundreds of unrelated codecs through allcodecs.o.
# Rebuild just that upstream translation unit against its matching headers and config.
# Keep the distribution's encoders and CBS implementation byte-for-byte unchanged.
set(_ff_source "${CMAKE_SOURCE_DIR}/third-party/build-deps/third-party/FFmpeg/FFmpeg")
set(_ff_include "${FFMPEG_PREPARED_BINARIES}/include")
if(SUNSHINE_COMPACT_FFMPEG AND CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64"
        AND TARGET PkgConfig::SUNSHINE_BUNDLED_FFMPEG
        AND EXISTS "${_ff_source}/libavcodec/allcodecs.c" AND EXISTS "${_ff_include}/config.h")
    set(_ff_matches TRUE)
    foreach(header codec.h version.h version_major.h)
        file(SHA256 "${_ff_source}/libavcodec/${header}" _source_hash)
        file(SHA256 "${_ff_include}/libavcodec/${header}" _bundle_hash)
        if(NOT _source_hash STREQUAL _bundle_hash)
            set(_ff_matches FALSE)
        endif()
    endforeach()
    if(_ff_matches)
        set(_registry "${CMAKE_CURRENT_BINARY_DIR}/encoder-registry")
        set(_entries "")
        foreach(codec libx264 libx265 libsvtav1
                h264_amf hevc_amf av1_amf h264_mf hevc_mf av1_mf
                h264_nvenc hevc_nvenc av1_nvenc h264_qsv hevc_qsv av1_qsv)
            string(APPEND _entries "    &ff_${codec}_encoder,\n")
        endforeach()
        file(GENERATE OUTPUT "${_registry}/libavcodec/codec_list.c"
                CONTENT "static const FFCodec * const codec_list[] = {\n${_entries}    NULL\n};\n")
        add_library(sunshine_encoders OBJECT "${_ff_source}/libavcodec/allcodecs.c")
        target_include_directories(sunshine_encoders BEFORE PRIVATE "${_registry}" "${_ff_include}" "${_ff_source}")
        target_sources(sunshine PRIVATE $<TARGET_OBJECTS:sunshine_encoders>)
        list(APPEND SUNSHINE_TARGET_FILES $<TARGET_OBJECTS:sunshine_encoders>)
    else()
        message(STATUS "Using the full FFmpeg registry because source and bundle headers differ")
    endif()
endif()
find_package(ZLIB REQUIRED)
list(APPEND SUNSHINE_EXTERNAL_LIBRARIES ZLIB::ZLIB)
# MSYS2 supplies a static fast path for short, independently compressed desktop updates.
find_package(libdeflate CONFIG QUIET)
find_file(SUNSHINE_LIBDEFLATE_LICENSE NAMES COPYING PATH_SUFFIXES share/licenses/libdeflate)
if(TARGET libdeflate::libdeflate_static AND SUNSHINE_LIBDEFLATE_LICENSE)
    list(APPEND SUNSHINE_EXTERNAL_LIBRARIES libdeflate::libdeflate_static)
    list(APPEND SUNSHINE_DEFINITIONS SUNSHINE_LIBDEFLATE)
    install(FILES "${SUNSHINE_LIBDEFLATE_LICENSE}" DESTINATION tools
            RENAME libdeflate-LICENSE.txt COMPONENT application)
endif()
set(CMAKE_FIND_LIBRARY_SUFFIXES ".dll")
find_library(ZLIB ZLIB1)
list(APPEND SUNSHINE_EXTERNAL_LIBRARIES
        $<TARGET_OBJECTS:sunshine_rc_object>
        Windowsapp.lib
        Wtsapi32.lib
        version.lib)
