set(CPACK_PACKAGE_VENDOR "${SUNSHINE_PUBLISHER_NAME}")

# Never replace a user-supplied file with a download. The release builder verifies
# the original archives and embeds the driver files for offline installation.
function(sunbeam_driver_archive variable filename url sha256)
    set(cache_path "${CMAKE_BINARY_DIR}/_deps/${filename}")
    set(${variable} "${cache_path}" CACHE FILEPATH "Original ${filename} release")
    set(path "${${variable}}")
    if(NOT EXISTS "${path}")
        if(NOT path STREQUAL cache_path)
            message(FATAL_ERROR "Missing ${variable} archive: ${path}")
        endif()
        # A cancelled download must not look like a complete archive on the next configure.
        file(DOWNLOAD "${url}/${filename}" "${path}.part" EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON)
        file(RENAME "${path}.part" "${path}")
    endif()
    file(SHA256 "${path}" actual)
    if(NOT actual STREQUAL sha256)
        message(FATAL_ERROR "Unexpected ${filename}. Set ${variable} to the original release archive.")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
endfunction()

sunbeam_driver_archive(MTT_DRIVER_ARCHIVE VirtualDisplayDriver-x86.Driver.Only.zip
        "https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/download/25.7.23"
        e24210692b442b39af763536330ce78b423f19342b7a7792c26de3944e418b3a)
set(_mtt_payload "${CMAKE_BINARY_DIR}/_deps/mtt-25.7.23")
file(ARCHIVE_EXTRACT  # cmake-lint: disable=E1126
        INPUT "${MTT_DRIVER_ARCHIVE}" DESTINATION "${_mtt_payload}")
set(MTT_PAYLOAD_DIR "${_mtt_payload}/VirtualDisplayDriver")
set(MTT_LICENSE "${CMAKE_CURRENT_LIST_DIR}/MttVDD-LICENSE.txt")
install(FILES "${MTT_PAYLOAD_DIR}/MttVDD.inf" "${MTT_PAYLOAD_DIR}/MttVDD.dll"
        "${MTT_PAYLOAD_DIR}/mttvdd.cat" "${MTT_PAYLOAD_DIR}/vdd_settings.xml"
        DESTINATION "drivers/MttVDD" COMPONENT application)
install(FILES "${MTT_LICENSE}" DESTINATION "drivers/MttVDD" RENAME LICENSE.txt COMPONENT application)
install(TARGETS sunshine-mtt-setup RUNTIME DESTINATION "tools" COMPONENT application)

# Keep existing offline payload directories usable. A clean release build can
# extract the four signed files directly from the original installer without running it.
option(SUNBEAM_PACKAGE_VHF "Include the shared Vibeshine keyboard and mouse driver" OFF)
set(SUNSHINE_VHF_PAYLOAD_DIR "" CACHE PATH "Directory containing the signed Vibeshine 2.18.9 VHF payload")
set(_extract_vhf OFF)
if(SUNBEAM_PACKAGE_VHF AND NOT SUNSHINE_VHF_PAYLOAD_DIR)
    sunbeam_driver_archive(SUNBEAM_VHF_ARCHIVE VibeshineSetup-v2.18.9.exe
            "https://github.com/Nonary/vibeshine/releases/download/2.18.9"
            42311feeabc52a0db072bf333e56cf7070eadfdc49f9783c8e33519acb32362a)
    find_program(SUNBEAM_BSDTAR NAMES bsdtar REQUIRED)
    set(_extract_vhf ON)
    set(SUNSHINE_VHF_PAYLOAD_DIR "${CMAKE_BINARY_DIR}/_deps/vhf-2.18.9")
    file(MAKE_DIRECTORY "${SUNSHINE_VHF_PAYLOAD_DIR}")
endif()

set(SUNSHINE_WIX_VHF "")
if(SUNSHINE_VHF_PAYLOAD_DIR)
    # Verify each signed driver component against the pinned offline release.
    function(check_vhf_payload suffix expected)
        set(name "VibeshineVhfGamepad${suffix}")
        set(path "${SUNSHINE_VHF_PAYLOAD_DIR}/${name}")
        if(_extract_vhf)
            # Stop after the pinned member. The installer contains other streams after these files.
            execute_process(COMMAND "${SUNBEAM_BSDTAR}" -qxOf "${SUNBEAM_VHF_ARCHIVE}" "CM_FH_*_${name}"
                    OUTPUT_FILE "${path}" COMMAND_ERROR_IS_FATAL ANY)
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
        file(SHA256 "${path}" actual)
        if(NOT actual STREQUAL expected)
            message(FATAL_ERROR "Unexpected VHF payload: ${path}")
        endif()
    endfunction()
    check_vhf_payload(".cat" "2db8370b5f40c1fddce3c03f072bdc5ec31a909f8d968add0f20e1773d37c0c1")
    check_vhf_payload(".dll" "d5075fc7f74e9c7ebe6abc46b4db9a6ae690885315ea9538ec3610891dbc676b")
    check_vhf_payload(".inf" "01fe8a807b0f19c8b10854d24ccd0d46c5320a1705c16a3c44b0c304dbdcf48d")
    check_vhf_payload("DeviceSetup.exe" "2550b5003cbf1d3f70ab45a17e4323c58db35cd151a400208bd4514c441ac9bb")
    file(READ "${lvg_SOURCE_DIR}/LICENSE" vhf_license)
    file(WRITE "${CMAKE_BINARY_DIR}/ThirdParty-VHF.txt"
            "Nonary/libvirtualgamepad v0.1.0-beta.10\n"
            "https://github.com/Nonary/libvirtualgamepad/tree/5a3e4d222dd0b87556d4c564eb58b450ab579fb0\n"
            "Vibeshine 2.18.9 VHF driver 0.1.0.92 and device setup utility\n\n${vhf_license}")
    set(SUNSHINE_WIX_VHF "<?define IncludeVhf = 1?>")
endif()

# Keep the complete, unmodified standard VB-CABLE package. The paid variants are not redistributable.
option(SUNBEAM_PACKAGE_VBCABLE "Include the shared VB-CABLE microphone driver in the offline bundle" ON)
set(SUNBEAM_WIX_MIC "")
set(VBCABLE_PAYLOADS "")
if(SUNBEAM_PACKAGE_VBCABLE)
    set(_vb_file "VBCABLE_Driver_Pack46.zip")
    sunbeam_driver_archive(SUNBEAM_VBCABLE_ARCHIVE "${_vb_file}" "https://download.vb-audio.com/Download_CABLE"
            bc44e8974191a5a2427d6c979e2dab08dbb09925f3f435dfa2f0ba3e45b6eb90)
    set(VBCABLE_DIR "${CMAKE_BINARY_DIR}/_deps/vbcable-46")
    file(ARCHIVE_EXTRACT  # cmake-lint: disable=E1126
            INPUT "${SUNBEAM_VBCABLE_ARCHIVE}" DESTINATION "${VBCABLE_DIR}")
    # Use only members of the verified archive, excluding unrelated local files.
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar tf "${SUNBEAM_VBCABLE_ARCHIVE}"
            OUTPUT_VARIABLE _vb_members OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    string(REPLACE "\n" ";" _vb_members "${_vb_members}")
    foreach(member IN LISTS _vb_members)
        if(NOT member STREQUAL "VBCABLE_Setup_x64.exe")
            string(APPEND VBCABLE_PAYLOADS "        <Payload SourceFile=\"${VBCABLE_DIR}/${member}\" />\n")
        endif()
    endforeach()
    install(FILES "${SUNBEAM_VBCABLE_ARCHIVE}" DESTINATION "drivers/VB-CABLE"
            RENAME "${_vb_file}" COMPONENT application)
    install(FILES "${CMAKE_CURRENT_LIST_DIR}/VB-CABLE.txt" "${VBCABLE_DIR}/readme.txt"
            DESTINATION "drivers/VB-CABLE" COMPONENT application)
    set(SUNBEAM_WIX_MIC "<?define IncludeMicrophone = 1?>")
endif()

configure_file("${CMAKE_CURRENT_LIST_DIR}/wix_resources/super-screen-bundle.wxs.in"
        "${CMAKE_BINARY_DIR}/super-screen-bundle.wxs" @ONLY)
add_custom_target(super-screen-installer
        COMMENT "Package Sunbeam and the signed x64 virtual display driver"
        COMMAND "${CMAKE_CPACK_COMMAND}" -G WIX -D CPACK_PACKAGE_FILE_NAME=Sunshine-SuperScreen
                -D "CPACK_PACKAGE_VERSION=${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${PROJECT_VERSION_PATCH}"
        COMMAND "${CMAKE_BINARY_DIR}/.wix/wix.exe" build -arch x64 -dcl high -ext WixToolset.Bal.wixext
                -ext WixToolset.Util.wixext
                -out "${CPACK_PACKAGE_DIRECTORY}/Sunbeam-Windows-AMD64-SuperScreen-Setup.exe"
                "${CMAKE_BINARY_DIR}/super-screen-bundle.wxs"
        DEPENDS sunshine web-ui sunshine-mtt-setup audio-info dxgi-info sunshinesvc
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        VERBATIM)
