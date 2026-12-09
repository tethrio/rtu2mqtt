cmake_minimum_required(VERSION 3.16)
project(rtu2mqtt C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Werror -Wconversion -Wno-sign-conversion)
endif()

add_library(rtu2mqtt_core src/modbus_rtu.c src/flash_queue.c src/mqtt_min.c)
target_include_directories(rtu2mqtt_core PUBLIC include)

enable_testing()
add_executable(test_modbus tests/test_modbus.c)
target_link_libraries(test_modbus rtu2mqtt_core)
add_test(NAME modbus COMMAND test_modbus)

add_executable(test_flash_queue tests/test_flash_queue.c tests/sim_flash.c)
target_link_libraries(test_flash_queue rtu2mqtt_core)
add_test(NAME flash_queue COMMAND test_flash_queue)

add_executable(test_mqtt tests/test_mqtt.c)
target_link_libraries(test_mqtt rtu2mqtt_core)
add_test(NAME mqtt COMMAND test_mqtt)

if(UNIX)
  add_executable(rtu2mqtt-gw port/linux/gateway.c)
  target_link_libraries(rtu2mqtt-gw rtu2mqtt_core)
endif()
