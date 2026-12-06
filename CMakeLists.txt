cmake_minimum_required(VERSION 3.16)
project(swarm_arena_netcode LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(SA_SANITIZE "" CACHE STRING "Sanitizers: address,undefined or thread")
option(SA_FUZZ_PACKETS "Build the packet decoder fuzz target with Clang" OFF)

if(EMSCRIPTEN)
  # The browser demo is single-threaded (see web/demo.cpp); only sa_core and the demo are built.
  add_library(Threads::Threads INTERFACE IMPORTED)
else()
  find_package(Threads REQUIRED)
endif()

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

if(EMSCRIPTEN)
  add_executable(swarm web/demo.cpp)
  target_link_libraries(swarm PRIVATE sa_core)
  set_target_properties(swarm PROPERTIES SUFFIX ".js")
  target_link_options(swarm PRIVATE -O2 -sMODULARIZE=1 -sEXPORT_NAME=SwarmModule -sENVIRONMENT=web
    -sALLOW_MEMORY_GROWTH=1 -sSINGLE_FILE=1 -sEXPORTED_RUNTIME_METHODS=HEAPF32 -sFILESYSTEM=0)
  return()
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

if(SA_FUZZ_PACKETS)
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR MSVC)
    message(FATAL_ERROR "SA_FUZZ_PACKETS requires Clang with libFuzzer")
  endif()
  add_executable(swarm_fuzz_seeds tests/fuzz/seeds.cpp)
  target_link_libraries(swarm_fuzz_seeds PRIVATE sa_core)

  add_executable(swarm_packet_fuzz tests/fuzz/packets.cpp
    src/common/protocol.cpp src/common/snapshot.cpp src/net/connection.cpp)
  target_include_directories(swarm_packet_fuzz PRIVATE src)
  target_compile_options(swarm_packet_fuzz PRIVATE
    -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  target_link_options(swarm_packet_fuzz PRIVATE -fsanitize=address,undefined)
  if(MINGW)
    # LLVM-MinGW supplies libFuzzer, but its driver rejects -fsanitize=fuzzer.
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -print-resource-dir
      OUTPUT_VARIABLE clang_resource OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE resource_rc)
    set(fuzzer_runtime "${clang_resource}/lib/windows/libclang_rt.fuzzer-x86_64.a")
    if(NOT resource_rc EQUAL 0 OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|x86_64)$"
        OR NOT EXISTS "${fuzzer_runtime}")
      message(FATAL_ERROR "On MinGW use the x64 LLVM-MinGW toolchain with libFuzzer")
    endif()
    target_compile_options(swarm_packet_fuzz PRIVATE
      -fsanitize-coverage=inline-8bit-counters,pc-table,trace-cmp)
    target_link_libraries(swarm_packet_fuzz PRIVATE "${fuzzer_runtime}" dbghelp psapi)
  else()
    target_compile_options(swarm_packet_fuzz PRIVATE -fsanitize=fuzzer)
    target_link_options(swarm_packet_fuzz PRIVATE -fsanitize=fuzzer)
  endif()
endif()
