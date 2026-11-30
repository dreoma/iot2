cmake_minimum_required(VERSION 3.20)
project(iot_postgres_tests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Drogon CONFIG REQUIRED)
find_package(GTest REQUIRED)
add_executable(repository_tests
    repository_tests.cpp
    ../../iot-core/src/repositories/telemetry_repository.cpp
)
target_include_directories(repository_tests PRIVATE ../../iot-core/src)
target_link_libraries(repository_tests PRIVATE Drogon::Drogon GTest::gtest_main)
enable_testing()
add_test(NAME repository_tests COMMAND repository_tests)

add_executable(user_repository_tests
    user_repository_tests.cpp
    ../../iot-core/src/repositories/user_repository.cpp
)
target_include_directories(user_repository_tests PRIVATE ../../iot-core/src)
target_link_libraries(user_repository_tests PRIVATE Drogon::Drogon GTest::gtest_main)
add_test(NAME user_repository_tests COMMAND user_repository_tests)
