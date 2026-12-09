cmake_minimum_required(VERSION 3.20)

project(ant_cxx LANGUAGES CXX)

set(ANT_CXX_TOP_LEVEL OFF)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(ANT_CXX_TOP_LEVEL ON)
endif()

if(ANT_CXX_TOP_LEVEL)
  set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

option(ANT_CXX_BUILD_EXAMPLES "Build the ant C++ embedding example and tests" ${ANT_CXX_TOP_LEVEL})

set(ANT_EMBED_DIR "" CACHE PATH "Directory of the Ant embedding dist (contains lib/ and include/)")
if(NOT ANT_EMBED_DIR AND DEFINED ENV{ANT_EMBED_DIR})
  set(ANT_EMBED_DIR "$ENV{ANT_EMBED_DIR}" CACHE PATH "Directory of the Ant embedding dist (contains lib/ and include/)" FORCE)
endif()

if(NOT ANT_EMBED_DIR)
  message(FATAL_ERROR "ANT_EMBED_DIR is not set: pass -DANT_EMBED_DIR=<dist> or export ANT_EMBED_DIR")
endif()

find_package(Ant CONFIG REQUIRED PATHS "${ANT_EMBED_DIR}/lib/cmake/ant" NO_DEFAULT_PATH)

add_library(ant_cxx INTERFACE)
add_library(ant::cxx ALIAS ant_cxx)

target_include_directories(ant_cxx INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(ant_cxx INTERFACE cxx_std_20)
target_link_libraries(ant_cxx INTERFACE ant::ant)

if(ANT_CXX_BUILD_EXAMPLES)
  add_executable(ant-cxx-example example/main.cc)
  add_executable(ant-cxx-test tests/test.cc)

  foreach(ANT_CXX_TARGET ant-cxx-example ant-cxx-test)
    target_link_libraries(${ANT_CXX_TARGET} PRIVATE ant::cxx)
    if(NOT MSVC)
      target_compile_options(${ANT_CXX_TARGET} PRIVATE -Wall -Wextra)
    endif()
  endforeach()

  enable_testing()
  add_test(NAME ant-cxx-test COMMAND ant-cxx-test)
endif()
