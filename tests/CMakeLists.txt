find_package(GTest REQUIRED)
include(GoogleTest)

function(me_test name)
  add_executable(${name} ${ARGN})
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR})
  target_link_libraries(${name} PRIVATE me_core GTest::gtest GTest::gtest_main Threads::Threads)
  gtest_discover_tests(${name} DISCOVERY_TIMEOUT 60)
endfunction()

me_test(rules_test rules_test.cpp)
me_test(bitmap_test bitmap_test.cpp)
me_test(order_map_test order_map_test.cpp)
me_test(order_book_test order_book_test.cpp)
# This test replaces operator new to count allocations. Clang's ThreadSanitizer
# runtime defines the same functions, so the two cannot be linked together.
if(NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND ME_SANITIZE MATCHES "thread"))
  me_test(allocation_test allocation_test.cpp)
endif()

add_executable(differential_test differential_test.cpp)
target_include_directories(differential_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                                                     ${PROJECT_SOURCE_DIR})
target_link_libraries(differential_test PRIVATE me_core GTest::gtest GTest::gtest_main)
gtest_discover_tests(differential_test DISCOVERY_TIMEOUT 60
  PROPERTIES ENVIRONMENT "ME_DIFF_COMMANDS=${ME_DIFF_COMMANDS}" TIMEOUT 1800)

me_test(spsc_ring_test spsc_ring_test.cpp)
me_test(codec_test codec_test.cpp)
me_test(journal_test journal_test.cpp)
target_link_libraries(journal_test PRIVATE me_runtime)
me_test(server_test server_test.cpp)
target_link_libraries(server_test PRIVATE me_server_lib)

add_test(NAME golden_replay
  COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/golden/check.sh $<TARGET_FILE_DIR:replay>)
