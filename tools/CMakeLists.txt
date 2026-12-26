# Measurement tools (not shipped).
add_executable(gtascii-bench bench/main.cpp)
target_link_libraries(gtascii-bench PRIVATE av_server)
av_configure_executable(gtascii-bench)
