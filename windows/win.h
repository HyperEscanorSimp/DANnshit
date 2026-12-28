#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <string>
#include <vector>

namespace dan {

std::wstring wide(const std::string &s);
std::string utf8(const std::wstring &s);
std::string lower(std::string s);

// DAN's shared code uses Unix-style paths. "/" is the drive holding the user's
// profile and other drives appear as "/D:/...".
bool to_native(const std::string &path, std::wstring &out);
std::wstring native(const std::string &path);
std::string to_unix(const std::wstring &path);
std::string native_arg(const std::string &arg);
std::string home_dir();
std::string env_var(const char *name);
void set_errno(DWORD e);
std::string self_path();

// Descriptors above this are sockets or the display connection.
constexpr int kSockBase = 0x10000;
constexpr int kDisplayFd = 0x20000;
SOCKET sock_of(int fd);
bool close_sock(int fd);
bool sock_ready(int fd, bool write);

// Built-in stand-ins for the Linux helper programs DAN looks for.
bool is_helper(const std::string &name);
std::string helper_name(const std::string &path);
int run_helper(const std::string &name, const std::vector<std::string> &args, std::string &out, std::atomic<bool> &stop);
std::wstring find_exe(const std::string &name);
std::wstring browser_exe(const std::string &name);
std::string virtual_file(const std::string &path, bool &found);

HWND main_window();
void notify(const std::string &title, const std::string &body);
std::string font_list(bool mono);
std::string font_match(const std::string &pattern);
void *zlib_symbol(const char *name);
void *xtest_symbol(const char *name);
bool wait_display(int ms);

}  // namespace dan
