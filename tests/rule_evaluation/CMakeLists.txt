cmake_minimum_required(VERSION 3.20)
project(iot_rule_evaluation_tests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Drogon CONFIG REQUIRED)
find_package(GTest REQUIRED)
add_executable(rule_evaluation_tests rule_evaluation_tests.cpp
    ../../iot-core/src/repositories/rule_evaluation_repository.cpp
    ../../iot-core/src/repositories/rule_repository.cpp
    ../../iot-core/src/repositories/notification_delivery_repository.cpp
    ../../iot-core/src/services/RuleEvaluationService.cpp
    ../../iot-core/src/services/rule_engine.cpp
    ../../iot-core/src/services/NotificationService.cpp
    ../../iot-core/src/services/NotificationService_db.cpp)
target_include_directories(rule_evaluation_tests PRIVATE ../../iot-core/src)
target_compile_definitions(rule_evaluation_tests PRIVATE IOT_PROJECT_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../..")
target_link_libraries(rule_evaluation_tests PRIVATE Drogon::Drogon GTest::gtest_main)
enable_testing()
# Discovery must not execute a socket-using binary during the build.
add_test(NAME rule_evaluation_tests COMMAND rule_evaluation_tests)
