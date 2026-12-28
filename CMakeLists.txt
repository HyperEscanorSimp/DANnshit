cmake_minimum_required(VERSION 3.16)
project(matrixchat C CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(LLAMA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/llama.cpp" CACHE PATH "llama.cpp source directory")
if(NOT EXISTS "${LLAMA_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "llama.cpp not found at ${LLAMA_DIR}. Run ./setup.sh first.")
endif()

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_COMMON OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_APP OFF CACHE BOOL "" FORCE)
set(LLAMA_BUILD_MTMD ON CACHE BOOL "" FORCE)
set(MTMD_VIDEO OFF CACHE BOOL "" FORCE)
set(LLAMA_OPENSSL OFF CACHE BOOL "" FORCE)
set(LLAMA_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(GGML_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
set(MATRIXCHAT_GPU "off" CACHE STRING "Optional GPU backend: off, vulkan or cuda")
set(GGML_VULKAN OFF CACHE BOOL "" FORCE)
set(GGML_CUDA OFF CACHE BOOL "" FORCE)
if(MATRIXCHAT_GPU STREQUAL "vulkan")
  set(GGML_VULKAN ON CACHE BOOL "" FORCE)
  # Build the shader generator with the same compiler as the rest of DAN.
  set(VULKAN_SHADER_GEN_CMAKE_ARGS "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}" "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}")
elseif(MATRIXCHAT_GPU STREQUAL "cuda")
  set(GGML_CUDA ON CACHE BOOL "" FORCE)
elseif(NOT MATRIXCHAT_GPU STREQUAL "off")
  message(FATAL_ERROR "MATRIXCHAT_GPU must be off, vulkan or cuda")
endif()
add_subdirectory("${LLAMA_DIR}" llama EXCLUDE_FROM_ALL)

# The AMX kernels gave inconsistent results in testing; use the AVX kernels instead.
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-mno-amx-tile HAVE_NO_AMX)
if(HAVE_NO_AMX AND TARGET ggml-cpu)
  target_compile_options(ggml-cpu PRIVATE -mno-amx-tile -mno-amx-int8 -mno-amx-bf16)
endif()

find_package(X11 REQUIRED)
find_package(Freetype REQUIRED)
find_package(Threads REQUIRED)

target_compile_options(mtmd PRIVATE -Os -w -ffunction-sections -fdata-sections)

# llama.cpp's Jinja engine renders each model's own chat template.
set(LLAMA_COMMON "${LLAMA_DIR}/common")
add_library(jinja STATIC
  ${LLAMA_COMMON}/jinja/lexer.cpp ${LLAMA_COMMON}/jinja/parser.cpp ${LLAMA_COMMON}/jinja/runtime.cpp
  ${LLAMA_COMMON}/jinja/value.cpp ${LLAMA_COMMON}/jinja/string.cpp ${LLAMA_COMMON}/jinja/caps.cpp
  ${LLAMA_COMMON}/json.cpp ${LLAMA_COMMON}/unicode.cpp ${LLAMA_COMMON}/chat-tts-norm.cpp)
set_target_properties(jinja PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_include_directories(jinja SYSTEM PUBLIC ${LLAMA_COMMON})
target_compile_options(jinja PRIVATE -Os -w -ffunction-sections -fdata-sections)
target_link_libraries(jinja PUBLIC llama vendor::nlohmann)

# The optional Brave extension ships inside the binary and is written out on request.
set(BRAVE_FILES manifest.json background.js page.js popup.html popup.js)
set(BRAVE_SRC "")
foreach(f ${BRAVE_FILES})
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/brave/${f}" body)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/brave/${f}")
  string(APPEND BRAVE_SRC "{\"${f}\", R\"DANEXT(${body})DANEXT\"},\n")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/brave_files.inc.new" "${BRAVE_SRC}")
configure_file("${CMAKE_BINARY_DIR}/brave_files.inc.new" "${CMAKE_BINARY_DIR}/brave_files.inc" COPYONLY)

# Architectures this llama.cpp can load, used to skip models that are too new.
file(STRINGS "${LLAMA_DIR}/src/llama-arch.cpp" ARCH_LINES REGEX "LLM_ARCH_[A-Z0-9_]+, *\"")
set(ARCHS " ")
foreach(l ${ARCH_LINES})
  string(REGEX REPLACE ".*\"([^\"]*)\".*" "\\1" a "${l}")
  string(APPEND ARCHS "${a} ")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/archs.inc.new" "\"${ARCHS}\"\n")
configure_file("${CMAKE_BINARY_DIR}/archs.inc.new" "${CMAKE_BINARY_DIR}/archs.inc" COPYONLY)

set(CORE src/upgrade.cpp src/editor.cpp src/brave.cpp src/llm.cpp src/store.cpp src/tools.cpp src/chat.cpp src/models.cpp src/tasks.cpp src/permissions.cpp src/update.cpp src/todo.cpp src/remote.cpp src/vision.cpp src/vision_engine.cpp src/screen.cpp src/specs.cpp src/peers.cpp src/web.cpp src/upload.cpp src/voice.cpp src/imagegen.cpp src/mediagen.cpp src/style.cpp src/filesearch.cpp src/desktop.cpp src/workflows.cpp src/skills.cpp src/gpu.cpp src/custom.cpp src/train.cpp src/persona.cpp)
add_executable(matrixchat src/main.cpp ${CORE})
set_target_properties(matrixchat PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_options(matrixchat PRIVATE -Os -Wall -Wextra -ffunction-sections -fdata-sections)
if(NOT MATRIXCHAT_GPU STREQUAL "off")
  set_source_files_properties(src/gpu.cpp PROPERTIES COMPILE_DEFINITIONS "MATRIXCHAT_GPU=\"${MATRIXCHAT_GPU}\"")
endif()
target_include_directories(matrixchat PRIVATE "${CMAKE_BINARY_DIR}")
target_link_options(matrixchat PRIVATE -Wl,--gc-sections -s)
target_link_libraries(matrixchat PRIVATE jinja mtmd llama X11::X11 Freetype::Freetype Threads::Threads ${CMAKE_DL_LIBS})
set_target_properties(matrixchat PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

add_executable(test_tools EXCLUDE_FROM_ALL tests/test_tools.cpp src/tools.cpp src/store.cpp src/permissions.cpp src/remote.cpp)
set_target_properties(test_tools PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_include_directories(test_tools PRIVATE src)

add_executable(test_tasks EXCLUDE_FROM_ALL tests/test_tasks.cpp src/tasks.cpp src/models.cpp src/chat.cpp
               src/tools.cpp src/store.cpp src/update.cpp src/todo.cpp src/vision.cpp src/specs.cpp src/peers.cpp src/remote.cpp src/web.cpp src/upload.cpp src/voice.cpp src/imagegen.cpp src/mediagen.cpp src/style.cpp src/filesearch.cpp src/desktop.cpp src/workflows.cpp src/skills.cpp src/permissions.cpp src/custom.cpp src/persona.cpp src/brave.cpp src/editor.cpp src/upgrade.cpp)
set_target_properties(test_tasks PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_include_directories(test_tasks PRIVATE src "${CMAKE_BINARY_DIR}")
target_link_libraries(test_tasks PRIVATE jinja Threads::Threads)
