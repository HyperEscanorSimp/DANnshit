#include "imagegen.h"

#include "models.h"
#include "store.h"
#include "upload.h"

#include <algorithm>
#include <filesystem>
#include <sys/stat.h>
#include <thread>

namespace fs = std::filesystem;

const char *const kImageEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/"
    "sd-master-400a530-bin-Linux-Ubuntu-24.04-x86_64.zip";
static const char *const kImageEngineSha = "d4ea6a1a1e3d98ae55efb136ea62c1e86406547896766fc14dd75cc75e9393dd";
const char *const kImageGpuEngineUrl =
    "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1352-400a530/"
    "sd-master-400a530-bin-Linux-Ubuntu-24.04-x86_64-vulkan.zip";
static const char *const kImageGpuEngineSha = "62a5d3f3913ec80cda499c2d2bd52e6d2e49eff6aa021dfbb2a5aa2bb8193d61";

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
  out.clear();
  capture({tmp + "/sd-cli", "--help"}, out);
  if (out.find("stable-diffusion.cpp") == std::string::npos) {
    fs::remove_all(tmp, ec);
    return "The image engine cannot run on this system. It needs Linux Mint 22, Ubuntu 24.04 or newer, or sd-cli on your PATH.";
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
