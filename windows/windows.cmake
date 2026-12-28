# Native Windows build. The shared sources compile against small stand-ins for
# the POSIX, X11 and FreeType calls they use, backed by the Win32 API.
if(NOT MINGW)
  message(FATAL_ERROR "Build DAN on Windows with setup.ps1, which uses a MinGW-style compiler.")
endif()
enable_language(RC)

set(DAN_WIN "${CMAKE_CURRENT_SOURCE_DIR}/windows")
add_library(dan_windows STATIC
  ${DAN_WIN}/posix.cpp ${DAN_WIN}/net.cpp ${DAN_WIN}/process.cpp ${DAN_WIN}/helpers.cpp
  ${DAN_WIN}/window.cpp ${DAN_WIN}/font.cpp ${DAN_WIN}/inflate.cpp)
set_target_properties(dan_windows PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(dan_windows PRIVATE _WIN32_WINNT=0x0A00 WINVER=0x0A00 UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(dan_windows PRIVATE -Os -Wall -Wextra -ffunction-sections -fdata-sections)
target_include_directories(dan_windows INTERFACE ${DAN_WIN}/include)
target_compile_options(dan_windows INTERFACE $<$<COMPILE_LANGUAGE:CXX>:-include${DAN_WIN}/include/dan_win.h>)
target_link_libraries(dan_windows INTERFACE user32 gdi32 shell32 ole32 oleaut32 uuid comdlg32 ws2_32 iphlpapi bcrypt winmm advapi32 setupapi)
foreach(f fopen _wfopen __imp__wfopen __imp__wopen rename remove open read write close)
  target_link_options(dan_windows INTERFACE -Wl,--wrap=${f})
endforeach()
target_link_options(dan_windows INTERFACE -static -mwindows -Wl,--undefined=__wrap_fopen)
target_sources(dan_windows INTERFACE ${DAN_WIN}/dan.rc)
