# WIX Packaging
# see options at: https://cmake.org/cmake/help/latest/cpack_gen/wix.html

# find dotnet
find_program(DOTNET_EXECUTABLE dotnet HINTS "C:/Program Files/dotnet")

if(NOT DOTNET_EXECUTABLE)
    if(SUNSHINE_PACKAGE_SUPER_SCREEN)
        message(FATAL_ERROR "The Super Screen installer requires .NET for WiX 4.")
    endif()
    message(WARNING "Dotnet executable not found, skipping WiX packaging.")
    return()
endif()

set(CPACK_WIX_VERSION 4)
# Compress the embedded MSI cabinet before Burn packages the MSI and drivers.
list(APPEND CPACK_WIX_BUILD_EXTRA_FLAGS -dcl high)
set(WIX_VERSION 4.0.4)
set(WIX_UI_VERSION 4.0.4)  # extension versioning is independent of the WiX version
set(WIX_BUILD_PARENT_DIRECTORY "${CMAKE_BINARY_DIR}/wix_packaging")

# Download and install WiX tools locally in the build directory
set(WIX_TOOL_PATH "${CMAKE_BINARY_DIR}/.wix")
file(MAKE_DIRECTORY ${WIX_TOOL_PATH})

if(NOT EXISTS "${WIX_TOOL_PATH}/.store/wix/${WIX_VERSION}" OR NOT EXISTS "${WIX_TOOL_PATH}/wix.exe")
    execute_process(COMMAND "${DOTNET_EXECUTABLE}" tool install
                    --tool-path "${WIX_TOOL_PATH}" wix --version "${WIX_VERSION}"
            COMMAND_ERROR_IS_FATAL ANY)
endif()

# Keep repeated configurations independent of NuGet once the pinned extensions are present.
set(_wix_extensions WixToolset.UI.wixext WixToolset.Util.wixext)
if(SUNSHINE_PACKAGE_SUPER_SCREEN)
    list(APPEND _wix_extensions WixToolset.Bal.wixext)
endif()
foreach(extension IN LISTS _wix_extensions)
    if(NOT EXISTS "${WIX_TOOL_PATH}/extensions/${extension}/${WIX_UI_VERSION}/wixext4/${extension}.dll")
        execute_process(COMMAND "${WIX_TOOL_PATH}/wix" extension add "${extension}/${WIX_UI_VERSION}"
                WORKING_DIRECTORY "${CMAKE_BINARY_DIR}" COMMAND_ERROR_IS_FATAL ANY)
    endif()
endforeach()

# Set WiX-specific variables
set(CPACK_WIX_ROOT "${WIX_TOOL_PATH}")
set(CPACK_WIX_UPGRADE_GUID "512A3D1B-BE16-401B-A0D1-59BBA3942FB8")

# Installer metadata
set(CPACK_WIX_HELP_LINK "https://docs.lizardbyte.dev/projects/sunshine/latest/md_docs_2getting__started.html")
set(CPACK_WIX_PRODUCT_ICON "${SUNSHINE_ICON_PATH}")
set(CPACK_WIX_PRODUCT_URL "${CMAKE_PROJECT_HOMEPAGE_URL}")
set(CPACK_WIX_PROGRAM_MENU_FOLDER "LizardByte")
# Force package files to replace existing files when switching between release
# and PR builds, regardless of their embedded file versions.
# https://learn.microsoft.com/en-us/windows/win32/msi/reinstallmode
set(CPACK_WIX_PROPERTY_REINSTALLMODE "amus")

set(CPACK_WIX_EXTENSIONS
        "WixToolset.UI.wixext"
        "WixToolset.Util.wixext"
)

message(STATUS "cpack package directory: ${CPACK_PACKAGE_DIRECTORY}")

# copy custom wxs files to the build directory
file(COPY "${CMAKE_CURRENT_LIST_DIR}/wix_resources/"
        DESTINATION "${WIX_BUILD_PARENT_DIRECTORY}/")
set(SUNSHINE_WIX_INSTALL_AFTER InstallFiles)
set(SUNSHINE_WIX_DRIVER_ACTIONS "")
if(SUNSHINE_PACKAGE_SUPER_SCREEN)
    set(SUNSHINE_WIX_INSTALL_AFTER MttInstall)
    set(SUNSHINE_WIX_DRIVER_ACTIONS "<?include super-screen.wxi?>")
endif()
configure_file("${CMAKE_CURRENT_LIST_DIR}/wix_resources/sunshine-installer.wxs"
        "${WIX_BUILD_PARENT_DIRECTORY}/sunshine-installer.wxs" @ONLY)

set(CPACK_WIX_EXTRA_SOURCES "${WIX_BUILD_PARENT_DIRECTORY}/sunshine-installer.wxs")
set(CPACK_WIX_PATCH_FILE "${WIX_BUILD_PARENT_DIRECTORY}/patch.xml")
# CPack's default WiX template blocks downgrades. Sunshine users commonly switch
# between release and PR builds, so allow any build to replace the installed one.
# https://docs.firegiant.com/wix/schema/wxs/majorupgrade/#allowdowngrades
set(CPACK_WIX_TEMPLATE "${WIX_BUILD_PARENT_DIRECTORY}/wix.template.in")

# Copy root LICENSE and rename to have .txt extension
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_BINARY_DIR}/LICENSE.txt")
configure_file("${CMAKE_SOURCE_DIR}/LICENSE" "${CPACK_RESOURCE_FILE_LICENSE}" COPYONLY)

# https://cmake.org/cmake/help/latest/cpack_gen/wix.html#variable:CPACK_WIX_ARCHITECTURE
if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64")
    set(CPACK_WIX_ARCHITECTURE "arm64")
else()
    set(CPACK_WIX_ARCHITECTURE "x64")
endif()
