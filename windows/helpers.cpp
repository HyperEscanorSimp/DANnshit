#include "win.h"

#include <bcrypt.h>
#include <commdlg.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <mmsystem.h>
#include <setupapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
// spellcheck.h only declares its GUIDs unless initguid.h comes first.
#include <initguid.h>
#include <spellcheck.h>

#include "../src/custom.h"

#include <algorithm>
#include <cstring>

using namespace dan;
using std::string;
using std::vector;
using std::wstring;

static const char *const kHelpers[] = {"zenity", "xdg-open", "fc-match", "fc-list", "sha256sum", "parecord",
                                       "paplay", "wpctl", "brightnessctl", "notify-send"};

bool dan::is_helper(const string &name) {
  for (auto h : kHelpers)
    if (name == h) return true;
  return false;
}

string dan::helper_name(const string &path) {
  if (path.compare(0, 9, "/dev/dan/") != 0) return "";
  string n = path.substr(9);
  return is_helper(n) ? n : "";
}

string dan::virtual_file(const string &path, bool &found) {
  found = false;
  if (path.size() < 6 || path[0] != '/') return "";
  if (path == "/proc/meminfo") {
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    GlobalMemoryStatusEx(&m);
    found = true;
    return "MemTotal: " + std::to_string(m.ullTotalPhys / 1024) + " kB\nMemAvailable: " + std::to_string(m.ullAvailPhys / 1024) + " kB\n";
  }
  if (path == "/proc/cpuinfo") {
    found = true;
    return IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE) ? "flags : avx avx2\n" : "flags : sse2\n";
  }
  if (path.compare(0, 15, "/sys/class/net/") == 0) {
    string rest = path.substr(15);
    size_t k = rest.find('/');
    if (k == string::npos) return "";
    string iface = rest.substr(0, k), what = rest.substr(k + 1);
    if (what == "wireless" && iface.compare(0, 4, "wlan") == 0) return found = true, "";
    if (what == "type") return found = true, iface.compare(0, 3, "eth") == 0 ? "1\n" : "0\n";
  }
  return "";
}

struct Com {
  HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  ~Com() {
    if (SUCCEEDED(hr)) CoUninitialize();
  }
};

static string opt(const vector<string> &a, const string &k) {
  for (auto &s : a)
    if (s.compare(0, k.size(), k) == 0) return s.substr(k.size());
  return "";
}

static int pick(const vector<string> &a, string &out) {
  Com com;
  bool folder = std::find(a.begin(), a.end(), "--directory") != a.end();
  bool many = std::find(a.begin(), a.end(), "--multiple") != a.end();
  IFileOpenDialog *d = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return 1;
  d->SetTitle(wide(opt(a, "--title=")).c_str());
  DWORD o = 0;
  d->GetOptions(&o);
  d->SetOptions(o | FOS_FORCEFILESYSTEM | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST) | (many ? FOS_ALLOWMULTISELECT : 0));
  vector<wstring> names, specs;
  for (auto &s : a) {
    if (s.compare(0, 14, "--file-filter=") != 0) continue;
    string f = s.substr(14);
    size_t bar = f.find('|');
    if (bar == string::npos) continue;
    string n = f.substr(0, bar), p = f.substr(bar + 1), spec;
    while (!n.empty() && n.back() == ' ') n.pop_back();
    size_t b = 0;
    while ((b = p.find_first_not_of(' ', b)) != string::npos) {
      size_t e = p.find(' ', b);
      if (e == string::npos) e = p.size();
      string x = p.substr(b, e - b);
      if (x == "*") x = "*.*";
      spec += (spec.empty() ? "" : ";") + x;
      b = e;
    }
    names.push_back(wide(n)), specs.push_back(wide(spec));
  }
  vector<COMDLG_FILTERSPEC> fs;
  for (size_t i = 0; i < names.size(); i++) fs.push_back({names[i].c_str(), specs[i].c_str()});
  if (!fs.empty() && !folder) d->SetFileTypes((UINT)fs.size(), fs.data());
  wstring start = native(opt(a, "--filename="));
  IShellItem *dir = nullptr;
  if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&dir)))) {
    d->SetDefaultFolder(dir);
    dir->Release();
  }
  int rc = 1;
  if (SUCCEEDED(d->Show(main_window()))) {
    IShellItemArray *all = nullptr;
    DWORD count = 0;
    if (SUCCEEDED(d->GetResults(&all))) all->GetCount(&count);
    for (DWORD i = 0; i < count; i++) {
      IShellItem *it = nullptr;
      if (FAILED(all->GetItemAt(i, &it))) continue;
      wchar_t *p = nullptr;
      if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
        out += to_unix(p) + "\n";
        CoTaskMemFree(p);
        rc = 0;
      }
      it->Release();
    }
    if (all) all->Release();
  }
  d->Release();
  return rc;
}

static int open_thing(const string &t) {
  Com com;
  string l = lower(t);
  wstring w;
  if (l.compare(0, 7, "http://") == 0 || l.compare(0, 8, "https://") == 0) w = wide(t);
  else w = native(t);
  if (w.empty()) return 1;
  SHELLEXECUTEINFOW se{};
  se.cbSize = sizeof se;
  se.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  se.lpVerb = L"open";
  se.lpFile = w.c_str();
  se.nShow = SW_SHOWNORMAL;
  return ShellExecuteExW(&se) ? 0 : 1;
}

static int sha256(const string &p, string &out) {
  HANDLE f = CreateFileW(native(p).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return 1;
  BCRYPT_ALG_HANDLE alg;
  BCRYPT_HASH_HANDLE h;
  BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
  BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0);
  vector<unsigned char> buf(1 << 20);
  DWORD n;
  while (ReadFile(f, buf.data(), (DWORD)buf.size(), &n, nullptr) && n) BCryptHashData(h, buf.data(), n, 0);
  CloseHandle(f);
  unsigned char d[32];
  BCryptFinishHash(h, d, 32, 0);
  BCryptDestroyHash(h);
  BCryptCloseAlgorithmProvider(alg, 0);
  char hex[65];
  for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", d[i]);
  out = string(hex) + "  " + p + "\n";
  return 0;
}

static int record(const string &p, string &out, std::atomic<bool> &stop) {
  WAVEFORMATEX f{WAVE_FORMAT_PCM, 1, 16000, 32000, 2, 16, 0};
  HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  HWAVEIN in;
  if (waveInOpen(&in, WAVE_MAPPER, &f, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
    CloseHandle(ev);
    out = "No microphone is available.";
    return 1;
  }
  HANDLE file = CreateFileW(native(p).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            CREATE_ALWAYS, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    waveInClose(in), CloseHandle(ev);
    return 1;
  }
  const int N = 8, S = 1600;
  vector<vector<char>> bufs(N, vector<char>(S));
  WAVEHDR hd[N] = {};
  for (int i = 0; i < N; i++) {
    hd[i].lpData = bufs[i].data(), hd[i].dwBufferLength = S;
    waveInPrepareHeader(in, &hd[i], sizeof hd[i]);
    waveInAddBuffer(in, &hd[i], sizeof hd[i]);
  }
  waveInStart(in);
  int k = 0;
  while (!stop) {
    WaitForSingleObject(ev, 50);
    while (hd[k].dwFlags & WHDR_DONE) {
      DWORD n;
      WriteFile(file, hd[k].lpData, hd[k].dwBytesRecorded, &n, nullptr);
      hd[k].dwFlags &= ~WHDR_DONE;
      waveInAddBuffer(in, &hd[k], sizeof hd[k]);
      k = (k + 1) % N;
    }
  }
  waveInReset(in);
  for (int i = 0; i < N; i++) {
    WAVEHDR &h = hd[(k + i) % N];
    DWORD n;
    if ((h.dwFlags & WHDR_DONE) && h.dwBytesRecorded) WriteFile(file, h.lpData, h.dwBytesRecorded, &n, nullptr);
    waveInUnprepareHeader(in, &h, sizeof h);
  }
  waveInClose(in);
  CloseHandle(file), CloseHandle(ev);
  return 0;
}

static int play(const string &p, string &out, std::atomic<bool> &stop) {
  HANDLE file = CreateFileW(native(p).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (file == INVALID_HANDLE_VALUE) return 1;
  DWORD size = GetFileSize(file, nullptr), n = 0;
  string d(size, 0);
  ReadFile(file, &d[0], size, &n, nullptr);
  CloseHandle(file);
  if (d.size() < 12 || d.compare(0, 4, "RIFF") || d.compare(8, 4, "WAVE")) return out = "Not a WAV file.", 1;
  WAVEFORMATEX f{};
  size_t at = 0, len = 0;
  for (size_t i = 12; i + 8 <= d.size();) {
    uint32_t sz;
    memcpy(&sz, &d[i + 4], 4);
    size_t body = i + 8;
    if (sz > d.size() - body) sz = (uint32_t)(d.size() - body);
    if (!d.compare(i, 4, "fmt ") && sz >= 16) memcpy(&f, &d[body], 16);
    if (!d.compare(i, 4, "data")) at = body, len = sz;
    i = body + sz + (sz & 1);
  }
  if (!at || !f.nChannels) return 1;
  f.cbSize = 0;
  HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  HWAVEOUT o;
  if (waveOutOpen(&o, WAVE_MAPPER, &f, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
    CloseHandle(ev);
    return out = "No audio output is available.", 1;
  }
  WAVEHDR h{};
  h.lpData = &d[at], h.dwBufferLength = (DWORD)len;
  waveOutPrepareHeader(o, &h, sizeof h);
  waveOutWrite(o, &h, sizeof h);
  while (!stop && !(h.dwFlags & WHDR_DONE)) WaitForSingleObject(ev, 50);
  waveOutReset(o);
  waveOutUnprepareHeader(o, &h, sizeof h);
  waveOutClose(o);
  CloseHandle(ev);
  return 0;
}

static int volume(const vector<string> &a, string &out) {
  Com com;
  IMMDeviceEnumerator *en = nullptr;
  IMMDevice *dev = nullptr;
  IAudioEndpointVolume *v = nullptr;
  int rc = 1;
  if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) &&
      SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
      SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)&v))) {
    string last = a.back();
    if (a.size() > 1 && a[1] == "set-mute") {
      rc = FAILED(v->SetMute(last == "1", nullptr));
    } else {
      float cur = 0;
      v->GetMasterVolumeLevelScalar(&cur);
      float x = (float)atof(last.c_str()) / 100.0f;
      float to = last.back() == '+' ? cur + x : last.back() == '-' ? cur - x : x;
      to = std::max(0.0f, std::min(1.0f, to));
      rc = FAILED(v->SetMasterVolumeLevelScalar(to, nullptr));
    }
  }
  if (rc) out = "No audio output device was found.";
  if (v) v->Release();
  if (dev) dev->Release();
  if (en) en->Release();
  return rc;
}

static int brightness(const string &level, string &out) {
  int n = atoi(level.c_str());
  wstring ps = wide(env_var("SystemRoot")) + L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
  wstring cmd = L"\"" + ps + L"\" -NoProfile -NonInteractive -Command \"try { $m = Get-CimInstance -Namespace root/WMI "
                L"-ClassName WmiMonitorBrightnessMethods -ErrorAction Stop; $m | Invoke-CimMethod -MethodName WmiSetBrightness "
                L"-Arguments @{Timeout=1; Brightness=" + std::to_wstring(n) + L"} -ErrorAction Stop | Out-Null; exit 0 } catch { exit 1 }\"";
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(ps.c_str(), &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return 1;
  DWORD code = 1;
  if (WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
  else TerminateProcess(pi.hProcess, 1);
  CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
  if (code) out = "This display does not support brightness control.";
  return code ? 1 : 0;
}

int dan::run_helper(const string &name, const vector<string> &a, string &out, std::atomic<bool> &stop) {
  if (name == "zenity") return pick(a, out);
  if (name == "xdg-open") return a.size() > 1 ? open_thing(a[1]) : 1;
  if (name == "fc-match") return out = font_match(a.back()), out.empty() ? 1 : 0;
  if (name == "fc-list") return out = font_list(a.back().find("spacing=mono") != string::npos), 0;
  if (name == "sha256sum") return a.size() > 1 ? sha256(a[1], out) : 1;
  if (name == "parecord") return record(a.back(), out, stop);
  if (name == "paplay") return play(a.back(), out, stop);
  if (name == "wpctl") return volume(a, out);
  if (name == "brightnessctl") return brightness(a.back(), out);
  if (name == "notify-send" && a.size() >= 3) return notify(a[a.size() - 2], a.back()), 0;
  return 127;
}

void dan_notify(const string &title, const string &body) { notify(title, body); }

bool spell_suggest(const vector<string> &words, Spelling &out) {
  Com com;
  ISpellCheckerFactory *factory = nullptr;
  if (FAILED(CoCreateInstance(CLSID_SpellCheckerFactory, nullptr, CLSCTX_INPROC_SERVER, IID_ISpellCheckerFactory, (void **)&factory)))
    return false;
  ISpellChecker *checker = nullptr;
  HRESULT made = factory->CreateSpellChecker(L"en-US", &checker);
  factory->Release();
  if (FAILED(made)) return false;
  for (auto &word : words) {
    wstring w = wide(word);
    IEnumSpellingError *errors = nullptr;
    if (FAILED(checker->Check(w.c_str(), &errors))) continue;
    ISpellingError *error = nullptr;
    bool wrong = errors->Next(&error) == S_OK;
    if (error) error->Release();
    errors->Release();
    IEnumString *list = nullptr;
    if (!wrong || FAILED(checker->Suggest(w.c_str(), &list))) continue;
    LPOLESTR s = nullptr;
    while (out[word].size() < 8 && list->Next(1, &s, nullptr) == S_OK) {
      out[word].push_back(utf8(s));
      CoTaskMemFree(s);
    }
    list->Release();
  }
  checker->Release();
  return true;
}

// ---------- applications ----------

static void shortcuts(const wstring &dir, vector<wstring> &out, int depth) {
  if (depth > 4) return;
  WIN32_FIND_DATAW f;
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &f);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    wstring n = f.cFileName;
    if (n == L"." || n == L"..") continue;
    if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (!(f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) shortcuts(dir + L"\\" + n, out, depth + 1);
    } else if (n.size() > 4 && _wcsicmp(n.c_str() + n.size() - 4, L".lnk") == 0) {
      out.push_back(dir + L"\\" + n);
    }
  } while (FindNextFileW(h, &f));
  FindClose(h);
}

bool dan_find_app(const string &want, string &label, vector<string> &argv) {
  string w = lower(want);
  if (w.empty()) return false;
  vector<wstring> links;
  for (const char *e : {"APPDATA", "ProgramData"}) {
    string base = env_var(e);
    if (!base.empty()) shortcuts(wide(base) + L"\\Microsoft\\Windows\\Start Menu\\Programs", links, 0);
  }
  int best = 3;
  size_t best_len = 0;
  wstring hit;
  for (auto &l : links) {
    wstring stem = l.substr(l.rfind(L'\\') + 1);
    stem.resize(stem.size() - 4);
    string name = utf8(stem), c = lower(name);
    if (c.find("uninstall") != string::npos) continue;
    size_t pos = c.find(w);
    int rank = c == w ? 0 : pos == 0 ? 1 : pos != string::npos ? 2 : 3;
    if (rank == 3 || rank > best || (rank == best && (rank == 0 || name.size() >= best_len))) continue;
    best = rank, best_len = name.size(), hit = l, label = name;
  }
  if (hit.empty()) return false;
  argv = {"/dev/dan/xdg-open", to_unix(hit)};
  return true;
}

// Whether an NVIDIA, AMD or Intel GPU with a Vulkan driver is installed.
bool dan_gpu_present() {
  wchar_t sys[MAX_PATH];
  UINT n = GetSystemDirectoryW(sys, MAX_PATH);
  if (!n || n >= MAX_PATH || GetFileAttributesW((wstring(sys) + L"\\vulkan-1.dll").c_str()) == INVALID_FILE_ATTRIBUTES) return false;
  static const GUID display = {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
  HDEVINFO set = SetupDiGetClassDevsW(&display, nullptr, nullptr, DIGCF_PRESENT);
  if (set == INVALID_HANDLE_VALUE) return false;
  bool card = false, icd = false;
  SP_DEVINFO_DATA d{};
  d.cbSize = sizeof d;
  for (DWORD i = 0; !icd && SetupDiEnumDeviceInfo(set, i, &d); i++) {
    wchar_t id[512] = {0};
    if (!SetupDiGetDeviceInstanceIdW(set, &d, id, 511, nullptr)) continue;
    string s = lower(utf8(id));
    if (s.find("ven_10de") == string::npos && s.find("ven_1002") == string::npos && s.find("ven_8086") == string::npos) continue;
    card = true;
    HKEY k = SetupDiOpenDevRegKey(set, &d, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
    if (k == INVALID_HANDLE_VALUE) continue;
    DWORD size = 0;
    if (RegQueryValueExW(k, L"VulkanDriverName", nullptr, nullptr, nullptr, &size) == ERROR_SUCCESS && size > 2) icd = true;
    RegCloseKey(k);
  }
  SetupDiDestroyDeviceInfoList(set);
  if (card && !icd) {
    // Older drivers list their Vulkan driver here.
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\Vulkan\\Drivers", 0, KEY_READ, &k) == ERROR_SUCCESS) {
      DWORD count = 0;
      if (RegQueryInfoKeyW(k, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &count, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS)
        icd = count > 0;
      RegCloseKey(k);
    }
  }
  return icd;
}
