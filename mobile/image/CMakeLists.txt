cmake_minimum_required(VERSION 3.22)
project(dan_image C CXX)

set(CMAKE_BUILD_TYPE Release CACHE STRING "")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(SD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/stable-diffusion.cpp" CACHE PATH "stable-diffusion.cpp source")
if(NOT EXISTS "${SD_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "stable-diffusion.cpp not found at ${SD_DIR}.")
endif()

foreach(opt SD_BUILD_EXAMPLES SD_BUILD_SHARED_LIBS SD_BUILD_SHARED_GGML_LIB SD_WEBP SD_WEBM SD_OPENSSL
            SD_BUILD_PCH GGML_OPENMP GGML_NATIVE GGML_CCACHE GGML_ALL_WARNINGS)
  set(${opt} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory("${SD_DIR}" sd EXCLUDE_FROM_ALL)
# Model code is built for size; the ggml kernels stay built for speed.
target_compile_options(stable-diffusion PRIVATE -Os)
get_target_property(sd_sources stable-diffusion SOURCES)
list(FILTER sd_sources EXCLUDE REGEX "tokenizers/vocab/vocab\\.cpp$")
set_property(TARGET stable-diffusion PROPERTY SOURCES ${sd_sources} "${CMAKE_CURRENT_SOURCE_DIR}/vocab.cpp")

add_library(danimg SHARED dan_image.cpp ../android/jni_image.cpp)
target_link_libraries(danimg PRIVATE stable-diffusion)
target_link_options(danimg PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL -s)
if(ANDROID)
  target_link_options(danimg PRIVATE -Wl,-z,max-page-size=16384 -Wl,--icf=safe)
endif()
