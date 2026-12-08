# Keep the upstream executable and license together, including for offline installations.
# go.mod is the single version pin for both the event worker and legacy timer.
set(_once_dir "${CMAKE_SOURCE_DIR}/tools/ddns-once")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_once_dir}/go.mod")
file(STRINGS "${_once_dir}/go.mod" _module_line REGEX "^require github.com/jeessy2/ddns-go/v6 v")
string(REGEX REPLACE "^.* v" "" DDNS_GO_VERSION "${_module_line}")
find_program(DDNS_GO_COMPILER NAMES go REQUIRED)
set(_once_arch amd64)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64")
    set(_ddns_arch arm64)
    set(_once_arch arm64)
    set(_ddns_hash e88c40a3e337951c82894eabb6b79165b5cf8ff5182baef1432003de39598a9a)
else()
    set(_ddns_arch x86_64)
    set(_ddns_hash 871ebbb85c8ef0f8ce0fbd285c76a73eea3757b52759ce696e44d0cf08af715d)
endif()
set(_ddns_zip "ddns-go_${DDNS_GO_VERSION}_windows_${_ddns_arch}.zip")
set(_ddns_tools "${CMAKE_BINARY_DIR}/tools")
set(_once_exe "${_ddns_tools}/ddns-once.exe")
add_custom_command(OUTPUT "${_once_exe}"
        COMMAND "${CMAKE_COMMAND}" -E env "GOOS=windows" "GOARCH=${_once_arch}" "CGO_ENABLED=0"
                "GOCACHE=${CMAKE_BINARY_DIR}/go-cache" "GOPATH=${CMAKE_BINARY_DIR}/go-path"
                "GOTOOLCHAIN=local" "GOENV=off"
                "${DDNS_GO_COMPILER}" build -mod=readonly -trimpath -buildvcs=false -ldflags=-s
                -o "${_once_exe}" .
        DEPENDS "${_once_dir}/go.mod" "${_once_dir}/go.sum" "${_once_dir}/main.go"
        WORKING_DIRECTORY "${_once_dir}" VERBATIM)
add_custom_target(ddns_once DEPENDS "${_once_exe}")
list(APPEND SUNSHINE_TARGET_DEPENDENCIES ddns_once)
install(FILES "${_once_exe}" DESTINATION tools COMPONENT application)
file(DOWNLOAD "https://github.com/jeessy2/ddns-go/releases/download/v${DDNS_GO_VERSION}/${_ddns_zip}"
        "${CMAKE_BINARY_DIR}/${_ddns_zip}" EXPECTED_HASH SHA256=${_ddns_hash} TLS_VERIFY ON)
file(ARCHIVE_EXTRACT INPUT "${CMAKE_BINARY_DIR}/${_ddns_zip}"
        DESTINATION "${CMAKE_BINARY_DIR}/ddns-go" PATTERNS ddns-go.exe LICENSE)
configure_file("${CMAKE_BINARY_DIR}/ddns-go/ddns-go.exe" "${_ddns_tools}/ddns-go.exe" COPYONLY)
configure_file("${CMAKE_BINARY_DIR}/ddns-go/LICENSE" "${_ddns_tools}/ddns-go-LICENSE.txt" COPYONLY)
install(FILES "${_ddns_tools}/ddns-go.exe" "${_ddns_tools}/ddns-go-LICENSE.txt"
        DESTINATION tools COMPONENT application)
set_source_files_properties("${CMAKE_SOURCE_DIR}/src/platform/windows/ddns.cpp"
        PROPERTIES COMPILE_DEFINITIONS "DDNS_GO_VERSION=\"${DDNS_GO_VERSION}\"")
