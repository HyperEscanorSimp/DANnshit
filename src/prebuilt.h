#pragma once
#include <cstdint>
#include <string>
#include <vector>

// One prebuilt copy of DAN listed in a release manifest.
struct Prebuilt {
  std::string gpu, level, file, sha256;
  int64_t size = 0;
  std::vector<std::string> needs;  // /proc/cpuinfo flags
};

struct Manifest {
  std::string commit, glibc;
  std::vector<Prebuilt> builds;  // weakest CPU level first
};

// The public key built into this copy of DAN, or "" if there is none.
std::string release_key();
// The PEM public key in `text`, or "" if it holds anything else.
std::string public_key_in(const std::string &text);
// Whether a git remote URL is the repository that publishes prebuilt updates.
bool release_remote(const std::string &url);
// Where the release files for `commit` are published.
std::string release_url(const std::string &commit);
bool parse_manifest(const std::string &text, Manifest &m);
// The best build for this GPU backend and CPU, or nullptr.
const Prebuilt *pick_prebuilt(const Manifest &m, const std::string &gpu, const std::string &cpu_flags);
// This computer's CPU flags, separated by spaces.
std::string cpu_flags();
// Whether version `have` is at least `need`.
bool version_at_least(const std::string &have, const std::string &need);
std::string glibc_version();
