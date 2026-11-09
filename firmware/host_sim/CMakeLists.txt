cmake_minimum_required(VERSION 3.20)
project(ai_bmc_host_sim C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(power_fsm STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../components/power_fsm/src/power_fsm.c
)
target_include_directories(power_fsm PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../components/power_fsm/include
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(power_fsm PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

add_library(ai_mlp STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../components/ai_mlp/src/ai_mlp.c
)
target_include_directories(ai_mlp PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../components/ai_mlp/include
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(ai_mlp PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

add_library(fpga_spi_proto STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../components/fpga_spi_proto/src/fpga_spi_proto.c
)
target_include_directories(fpga_spi_proto PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../components/fpga_spi_proto/include
)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(fpga_spi_proto PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

add_executable(test_power_fsm test_power_fsm.c)
target_link_libraries(test_power_fsm PRIVATE power_fsm)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_power_fsm PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

add_executable(test_ai_mlp test_ai_mlp.c)
target_link_libraries(test_ai_mlp PRIVATE ai_mlp m)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_ai_mlp PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

add_executable(test_fpga_spi_proto test_fpga_spi_proto.c)
target_link_libraries(test_fpga_spi_proto PRIVATE fpga_spi_proto ai_mlp m)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_fpga_spi_proto PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

add_executable(test_spi_stress
    test_spi_stress.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../../verification/spi_stress_test.c
)
target_include_directories(test_spi_stress PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../verification
)
target_link_libraries(test_spi_stress PRIVATE fpga_spi_proto ai_mlp m)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(test_spi_stress PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

add_executable(aibmc_sil sil_main.c)
target_link_libraries(aibmc_sil PRIVATE power_fsm)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(aibmc_sil PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

enable_testing()
add_test(NAME power_fsm_unit_tests COMMAND test_power_fsm)
add_test(NAME ai_mlp_unit_tests COMMAND test_ai_mlp)
add_test(NAME fpga_spi_proto_unit_tests COMMAND test_fpga_spi_proto)
add_test(NAME spi_stress_unit_tests COMMAND test_spi_stress)
