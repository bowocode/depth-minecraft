add_executable(dm-cli main.cpp)
target_link_libraries(dm-cli PRIVATE depthanything)
target_include_directories(dm-cli PRIVATE ${DA_ROOT}/src ${DA_ROOT}/include)
