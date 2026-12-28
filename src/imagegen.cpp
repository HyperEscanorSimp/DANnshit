#include "imagegen.h"

#include "models.h"
#include "store.h"
#include "upload.h"

#include <algorithm>
#include <filesystem>
#include <sys/stat.h>
#include <thread>

namespace fs = std::filesystem;

#ifdef _WIN32
const char *const kImageEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/sd-master-400a530-bin-win-cpu-x64.zip";
static const char *const kImageEngineSha = "3e33a8c40f7527dcf2a9e0942f44df200529badc1ba7e747c3bc023dcd7e4be0";
const char *const kImageGpuEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/sd-master-400a530-bin-win-vulkan-x64.zip";
static const char *const kImageGpuEngineSha = "8deed846e8ca3d3aff009f64bbde37b23719b9484e8fd091382640bfecce694a";
#else
const char *const kImageEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/"
    "sd-master-400a530-bin-Linux-Ubuntu-24.04-x86_64.zip";
static const char *const kImageEngineSha = "d4ea6a1a1e3d98ae55efb136ea62c1e86406547896766fc14dd75cc75e9393dd";
const char *const kImageGpuEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/"
    "sd-master-400a530-bin-Linux-Ubuntu-24.04-x86_64-vulkan.zip";
static const char *const kImageGpuEngineSha = "62a5d3f3913ec80cda499c2d2bd52e6d2e49eff6aa021dfbb2a5aa2bb8193d61";
#endif

std::string image_gpu_engine(const std::string &data_dir) {
  std::string p = data_dir + "/image/engine-gpu/sd-cli";
  return file_exists(p) ? p : "";
}

static std::string engine_dir(const std::string &data_dir) { return data_dir + "/image/engine"; }

std::string image_engine(const std::string &data_dir) {
  std::string p = engine_dir(data_dir) + "/sd-cli";
  if (file_exists(p)) return p;
  return find_program("sd-cli");
}

#ifdef _WIN32
// The Windows build of sd-cli needs the Visual C++ runtime. When Windows lacks it,
// take the copies that ship with audio.cpp.
static void add_vc_runtime(const std::string &data_dir, const std::string &dir) {
  static const char *const dlls[] = {"msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll", "msvcp140_atomic_wait.dll",
                                     "msvcp140_codecvt_ids.dll", "vcomp140.dll", "vcruntime140.dll", "vcruntime140_1.dll",
                                     "vcruntime140_threads.dll"};
  const char *root = getenv("SystemRoot");
  std::string sys = root ? root : "/Windows";
  if (file_exists(sys + "/System32/msvcp140.dll") && file_exists(sys + "/System32/vcomp140.dll") &&
      file_exists(sys + "/System32/vcruntime140_1.dll"))
    return;
  std::error_code ec;
  std::string from = data_dir + "/audio/engine", tmp = dir + "/runtime", zip = dir + "/runtime.zip", out;
  bool fetched = false;
  if (!file_exists(from + "/vcomp140.dll")) {
    std::string curl = find_program("curl"), sum = find_program("sha256sum"), tar = find_program("tar");
    if (curl.empty() || sum.empty() || tar.empty()) return;
    fetched = true;
    from = tmp + "/libs";
    fs::create_directories(tmp, ec);
    bool ok = capture({curl, "-q", "-fsSL", "--proto", "=https", "--proto-redir", "=https", "--max-time", "300", "-o", zip, "--",
                       "https://github.com/0xShug0/audio.cpp/releases/download/v0.9.9/audio-v0.9.9-lib-windows-x64-cpu-portable.zip"},
                      out) == 0;
    out.clear();
    ok = ok && capture({sum, zip}, out) == 0 && out.compare(0, 64, "c840d7ec02983597be12f9362af2d3552f7353795788d3b5504f2059496e7fe8") == 0;
    ok = ok && capture({tar, "-xf", zip, "-C", tmp}, out) == 0;
    fs::remove(zip, ec);
    if (!ok) {
      fs::remove_all(tmp, ec);
      return;
    }
  }
  for (const char *d : dlls) fs::copy_file(from + "/" + d, dir + "/" + d, fs::copy_options::overwrite_existing, ec);
  if (fetched) fs::remove_all(tmp, ec);
}

#endif
std::string install_image_engine(const std::string &data_dir, const std::string &zip, bool gpu) {
  std::string sum = find_program("sha256sum"), out;
  if (sum.empty() || capture({sum, zip}, out) != 0 || out.compare(0, 64, gpu ? kImageGpuEngineSha : kImageEngineSha) != 0) {
    fs::remove(zip);
    return "The image engine download did not match the expected file, so it was removed.";
  }
  std::string d = engine_dir(data_dir) + (gpu ? "-gpu" : ""), tmp = d + ".new";
  std::error_code ec;
  fs::remove_all(tmp, ec);
  fs::create_directories(tmp, ec);
  std::string err = unzip_flat(zip, tmp);
  fs::remove(zip, ec);
  if (!err.empty()) {
    fs::remove_all(tmp, ec);
    return err;
  }
  for (const char *x : {"sd-server", "start-server.sh", "start-server.bat"}) fs::remove(tmp + "/" + x, ec);
  chmod((tmp + "/sd-cli").c_str(), 0700);
#ifdef _WIN32
  add_vc_runtime(data_dir, tmp);
#endif
  out.clear();
  capture({tmp + "/sd-cli", "--help"}, out);
  if (out.find("stable-diffusion.cpp") == std::string::npos) {
    fs::remove_all(tmp, ec);
#ifdef _WIN32
    return "The image engine cannot run on this system. Install the Microsoft Visual C++ Redistributable and try again.";
#else
    return "The image engine cannot run on this system. It needs Linux Mint 22, Ubuntu 24.04 or newer, or sd-cli on your PATH.";
#endif
  }
  fs::remove_all(d, ec);
  fs::rename(tmp, d, ec);
  return ec ? "Could not install the image engine." : "";
}

std::vector<std::string> image_models(const std::string &data_dir) {
  std::vector<std::string> v;
  std::error_code ec;
  for (fs::directory_iterator it(data_dir + "/image", ec), end; !ec && it != end; it.increment(ec))
    if (lower(it->path().extension().string()) == ".gguf") v.push_back(it->path().string());
  std::sort(v.begin(), v.end());
  return v;
}

std::string generate_image(const std::string &engine, const std::string &model, const std::string &prompt,
                           const std::string &out, int threads, std::atomic<int> *pid) {
  std::string n = lower(base_name(model));
  const char *steps = "20", *cfg = "7";
  if (n.find("sdxs") != std::string::npos) steps = "1", cfg = "1";
  else if (n.find("turbo") != std::string::npos) steps = "4", cfg = "1";
  else if (n.find("lcm") != std::string::npos) steps = "4", cfg = "1";
  int th = threads > 0 ? threads : std::max(1, std::min(8, (int)std::thread::hardware_concurrency()));
  std::string log;
  int rc = capture({engine, "-m", model, "-p", prompt, "-o", out, "-W", "512", "-H", "512", "--steps", steps, "--cfg-scale", cfg,
                    "-s", "-1", "-t", std::to_string(th)},
                   log, pid);
  if (rc == 0 && file_exists(out)) return "";
  size_t e = log.rfind("[E]");
  std::string why = e == std::string::npos ? "" : trim(log.substr(e, log.find('\n', e) - e));
  return "Image generation failed." + (why.empty() ? "" : " " + why.substr(0, 200));
}

std::string image_request(const std::string &text) {
  std::string t = trim(text), l = lower(t);
  if (t.size() > 400) return "";
  size_t skip = 0;
  for (const char *p : {"please ", "can you ", "could you ", "dan, "})
    if (l.compare(skip, std::string(p).size(), p) == 0) skip += std::string(p).size();
  for (const char *s : {"generate an image of ", "generate a picture of ", "create an image of ", "create a picture of ",
                        "make an image of ", "make a picture of ", "draw me ", "draw a picture of ", "draw an image of ",
                        "paint a picture of ", "generate image of ", "make me a picture of ", "generate a photo of "}) {
    std::string k = s;
    if (l.compare(skip, k.size(), k) != 0) continue;
    std::string q = trim(t.substr(skip + k.size()));
    while (!q.empty() && (q.back() == '?' || q.back() == '.' || q.back() == '!')) q.pop_back();
    return trim(q);
  }
  return "";
}
