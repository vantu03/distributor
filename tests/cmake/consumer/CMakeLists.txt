cmake_minimum_required(VERSION 3.24)
project(distributor_sdk_consumer LANGUAGES C CXX)

find_package(Distributor CONFIG REQUIRED)

add_executable(c_consumer main.c)
target_link_libraries(c_consumer PRIVATE Distributor::Distributor)
set_target_properties(c_consumer PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

# Notice: C++17 consumer (does NOT require C++26) using header-only SDK wrapper!
add_executable(cpp_consumer main.cpp)
target_link_libraries(cpp_consumer PRIVATE Distributor::Distributor)
set_target_properties(cpp_consumer PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
