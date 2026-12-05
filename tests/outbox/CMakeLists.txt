cmake_minimum_required(VERSION 3.20)
project(iot_outbox_tests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Drogon CONFIG REQUIRED)
find_package(GTest REQUIRED)
find_package(CURL REQUIRED)
add_executable(outbox_tests outbox_tests.cpp
    ../../iot-core/src/repositories/rule_repository.cpp
    ../../iot-core/src/repositories/notification_delivery_repository.cpp
    ../../iot-core/src/services/NotificationService.cpp
    ../../iot-core/src/services/NotificationService_db.cpp)
target_include_directories(outbox_tests PRIVATE ../../iot-core/src)
target_compile_definitions(outbox_tests PRIVATE IOT_PROJECT_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../..")
target_link_libraries(outbox_tests PRIVATE Drogon::Drogon GTest::gtest_main)
enable_testing()
add_test(NAME outbox_tests COMMAND outbox_tests)
add_executable(notification_transport_tests smtp_tests.cpp
    ../../iot-core/src/notifications/EmailNotifier.cpp)
target_include_directories(notification_transport_tests PRIVATE ../../iot-core/src)
target_link_libraries(notification_transport_tests PRIVATE Drogon::Drogon CURL::libcurl GTest::gtest_main)
add_test(NAME notification_transport_tests COMMAND notification_transport_tests)
