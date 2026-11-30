cmake_minimum_required(VERSION 3.20)

project(iot_api_tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(GTest REQUIRED)
find_package(CURL REQUIRED)
find_package(OpenSSL REQUIRED)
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
)
