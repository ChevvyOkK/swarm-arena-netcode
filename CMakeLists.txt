cmake_minimum_required(VERSION 3.16)
project(swarm_arena_netcode LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(SA_SANITIZE "" CACHE STRING "Sanitizers: address,undefined or thread")

find_package(Threads REQUIRED)

file(GLOB_RECURSE SA_CORE_SOURCES CONFIGURE_DEPENDS
  src/common/*.cpp src/net/*.cpp src/server/*.cpp src/client/*.cpp)
list(FILTER SA_CORE_SOURCES EXCLUDE REGEX ".*/src/server/main\\.cpp$")

add_library(sa_core STATIC ${SA_CORE_SOURCES})
target_include_directories(sa_core PUBLIC src)
target_link_libraries(sa_core PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(sa_core PUBLIC ws2_32)
endif()

if(MSVC)
  target_compile_options(sa_core PUBLIC /W3 /EHsc /utf-8)
  target_compile_definitions(sa_core PUBLIC _CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS NOMINMAX)
else()
  target_compile_options(sa_core PUBLIC -Wall -Wextra -Wno-unused-parameter)
  if(SA_SANITIZE)
    target_compile_options(sa_core PUBLIC -fsanitize=${SA_SANITIZE} -fno-omit-frame-pointer -g)
    target_link_options(sa_core PUBLIC -fsanitize=${SA_SANITIZE})
  endif()
endif()

add_executable(swarm_server src/server/main.cpp)
target_link_libraries(swarm_server PRIVATE sa_core)

add_executable(swarm_trace tools/trace.cpp)
target_link_libraries(swarm_trace PRIVATE sa_core)

file(GLOB SA_TEST_SOURCES CONFIGURE_DEPENDS tests/*.cpp)
add_executable(sa_tests ${SA_TEST_SOURCES})
target_link_libraries(sa_tests PRIVATE sa_core)

if(EXISTS ${CMAKE_SOURCE_DIR}/tools/bench.cpp)
  add_executable(swarm_bench tools/bench.cpp)
  target_link_libraries(swarm_bench PRIVATE sa_core)
endif()

enable_testing()
add_test(NAME unit COMMAND sa_tests --exclude integ_)
add_test(NAME integration COMMAND sa_tests --filter integ_)
