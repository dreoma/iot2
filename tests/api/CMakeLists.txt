cmake_minimum_required(VERSION 3.20)

project(iot_api_tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(GTest REQUIRED)
find_package(CURL REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

enable_testing()

get_filename_component(
    PROJECT_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    ABSOLUTE
)

add_executable(api_tests
    main.cpp
    http_client.cpp
    api_tests.cpp
    ${PROJECT_ROOT}/common/crypto/encoder.cpp
)

target_link_libraries(api_tests PRIVATE
    GTest::gtest
    CURL::libcurl
    OpenSSL::Crypto
    nlohmann_json::nlohmann_json
)

target_include_directories(api_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_ROOT}/common/crypto
)

add_test(NAME api_tests COMMAND api_tests)

set_tests_properties(api_tests PROPERTIES
    WORKING_DIRECTORY "${PROJECT_ROOT}"
    LABELS integration
)

add_executable(unit_tests
    device_token_tests.cpp
    crypto_tests.cpp
    telemetry_query_tests.cpp
    notification_tests.cpp
    ${PROJECT_ROOT}/iot-core/src/services/NotificationService.cpp
    ${PROJECT_ROOT}/common/crypto/encoder.cpp
    ${PROJECT_ROOT}/common/crypto/decoder.cpp
)
target_include_directories(unit_tests PRIVATE
    ${PROJECT_ROOT}/common/crypto
    ${PROJECT_ROOT}/iot-core/src/routes
    ${PROJECT_ROOT}/iot-core/src
)
target_link_libraries(unit_tests PRIVATE GTest::gtest_main OpenSSL::Crypto Threads::Threads)
add_test(NAME unit_tests COMMAND unit_tests)
set_tests_properties(unit_tests PROPERTIES LABELS unit)
