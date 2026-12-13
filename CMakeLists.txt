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

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_executable(region_registry_test tests/region_registry_test.cc)
    target_link_libraries(region_registry_test PRIVATE dsm::dsm)
    add_test(NAME region_registry COMMAND region_registry_test)
    set_tests_properties(region_registry PROPERTIES TIMEOUT 30)

    add_executable(node_test tests/node_test.cc)
    target_include_directories(node_test PRIVATE "${DSM_PROTO_DIR}")
    target_link_libraries(node_test PRIVATE dsm::dsm gRPC::grpc++ protobuf::libprotobuf)
    add_test(NAME node COMMAND node_test)
    set_tests_properties(node PROPERTIES TIMEOUT 30)

    add_executable(failure_test tests/failure_test.cc)
    target_include_directories(failure_test PRIVATE "${DSM_PROTO_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(failure_test PRIVATE dsm::dsm gRPC::grpc++ protobuf::libprotobuf)
    add_test(NAME failure_handling COMMAND failure_test)
    set_tests_properties(failure_handling PROPERTIES TIMEOUT 30)

    add_test(NAME network_two_process
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/network_test.py"
                $<TARGET_FILE:peer_demo>)
    set_tests_properties(network_two_process PROPERTIES TIMEOUT 45)
endif()
