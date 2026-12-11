cmake_minimum_required(VERSION 3.12)
project(cuppa LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CURSES_NEED_WIDE TRUE)
find_package(Curses REQUIRED)
find_package(OpenMP REQUIRED COMPONENTS CXX)

add_executable(cuppa src/main.cpp)
target_compile_features(cuppa PRIVATE cxx_std_20)
set_target_properties(cuppa PROPERTIES CXX_EXTENSIONS OFF)
option(CUPPA_WERROR "Treat compiler warnings as errors" ON)
target_compile_options(cuppa PRIVATE -Wall -Wextra -Wpedantic)
if(CUPPA_WERROR)
  target_compile_options(cuppa PRIVATE -Werror)
endif()
target_include_directories(cuppa PRIVATE src ${CURSES_INCLUDE_DIRS})
target_link_libraries(cuppa PRIVATE ${CURSES_LIBRARIES} OpenMP::OpenMP_CXX)

install(TARGETS cuppa)
