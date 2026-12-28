# llama.cpp compiles each Vulkan shader the first time it is needed.
# Keep the compiled SPIR-V on disk so the next GPU launch can skip that work.
set(_vk_shaderc "${LLAMA_DIR}/ggml/src/ggml-vulkan/ggml-vulkan-shaderc.cpp")
if(NOT EXISTS "${_vk_shaderc}")
  message(FATAL_ERROR "Vulkan shader compiler source is missing.")
endif()
file(READ "${_vk_shaderc}" _vk_shaderc_src)
if(_vk_shaderc_src MATCHES "MATRIXCHAT_SHADER_CACHE")
  return()
endif()

set(_vk_old [=[
const uint32_t * ggml_vk_compile_shader(size_t size, const char * data, size_t * word_count, const char ** error) {
    // Specializations and devices can share the original module. Device-specific SPIR-V edits use a copy.
    struct entry {
        std::once_flag once;
        std::vector<uint32_t> spirv;
        std::string error;
    };
    static std::mutex mutex;
    static std::unordered_map<std::string, entry> cache;
    std::string key(data, size);
    entry * shader;
    {
        std::lock_guard<std::mutex> guard(mutex);
        shader = &cache[std::move(key)];
    }
    std::call_once(shader->once, [&] { shader->spirv = compile_variant(size, data, shader->error); });
    if (shader->spirv.empty()) {
        *error = shader->error.c_str();
        return nullptr;
    }
    *word_count = shader->spirv.size();
    return shader->spirv.data();
}
]=])

set(_vk_new [=[
// MATRIXCHAT_SHADER_CACHE: reuse SPIR-V compiled on an earlier GPU launch.
static uint64_t shader_hash(const void * data, size_t size, uint64_t hash = 1469598103934665603ull) {
    const auto * bytes = static_cast<const unsigned char *>(data);
    for (size_t i = 0; i < size; i++) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

static std::string shader_cache_path(size_t size, const char * data) {
    const char * dir = std::getenv("MATRIXCHAT_SHADER_CACHE");
    if (!dir || !*dir) {
        return {};
    }
    uint64_t hash = shader_hash(data, size);
    std::string recipe(data, size);
    std::istringstream in(recipe);
    std::string name, filename;
    bool spv16 = false;
    if (in >> name >> filename >> spv16) {
        size_t source_size = 0;
        const char * source = ggml_vk_embedded_shader_source(filename.c_str(), &source_size);
        if (source) {
            hash = shader_hash(source, source_size, hash);
        }
    }
#ifdef GGML_VULKAN_SHADER_DEBUG_INFO
    hash = shader_hash("debug", 5, hash);
#endif
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", (unsigned long long) hash);
    return std::string(dir) + "/" + hex + ".spv";
}

static bool read_shader_cache(const std::string & path, std::vector<uint32_t> & spirv) {
    std::ifstream in(path, std::ios::binary);
    char magic[8] = {};
    uint32_t words = 0;
    if (!in.read(magic, 8) || std::memcmp(magic, "DANSPV01", 8) != 0 || !in.read(reinterpret_cast<char *>(&words), 4)) {
        return false;
    }
    if (words == 0 || words > 32u * 1024u * 1024u) {
        return false;
    }
    spirv.resize(words);
    if (!in.read(reinterpret_cast<char *>(spirv.data()), (std::streamsize) words * 4)) {
        spirv.clear();
        return false;
    }
    return in.peek() == EOF;
}

static void write_shader_cache(const std::string & path, const std::vector<uint32_t> & spirv) {
    if (path.empty() || spirv.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::string tmp = path + ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    uint32_t words = (uint32_t) spirv.size();
    out.write("DANSPV01", 8);
    out.write(reinterpret_cast<const char *>(&words), 4);
    out.write(reinterpret_cast<const char *>(spirv.data()), (std::streamsize) spirv.size() * 4);
    out.close();
    if (!out || std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
    }
}

const uint32_t * ggml_vk_compile_shader(size_t size, const char * data, size_t * word_count, const char ** error) {
    // Specializations and devices can share the original module. Device-specific SPIR-V edits use a copy.
    struct entry {
        std::once_flag once;
        std::vector<uint32_t> spirv;
        std::string error;
    };
    static std::mutex mutex;
    static std::unordered_map<std::string, entry> cache;
    std::string key(data, size);
    entry * shader;
    {
        std::lock_guard<std::mutex> guard(mutex);
        shader = &cache[std::move(key)];
    }
    std::call_once(shader->once, [&] {
        std::string path = shader_cache_path(size, data);
        if (!path.empty() && read_shader_cache(path, shader->spirv)) {
            return;
        }
        shader->spirv = compile_variant(size, data, shader->error);
        if (!shader->spirv.empty()) {
            write_shader_cache(path, shader->spirv);
        }
    });
    if (shader->spirv.empty()) {
        *error = shader->error.c_str();
        return nullptr;
    }
    *word_count = shader->spirv.size();
    return shader->spirv.data();
}
]=])

string(FIND "${_vk_shaderc_src}" "${_vk_old}" _vk_at)
if(_vk_at EQUAL -1)
  message(FATAL_ERROR "Could not add the Vulkan shader cache. The llama.cpp shader compiler changed.")
endif()
string(REPLACE "${_vk_old}" "${_vk_new}" _vk_shaderc_src "${_vk_shaderc_src}")
# The cache helpers need these headers.
if(NOT _vk_shaderc_src MATCHES "#include <cstdlib>")
  string(REPLACE "#include <cstring>" "#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <filesystem>\n#include <fstream>" _vk_shaderc_src "${_vk_shaderc_src}")
endif()
file(WRITE "${_vk_shaderc}" "${_vk_shaderc_src}")
message(STATUS "Vulkan shaders will be cached on disk")
