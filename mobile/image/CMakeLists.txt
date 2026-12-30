# Builds libdanimg: the on-device text-to-image engine (stable-diffusion.cpp + dan_image.cpp
# + the JNI glue in ../android/jni_image.cpp), tuned for small size and low memory.
cmake_minimum_required(VERSION 3.22)
project(dan_image C CXX)

set(CMAKE_BUILD_TYPE Release CACHE STRING "")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# stable-diffusion.cpp is expected as a checkout under vendor/.
set(SD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/stable-diffusion.cpp" CACHE PATH "stable-diffusion.cpp source")
if(NOT EXISTS "${SD_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "stable-diffusion.cpp not found at ${SD_DIR}.")
endif()

# Turn off examples, shared builds, extra image formats (WebP/WebM), OpenSSL, precompiled
# headers, OpenMP and host-specific CPU tuning; FORCE overrides values already cached.
foreach(opt SD_BUILD_EXAMPLES SD_BUILD_SHARED_LIBS SD_BUILD_SHARED_GGML_LIB SD_WEBP SD_WEBM SD_OPENSSL
            SD_BUILD_PCH GGML_OPENMP GGML_NATIVE GGML_CCACHE GGML_ALL_WARNINGS)
  set(${opt} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory("${SD_DIR}" sd EXCLUDE_FROM_ALL)
# Model code is built for size; the ggml kernels stay built for speed.
target_compile_options(stable-diffusion PRIVATE -Os)
# Swap the library's vocab.cpp for our slim vocab.cpp (CLIP tokenizer only) by editing the
# target's source list: drop the original, append ours.
get_target_property(sd_sources stable-diffusion SOURCES)
list(FILTER sd_sources EXCLUDE REGEX "tokenizers/vocab/vocab\\.cpp$")
set_property(TARGET stable-diffusion PROPERTY SOURCES ${sd_sources} "${CMAKE_CURRENT_SOURCE_DIR}/vocab.cpp")

# One shared library for the app. gc-sections / exclude-libs / -s shrink it and hide
# library symbols.
add_library(danimg SHARED dan_image.cpp ../android/jni_image.cpp)
target_link_libraries(danimg PRIVATE stable-diffusion)
target_link_options(danimg PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL -s)
if(ANDROID)
  # 16 KB page alignment (required on newer Android); icf=safe merges identical functions for size.
  target_link_options(danimg PRIVATE -Wl,-z,max-page-size=16384 -Wl,--icf=safe)
endif()
