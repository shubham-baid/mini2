cmake_minimum_required(VERSION 3.16)
project(mini2 VERSION 0.1.0 LANGUAGES CXX)

find_package(Threads REQUIRED)
find_package(Protobuf CONFIG QUIET)
if(NOT Protobuf_FOUND)
    find_package(Protobuf REQUIRED) # Distribution packages may use FindProtobuf.
endif()
find_package(gRPC CONFIG REQUIRED)

set(DSM_PROTO_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${DSM_PROTO_DIR}")
add_custom_command(
    OUTPUT "${DSM_PROTO_DIR}/memory.pb.cc" "${DSM_PROTO_DIR}/memory.pb.h"
           "${DSM_PROTO_DIR}/memory.grpc.pb.cc" "${DSM_PROTO_DIR}/memory.grpc.pb.h"
    COMMAND protobuf::protoc
    ARGS "--proto_path=${CMAKE_CURRENT_SOURCE_DIR}/proto"
         "--cpp_out=${DSM_PROTO_DIR}" "--grpc_out=${DSM_PROTO_DIR}"
         --plugin=protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>
         "${CMAKE_CURRENT_SOURCE_DIR}/proto/memory.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/proto/memory.proto"
    VERBATIM)
add_library(dsm STATIC src/region_registry.cc src/node.cc src/grpc_peer.cc
    src/scheduling/memory_worker.cc
    src/scheduling/fair_queue.cc
    "${DSM_PROTO_DIR}/memory.pb.cc" "${DSM_PROTO_DIR}/memory.grpc.pb.cc")
add_library(dsm::dsm ALIAS dsm)
target_include_directories(dsm PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${DSM_PROTO_DIR}")
target_compile_features(dsm PUBLIC cxx_std_17)
set_target_properties(dsm PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(dsm PUBLIC Threads::Threads PRIVATE gRPC::grpc++ protobuf::libprotobuf)
if(MSVC)
    target_compile_options(dsm PRIVATE /W4 /permissive-)
else()
    target_compile_options(dsm PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(local_core_demo examples/local_core_demo.cc)
target_link_libraries(local_core_demo PRIVATE dsm::dsm)

add_executable(node_demo examples/node_demo.cc)
target_link_libraries(node_demo PRIVATE dsm::dsm)

add_executable(peer_demo examples/peer_demo.cc)
target_link_libraries(peer_demo PRIVATE dsm::dsm)

add_executable(async_demo examples/async_demo.cc)
target_link_libraries(async_demo PRIVATE dsm::dsm)

add_executable(scheduler_trace examples/scheduler_trace.cc)
target_include_directories(scheduler_trace PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(scheduler_trace PRIVATE dsm::dsm)

add_executable(dsm_bench bench/dsm_bench.cc)
target_link_libraries(dsm_bench PRIVATE dsm::dsm)

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_executable(region_registry_test tests/region_registry_test.cc)
    target_link_libraries(region_registry_test PRIVATE dsm::dsm)
    add_test(NAME region_registry COMMAND region_registry_test)
    set_tests_properties(region_registry PROPERTIES TIMEOUT 30)

    add_executable(node_test tests/node_test.cc)
    target_include_directories(node_test PRIVATE "${DSM_PROTO_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(node_test PRIVATE dsm::dsm gRPC::grpc++ protobuf::libprotobuf)
    add_test(NAME node COMMAND node_test)
    set_tests_properties(node PROPERTIES TIMEOUT 30)

    add_executable(failure_test tests/failure_test.cc)
    target_include_directories(failure_test PRIVATE "${DSM_PROTO_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(failure_test PRIVATE dsm::dsm gRPC::grpc++ protobuf::libprotobuf)
    add_test(NAME failure_handling COMMAND failure_test)
    set_tests_properties(failure_handling PROPERTIES TIMEOUT 30)

    add_executable(async_test tests/async_test.cc)
    target_include_directories(async_test PRIVATE "${DSM_PROTO_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(async_test PRIVATE dsm::dsm gRPC::grpc++ protobuf::libprotobuf)
    add_test(NAME async_operations COMMAND async_test)
    set_tests_properties(async_operations PROPERTIES TIMEOUT 30)

    add_executable(limits_test tests/limits_test.cc)
    target_include_directories(limits_test PRIVATE "${DSM_PROTO_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(limits_test PRIVATE dsm::dsm gRPC::grpc++ protobuf::libprotobuf)
    add_test(NAME limits_deadlines COMMAND limits_test)
    set_tests_properties(limits_deadlines PROPERTIES TIMEOUT 30)

    add_executable(scheduling_test tests/scheduling_test.cc)
    target_include_directories(scheduling_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(scheduling_test PRIVATE dsm::dsm)
    add_test(NAME scheduling_trace COMMAND scheduling_test)
    set_tests_properties(scheduling_trace PROPERTIES TIMEOUT 30)

    add_executable(worker_policy_test tests/worker_policy_test.cc)
    target_include_directories(worker_policy_test PRIVATE "${DSM_PROTO_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(worker_policy_test PRIVATE dsm::dsm gRPC::grpc++ protobuf::libprotobuf)
    add_test(NAME worker_policies COMMAND worker_policy_test)
    set_tests_properties(worker_policies PROPERTIES TIMEOUT 30)

    add_executable(metrics_test tests/metrics_test.cc)
    target_include_directories(metrics_test PRIVATE "${DSM_PROTO_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(metrics_test PRIVATE dsm::dsm gRPC::grpc++ protobuf::libprotobuf)
    add_test(NAME metrics COMMAND metrics_test)
    set_tests_properties(metrics PROPERTIES TIMEOUT 30)

    add_test(NAME benchmark_csv
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/benchmark_test.py"
                $<TARGET_FILE:dsm_bench>)
    set_tests_properties(benchmark_csv PROPERTIES TIMEOUT 180)

    add_test(NAME lan_benchmark_workflow
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/lan_benchmark_test.py"
                $<TARGET_FILE:dsm_bench>)
    set_tests_properties(lan_benchmark_workflow PROPERTIES TIMEOUT 45)

    add_test(NAME three_pc_benchmark_workflow
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/three_pc_benchmark_test.py"
                $<TARGET_FILE:dsm_bench>)
    set_tests_properties(three_pc_benchmark_workflow PROPERTIES TIMEOUT 45)

    add_test(NAME network_two_process
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/network_test.py"
                $<TARGET_FILE:peer_demo>)
    set_tests_properties(network_two_process PROPERTIES TIMEOUT 45)

    add_test(NAME async_two_process
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/async_network_test.py"
                $<TARGET_FILE:peer_demo> $<TARGET_FILE:async_demo>)
    set_tests_properties(async_two_process PROPERTIES TIMEOUT 30)

    foreach(policy IN ITEMS drr scrr)
        add_test(NAME async_operations_${policy} COMMAND async_test ${policy})
        add_test(NAME failure_handling_${policy} COMMAND failure_test ${policy})
        add_test(NAME limits_deadlines_${policy} COMMAND limits_test ${policy})
        set_tests_properties(async_operations_${policy} failure_handling_${policy}
            limits_deadlines_${policy} PROPERTIES TIMEOUT 30)
        add_test(NAME network_two_process_${policy}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/network_test.py"
                    $<TARGET_FILE:peer_demo> ${policy})
        set_tests_properties(network_two_process_${policy} PROPERTIES TIMEOUT 45)
        add_test(NAME async_two_process_${policy}
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/async_network_test.py"
                    $<TARGET_FILE:peer_demo> $<TARGET_FILE:async_demo> ${policy})
        set_tests_properties(async_two_process_${policy} PROPERTIES TIMEOUT 30)
    endforeach()
endif()
