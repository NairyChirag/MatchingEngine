add_library(me_runtime STATIC ${PROJECT_SOURCE_DIR}/src/runtime/journal.cpp)
target_link_libraries(me_runtime PUBLIC me_core Threads::Threads)

add_library(me_server_lib STATIC gateway.cpp publisher.cpp server.cpp)
target_link_libraries(me_server_lib PUBLIC me_runtime)

add_executable(me_server main.cpp)
target_include_directories(me_server PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(me_server PRIVATE me_server_lib)
