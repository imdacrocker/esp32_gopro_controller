# Host-side unit tests (docs/design/camera-manager.md §23).
#
# Compiles the pure-logic firmware sources (no ESP-IDF headers) against Unity
# and runs them on the development host via CTest — completely independent of
# the ESP32 build. Unity is fetched and pinned by CMake, so the only host
# requirements are CMake, a C compiler, and network access at configure time.
#
#   cmake -S tests/host -B tests/host/build
#   cmake --build tests/host/build
#   ctest --test-dir tests/host/build --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(esp32_gopro_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
    unity
    GIT_REPOSITORY https://github.com/ThrowTheSwitch/Unity.git
    GIT_TAG        v2.6.1
)
FetchContent_MakeAvailable(unity)

set(REPO_ROOT     "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(CAM_CORE_DIR  "${REPO_ROOT}/components/cam_core")
set(CAM_CORE_INC  "${CAM_CORE_DIR}/include")
set(CAM_MGR_INC   "${REPO_ROOT}/apps/wireless/components/camera_manager_wireless/include")
set(GOPRO_DIR     "${REPO_ROOT}/components/gopro_model")
set(GOPRO_INC     "${GOPRO_DIR}/include")
set(OTA_IO_INC    "${REPO_ROOT}/components/ota_io/include")
set(OGP_HTTP_DIR  "${REPO_ROOT}/components/opengopro_http_api")
set(OGP_HTTP_INC  "${OGP_HTTP_DIR}/include")
set(GPC_HTTP_DIR  "${REPO_ROOT}/components/gpcontrol_http_api")
set(GPC_HTTP_INC  "${GPC_HTTP_DIR}/include")
# Wired-USB driver: cmdmap header + source live at the component root (internal,
# not under include/), so this test points directly at the component dir.
set(GOPRO_USB_DIR "${REPO_ROOT}/apps/wired/components/gopro_usb")

enable_testing()

# Each entry: <test-name> <test-source> <production-source...>
function(add_host_test name test_src)
    add_executable(${name} ${test_src} ${ARGN})
    target_include_directories(${name} PRIVATE
        "${CAM_CORE_INC}" "${CAM_MGR_INC}" "${GOPRO_INC}" "${OTA_IO_INC}"
        "${OGP_HTTP_INC}" "${GPC_HTTP_INC}")
    target_link_libraries(${name} PRIVATE unity)
    target_compile_options(${name} PRIVATE -Wall -Wextra)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

add_host_test(test_gopro_model
    "${CMAKE_CURRENT_SOURCE_DIR}/test_gopro_model.c"
    "${GOPRO_DIR}/gopro_model.c")

add_host_test(test_mismatch
    "${CMAKE_CURRENT_SOURCE_DIR}/test_mismatch.c"
    "${CAM_CORE_DIR}/mismatch.c")

add_host_test(test_reorder_validate
    "${CMAKE_CURRENT_SOURCE_DIR}/test_reorder_validate.c"
    "${CAM_CORE_DIR}/reorder_validate.c")

add_host_test(test_app_date_compare
    "${CMAKE_CURRENT_SOURCE_DIR}/test_app_date_compare.c"
    "${REPO_ROOT}/components/ota_io/app_date_compare.c")

add_host_test(test_opengopro_http_api
    "${CMAKE_CURRENT_SOURCE_DIR}/test_opengopro_http_api.c"
    "${OGP_HTTP_DIR}/control.c"
    "${OGP_HTTP_DIR}/query.c"
    "${OGP_HTTP_DIR}/settings.c")

add_host_test(test_gpcontrol_http_api
    "${CMAKE_CURRENT_SOURCE_DIR}/test_gpcontrol_http_api.c"
    "${GPC_HTTP_DIR}/control.c"
    "${GPC_HTTP_DIR}/query.c"
    "${GPC_HTTP_DIR}/settings.c")

add_host_test(test_gopro_usb_cmdmap
    "${CMAKE_CURRENT_SOURCE_DIR}/test_gopro_usb_cmdmap.c"
    "${GOPRO_USB_DIR}/gopro_usb_cmdmap.c")
# cmdmap.h sits at the gopro_usb component root, not in an include/ dir.
target_include_directories(test_gopro_usb_cmdmap PRIVATE "${GOPRO_USB_DIR}")
