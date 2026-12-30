// Replaces stable-diffusion.cpp's vocab.cpp. Both mobile models use only the CLIP tokenizer.
// Why: the stock file embeds large merge tables and tokenizer JSON for T5, Qwen, Mistral,
// Gemma and others, which would bloat the app. image/CMakeLists.txt swaps this file in
// so only the CLIP merges are linked; the other loaders keep the same signatures (the
// library still calls them) but return empty data, which is fine because those
// tokenizers are never used by the supported models.
#include "tokenizers/vocab/vocab.h"
#include "tokenizers/vocab/clip_merges.hpp"

// Real data: the CLIP byte-pair merge table compiled into the library.
std::string load_clip_merges() {
  return std::string(reinterpret_cast<const char *>(clip_merges_utf8_c_str), sizeof(clip_merges_utf8_c_str));
}
// Stubs: empty merges / "{}" empty JSON for tokenizers that the mobile models do not use.
std::string load_qwen2_merges() { return ""; }
std::string load_mistral_merges() { return ""; }
std::string load_mistral_vocab_json() { return "{}"; }
std::string load_t5_tokenizer_json() { return "{}"; }
std::string load_umt5_tokenizer_json() { return "{}"; }
std::string load_gemma_merges() { return ""; }
std::string load_gemma_vocab_json() { return "{}"; }
