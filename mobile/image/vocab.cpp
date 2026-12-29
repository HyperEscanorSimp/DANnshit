// Replaces stable-diffusion.cpp's vocab.cpp. Both mobile models use only the CLIP tokenizer.
#include "tokenizers/vocab/vocab.h"
#include "tokenizers/vocab/clip_merges.hpp"

std::string load_clip_merges() {
  return std::string(reinterpret_cast<const char *>(clip_merges_utf8_c_str), sizeof(clip_merges_utf8_c_str));
}
std::string load_qwen2_merges() { return ""; }
std::string load_mistral_merges() { return ""; }
std::string load_mistral_vocab_json() { return "{}"; }
std::string load_t5_tokenizer_json() { return "{}"; }
std::string load_umt5_tokenizer_json() { return "{}"; }
std::string load_gemma_merges() { return ""; }
std::string load_gemma_vocab_json() { return "{}"; }
