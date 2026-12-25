cmake_minimum_required(VERSION 3.22)
project(MatchingEngine VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ME_BUILD_TESTS "Build unit, differential and end-to-end tests" ON)
option(ME_BUILD_BENCH "Build benchmarks (needs Google Benchmark)" ON)
option(ME_BUILD_FUZZ "Build libFuzzer targets (needs Clang)" OFF)
option(ME_NATIVE "Compile for this machine's CPU" OFF)
set(ME_SANITIZE "" CACHE STRING "Value for -fsanitize=, e.g. address,undefined")
set(ME_DIFF_COMMANDS 200000 CACHE STRING "Commands per differential test profile")

find_package(Threads REQUIRED)

# Everything of ours is built with these; nothing else is.
add_library(me_options INTERFACE)
target_include_directories(me_options INTERFACE ${PROJECT_SOURCE_DIR}/src)
target_compile_options(me_options INTERFACE -Wall -Wextra -Werror -Wshadow -Wconversion
                                            -fno-omit-frame-pointer)
if(ME_NATIVE)
  target_compile_options(me_options INTERFACE -march=native)
endif()
if(ME_SANITIZE)
  target_compile_options(me_options INTERFACE -fsanitize=${ME_SANITIZE}
                                              -fno-sanitize-recover=all)
  target_link_options(me_options INTERFACE -fsanitize=${ME_SANITIZE})
endif()

# Header-only: the engine is a template over its event sink.
add_library(me_core INTERFACE)
target_link_libraries(me_core INTERFACE me_options)

if(EXISTS ${PROJECT_SOURCE_DIR}/src/server/CMakeLists.txt)
  add_subdirectory(src/server)
endif()
if(EXISTS ${PROJECT_SOURCE_DIR}/tools/CMakeLists.txt)
  add_subdirectory(tools)
endif()
if(ME_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
if(ME_BUILD_BENCH AND EXISTS ${PROJECT_SOURCE_DIR}/bench/CMakeLists.txt)
  add_subdirectory(bench)
endif()
if(ME_BUILD_FUZZ)
  add_subdirectory(fuzz)
endif()
