# GPU support on Windows needs no Vulkan SDK: headers and a small Python for
# building the shader compiler are downloaded, and vulkan-1.dll is loaded at run time.
set(VKH "${CMAKE_CURRENT_SOURCE_DIR}/vendor/Vulkan-Headers")
if(NOT EXISTS "${VKH}/include/vulkan/vulkan.hpp")
  file(REMOVE_RECURSE "${VKH}")
  execute_process(COMMAND git clone --quiet --depth 1 --branch v1.4.341 https://github.com/KhronosGroup/Vulkan-Headers "${VKH}"
                  RESULT_VARIABLE vkh_rc OUTPUT_QUIET ERROR_QUIET)
  if(NOT vkh_rc EQUAL 0)
    message(FATAL_ERROR "Could not download the Vulkan headers.")
  endif()
endif()

set(DAN_PY "${CMAKE_CURRENT_SOURCE_DIR}/vendor/python")
if(NOT EXISTS "${DAN_PY}/python.exe")
  file(REMOVE_RECURSE "${DAN_PY}")
  file(DOWNLOAD https://www.python.org/ftp/python/3.12.10/python-3.12.10-embed-amd64.zip "${DAN_PY}.zip"
       EXPECTED_HASH SHA256=4acbed6dd1c744b0376e3b1cf57ce906f9dc9e95e68824584c8099a63025a3c3 TLS_VERIFY ON)
  file(ARCHIVE_EXTRACT INPUT "${DAN_PY}.zip" DESTINATION "${DAN_PY}")
  file(REMOVE "${DAN_PY}.zip")
endif()
set(Python3_EXECUTABLE "${DAN_PY}/python.exe")
set(Python_EXECUTABLE "${DAN_PY}/python.exe")
set(PYTHON_EXECUTABLE "${DAN_PY}/python.exe")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES Python3_EXECUTABLE Python_EXECUTABLE PYTHON_EXECUTABLE)

add_library(dan_vulkan STATIC windows/vulkan.cpp)
target_include_directories(dan_vulkan PRIVATE "${VKH}/include")
target_compile_options(dan_vulkan PRIVATE -Os)
add_library(Vulkan::Vulkan INTERFACE IMPORTED GLOBAL)
set_target_properties(Vulkan::Vulkan PROPERTIES
  INTERFACE_INCLUDE_DIRECTORIES "${VKH}/include"
  INTERFACE_LINK_LIBRARIES dan_vulkan)
set(Vulkan_INCLUDE_DIR "${VKH}/include" CACHE PATH "" FORCE)
set(Vulkan_LIBRARY dan_vulkan CACHE STRING "" FORCE)
