find_package(benchmark REQUIRED)

add_executable(core_bench core_bench.cpp)
target_link_libraries(core_bench PRIVATE benchmark::benchmark)
add_executable(core_latency core_latency.cpp)
target_link_libraries(core_latency PRIVATE me_hdr)

foreach(target core_bench core_latency)
  target_include_directories(${target} PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(${target} PRIVATE me_core)
endforeach()
