#include "imagetrain.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

static int failed = 0;
static void check(bool ok, const char *what) {
  if (!ok) std::printf("FAIL %s\n", what), failed++;
}

static std::string be32(uint32_t v) {
  return {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
}

int main() {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "dan-test-imagetrain";
  fs::remove_all(dir);
  fs::create_directories(dir / "in");

  check(booru_caption("cloud white_sky ^_^ cloud") == "cloud, white sky, ^_^", "space separated tags");
  check(booru_caption("cloud, white sky") == "cloud, white sky", "comma separated tags");

  std::string data = std::string("Description") + '\0' + "cloud, white";
  std::string png = "\x89PNG\r\n\x1a\n" + be32((uint32_t)data.size()) + "tEXt" + data + be32(0);
  std::ofstream(dir / "in/a.png", std::ios::binary) << png;
  std::ofstream(dir / "in/untagged.png", std::ios::binary) << "\x89PNG\r\n\x1a\n";
  check(image_tags((dir / "in/a.png").string()) == "cloud, white", "PNG text");

  std::string xmp = std::string("http://ns.adobe.com/xap/1.0/") + '\0' +
                    "<dc:subject><rdf:Bag><rdf:li>blue sky</rdf:li><rdf:li>a &amp; b</rdf:li></rdf:Bag></dc:subject>";
  std::string jpg = "\xFF\xD8\xFF\xE1";
  jpg += char((xmp.size() + 2) >> 8);
  jpg += char(xmp.size() + 2);
  std::ofstream(dir / "in/b.jpg", std::ios::binary) << jpg + xmp;
  check(image_tags((dir / "in/b.jpg").string()) == "blue sky, a & b", "JPEG XMP keywords");

  std::atomic<bool> cancel{false};
  const std::string set = (dir / "set").string();
  ImageImport in = add_images((dir / "in").string(), set, "mine", cancel);
  check(in.added == 2 && in.untagged == 1 && count_images(set) == 2, "folder import");
  check(add_images((dir / "in").string(), set, "mine", cancel).added == 0, "no duplicates");

  const std::string link = "https://safebooru.org/index.php?page=post&s=list&tags=cloud+sky";
  check(booru_api(link, 1) == "https://safebooru.org/index.php?page=dapi&s=post&q=index&json=1&limit=100&pid=1&tags=cloud+sky", "api link");
  check(booru_api("http://safebooru.org/?tags=a", 0).empty(), "https only");
  int seen = 0;
  auto posts = booru_posts(R"([{"id":1,"file_url":"https://x/1.jpg","tags":"cloud white_sky","rating":"general"},
                              {"id":2,"file_url":"https://x/2.jpg","tags":"cloud","rating":"explicit"},
                              {"id":3,"file_url":"https://x/3.jpg","tags":"loli","rating":"general"},
                              {"id":4,"file_url":"https://x/4.mp4","tags":"cloud","rating":"general"}])",
                           link, &seen);
  check(seen == 4 && posts.size() == 1 && posts[0].caption == "cloud, white sky", "post filtering");
  check(booru_posts(R"([{"id":1,"file_url":"https://x/1.png","tag_string":"a","rating":"s"}])",
                    "https://danbooru.donmai.us/posts?tags=a")
            .empty(),
        "Danbooru sensitive is skipped");

  auto model = [&](const char *name, const std::string &header) {
    std::string bytes;
    for (int i = 0; i < 8; i++) bytes += char(header.size() >> 8 * i);
    std::ofstream(dir / name, std::ios::binary) << bytes + header;
    std::string why;
    return image_model_family((dir / name).string(), why);
  };
  check(model("xl.safetensors", "{\"conditioner.embedders.1.x\":0}") == "sdxl", "SDXL");
  check(model("f.safetensors", "{\"double_blocks.0.x\":0,\"vector_in.x\":0}") == "flux", "Flux");
  check(model("other.safetensors", "{\"layers.0.x\":0}").empty(), "unsupported family");
  check(model("m.gguf", "{}").empty(), "GGUF refused");

#ifndef _WIN32
  // A stand-in for the trainer's Python: writes the --save_to file unless the LoRA is named "bad".
  const fs::path py = dir / "data/image-trainer/venv/bin/python";
  fs::create_directories(py.parent_path());
  std::ofstream(dir / "data/image-trainer/ready") << "x";
  std::ofstream(py) << "#!/bin/sh\nfor a; do case \"$a\" in *bad*) exit 1;; esac; [ \"$p\" = --save_to ] && echo merged > \"$a\"; p=\"$a\"; done\n";
  fs::permissions(py, fs::perms::owner_all);
  std::ofstream(dir / "good.safetensors") << "x";
  std::ofstream(dir / "bad.safetensors") << "x";
  const std::string data_dir = (dir / "data").string(), base = (dir / "xl.safetensors").string(), out = (dir / "merged/xl.safetensors").string();
  check(merge_image_lora(data_dir, base, (dir / "good.safetensors").string(), out, nullptr, cancel).empty() && fs::exists(out), "merge");
  check(!merge_image_lora(data_dir, base, (dir / "bad.safetensors").string(), out, nullptr, cancel).empty() && fs::file_size(out) == 7,
        "failed merge keeps the earlier copy");
#endif

  fs::remove_all(dir);
  std::printf(failed ? "%d failed\n" : "imagetrain tests passed\n", failed);
  return failed != 0;
}
