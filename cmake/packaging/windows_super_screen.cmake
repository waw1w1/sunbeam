# Keep the Windows catalog and the files it signs byte-for-byte identical to the upstream release.
set(CPACK_PACKAGE_VENDOR "${SUNSHINE_PUBLISHER_NAME}")
set(MTT_DRIVER_ARCHIVE "${CMAKE_BINARY_DIR}/_deps/VirtualDisplayDriver-x86.Driver.Only.zip"
        CACHE FILEPATH "Location of the pinned Virtual Display Driver 25.7.23 release archive.")
set(_mtt_sha256 "e24210692b442b39af763536330ce78b423f19342b7a7792c26de3944e418b3a")
if(NOT EXISTS "${MTT_DRIVER_ARCHIVE}")
    set(_mtt_release "https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/download/25.7.23")
    file(DOWNLOAD
            "${_mtt_release}/VirtualDisplayDriver-x86.Driver.Only.zip"
            "${MTT_DRIVER_ARCHIVE}" EXPECTED_HASH "SHA256=${_mtt_sha256}" TLS_VERIFY ON)
endif()
file(SHA256 "${MTT_DRIVER_ARCHIVE}" _mtt_actual)
if(NOT _mtt_actual STREQUAL _mtt_sha256)
    message(FATAL_ERROR "The Virtual Display Driver archive does not match the signed release.")
endif()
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

# The signed VHF driver is supplied by the release builder, never fetched at install time.
set(SUNSHINE_VHF_PAYLOAD_DIR "" CACHE PATH "Directory containing the signed Vibeshine 2.18.9 VHF payload")
set(SUNSHINE_WIX_VHF "")
if(SUNSHINE_VHF_PAYLOAD_DIR)
    # Verify each signed driver component against the pinned offline release.
    function(check_vhf_payload suffix expected)
        set(path "${SUNSHINE_VHF_PAYLOAD_DIR}/VibeshineVhfGamepad${suffix}")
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
    set(SUNBEAM_VBCABLE_ARCHIVE "${CMAKE_BINARY_DIR}/_deps/${_vb_file}" CACHE FILEPATH "Original VB-CABLE Pack 46")
    set(_vb_hash "bc44e8974191a5a2427d6c979e2dab08dbb09925f3f435dfa2f0ba3e45b6eb90")
    if(NOT EXISTS "${SUNBEAM_VBCABLE_ARCHIVE}")
        file(DOWNLOAD "https://download.vb-audio.com/Download_CABLE/${_vb_file}" "${SUNBEAM_VBCABLE_ARCHIVE}"
                EXPECTED_HASH "SHA256=${_vb_hash}" TLS_VERIFY ON)
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SUNBEAM_VBCABLE_ARCHIVE}")
    file(SHA256 "${SUNBEAM_VBCABLE_ARCHIVE}" _vb_actual)
    if(NOT _vb_actual STREQUAL _vb_hash)
        message(FATAL_ERROR "Unexpected VB-CABLE archive. Use the original standard Pack 46.")
    endif()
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
    install(FILES "${SUNBEAM_VBCABLE_ARCHIVE}" DESTINATION "drivers/VB-CABLE" RENAME "${_vb_file}" COMPONENT application)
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
        COMMAND "${CMAKE_BINARY_DIR}/.wix/wix.exe" build -arch x64 -ext WixToolset.Bal.wixext
                -ext WixToolset.Util.wixext -out "${CPACK_PACKAGE_DIRECTORY}/Sunbeam-Windows-AMD64-SuperScreen-Setup.exe"
                "${CMAKE_BINARY_DIR}/super-screen-bundle.wxs"
        DEPENDS sunshine web-ui sunshine-mtt-setup audio-info dxgi-info sunshinesvc
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        VERBATIM)
