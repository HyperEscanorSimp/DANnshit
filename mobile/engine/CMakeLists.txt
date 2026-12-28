cmake_minimum_required(VERSION 3.22)
project(dan_engine C CXX)

set(CMAKE_BUILD_TYPE Release CACHE STRING "")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(LLAMA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/llama.cpp" CACHE PATH "llama.cpp source directory")
if(NOT EXISTS "${LLAMA_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "llama.cpp not found at ${LLAMA_DIR}.")
endif()

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
foreach(opt LLAMA_BUILD_COMMON LLAMA_BUILD_TESTS LLAMA_BUILD_TOOLS LLAMA_BUILD_EXAMPLES LLAMA_BUILD_SERVER
            LLAMA_BUILD_APP LLAMA_BUILD_MTMD LLAMA_OPENSSL LLAMA_ALL_WARNINGS GGML_ALL_WARNINGS GGML_OPENMP
            GGML_NATIVE GGML_METAL GGML_BLAS GGML_CCACHE)
  set(${opt} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory("${LLAMA_DIR}" llama EXCLUDE_FROM_ALL)

if(ANDROID)
  add_library(dan SHARED dan_engine.cpp ../android/jni.cpp)
  target_link_options(dan PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL -Wl,-z,max-page-size=16384 -s)
else()
  add_library(dan STATIC dan_engine.cpp)
  target_include_directories(dan PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
  add_executable(dan_engine_test EXCLUDE_FROM_ALL ../tests/engine_test.cpp)
  target_link_libraries(dan_engine_test PRIVATE dan)
endif()
target_link_libraries(dan PUBLIC llama)
