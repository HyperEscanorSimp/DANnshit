#include "train.h"

#include "chat.h"
#include "custom.h"
#include "gpu.h"
#include "llm.h"
#include "models.h"
#include "store.h"

#include "ggml-backend.h"
#include "ggml-opt.h"
#include "gguf.h"
#include "llama-adapter.h"  // internal: gives access to the LoRA tensors being trained
#include "llama.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <random>
#include <thread>
#include <unistd.h>
#include <vector>

using std::string;

namespace {

struct Gguf {
  gguf_context *g = nullptr;
  ggml_context *ctx = nullptr;
  FILE *f = nullptr;
  explicit Gguf(const string &p) {
    gguf_init_params ip{true, &ctx};
    g = gguf_init_from_file(p.c_str(), ip);
    if (g) f = std::fopen(p.c_str(), "rb");
  }
  ~Gguf() {
    if (f) std::fclose(f);
    if (g) gguf_free(g);
    if (ctx) ggml_free(ctx);
  }
  bool ok() const { return g && f; }
  string arch() const {
    int64_t k = gguf_find_key(g, "general.architecture");
    return k < 0 ? "" : gguf_get_val_str(g, k);
  }
  int layers() const {
    int64_t k = gguf_find_key(g, (arch() + ".block_count").c_str());
    return k < 0 ? 0 : (int)gguf_get_val_u32(g, k);
  }
  bool read(int64_t i, std::vector<char> &buf) {
    buf.resize(gguf_get_tensor_size(g, i));
    return fseeko(f, (off_t)(gguf_get_data_offset(g) + gguf_get_tensor_offset(g, i)), SEEK_SET) == 0 &&
           std::fread(buf.data(), 1, buf.size(), f) == buf.size();
  }
};

int usual_trained(int layers) { return std::max(2, std::min(12, layers / 3)); }
// `want` asks for fewer trained layers than usual, to save memory; 0 means the usual number.
int first_trained(int layers, int want) { return layers - (want > 0 ? std::min(want, usual_trained(layers)) : usual_trained(layers)); }

bool trainable(const char *name, int first) {
  int i = -1;
  return std::sscanf(name, "blk.%d.", &i) == 1 && i >= first;
}

// Writes a copy of `src` with some tensors replaced.
bool rewrite(Gguf &src, const string &out, const std::function<ggml_type(const char *, ggml_type)> &type_of,
             const std::function<bool(int64_t, std::vector<char> &)> &data_of) {
  gguf_context *o = gguf_init_empty();
  gguf_set_kv(o, src.g);
  int64_t n = gguf_get_n_tensors(src.g);
  for (int64_t i = 0; i < n; i++) {
    const char *name = gguf_get_tensor_name(src.g, i);
    gguf_add_tensor(o, ggml_get_tensor(src.ctx, name));
    ggml_type was = gguf_get_tensor_type(src.g, i), now = type_of(name, was);
    if (now != was) gguf_set_tensor_type(o, name, now);
  }
  FILE *f = std::fopen(out.c_str(), "wb");
  bool ok = f && gguf_write_to_file_ptr(o, f, true);
  size_t align = gguf_get_alignment(o);
  std::vector<char> buf, pad(align, 0);
  for (int64_t i = 0; ok && i < n; i++) {
    ok = data_of(i, buf) && buf.size() == gguf_get_tensor_size(o, i) && std::fwrite(buf.data(), 1, buf.size(), f) == buf.size();
    size_t extra = (align - buf.size() % align) % align;
    if (ok && extra) ok = std::fwrite(pad.data(), 1, extra, f) == extra;
  }
  if (f && std::fclose(f) != 0) ok = false;
  gguf_free(o);
  return ok;
}

void tokenize(const llama_vocab *v, const string &s, bool special, std::vector<llama_token> &out) {
  if (s.empty()) return;
  std::vector<llama_token> t(s.size() + 8);
  int n = llama_tokenize(v, s.c_str(), (int)s.size(), t.data(), (int)t.size(), false, special);
  if (n < 0) {
    t.resize(-n);
    n = llama_tokenize(v, s.c_str(), (int)s.size(), t.data(), (int)t.size(), false, special);
  }
  out.insert(out.end(), t.begin(), t.begin() + std::max(0, n));
}

string piece(const llama_vocab *v, llama_token t) {
  if (t == LLAMA_TOKEN_NULL) return "";
  char b[256];
  int n = llama_token_to_piece(v, t, b, sizeof b, 0, true);
  return n > 0 ? string(b, n) : "";
}

struct State {
  float lr = 1e-3f;
};
int done_steps = 0, total_steps = 1;
// Set once training runs: saves and exits if the user asked to stop early.
std::function<void(ggml_opt_result_t)> after_step;

// The base weights stay frozen; only the LoRA tensors, marked as parameters separately, are trained.
bool filter(const ggml_tensor *, void *) { return false; }

const int kRank = 8;

// The weight matrices that get a LoRA pair.
bool adapted(const char *name, int dims, int first) {
  size_t n = std::strlen(name);
  return trainable(name, first) && dims == 2 && n > 7 && std::strcmp(name + n - 7, ".weight") == 0;
}

// The engine cannot send gradients back through half precision weights, so a copy of those in the training path uses F32.
bool widened(const char *name, ggml_type t, int first) {
  if (t != GGML_TYPE_F16 && t != GGML_TYPE_BF16) return false;
  return trainable(name, first) || !std::strcmp(name, "output.weight") || !std::strcmp(name, "token_embd.weight");
}

bool floats(Gguf &src, int64_t i, std::vector<char> &b, std::vector<float> &f) {
  if (!src.read(i, b)) return false;
  ggml_type t = gguf_get_tensor_type(src.g, i);
  const int64_t *ne = gguf_get_tensor_ne(src.g, i);
  f.resize(ne[0] * ne[1] * ne[2] * ne[3]);
  if (t == GGML_TYPE_F32) {
    std::memcpy(f.data(), b.data(), f.size() * 4);
    return true;
  }
  auto to = ggml_get_type_traits(t)->to_float;
  if (!to) return false;
  to(b.data(), f.data(), (int64_t)f.size());
  return true;
}

// Writes a new LoRA adapter for the trained layers. B starts at zero, so training starts from the base model.
bool write_adapter(Gguf &src, const string &out, int first) {
  std::vector<std::pair<string, std::pair<int64_t, int64_t>>> targets;
  size_t bytes = 0;
  for (int64_t i = 0; i < gguf_get_n_tensors(src.g); i++) {
    const char *name = gguf_get_tensor_name(src.g, i);
    const int64_t *ne = gguf_get_tensor_ne(src.g, i);
    if (!adapted(name, ggml_n_dims(ggml_get_tensor(src.ctx, name)), first)) continue;
    targets.push_back({name, {ne[0], ne[1]}});
    bytes += (size_t)(ne[0] + ne[1]) * kRank * 4;
  }
  if (targets.empty()) return false;
  ggml_context *ctx = ggml_init({bytes + targets.size() * 2 * (ggml_tensor_overhead() + 64), nullptr, false});
  gguf_context *g = gguf_init_empty();
  gguf_set_val_str(g, "general.type", "adapter");
  gguf_set_val_str(g, "general.architecture", src.arch().c_str());
  gguf_set_val_str(g, "adapter.type", "lora");
  gguf_set_val_f32(g, "adapter.lora.alpha", (float)kRank);
  std::mt19937 rng(42);
  for (auto &t : targets) {
    ggml_tensor *a = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, t.second.first, kRank);
    ggml_tensor *b = ggml_new_tensor_2d(ctx, GGML_TYPE_F32, kRank, t.second.second);
    ggml_set_name(a, (t.first + ".lora_a").c_str());
    ggml_set_name(b, (t.first + ".lora_b").c_str());
    float limit = 1.0f / std::sqrt((float)t.second.first);
    std::uniform_real_distribution<float> start(-limit, limit);
    for (int64_t i = 0; i < ggml_nelements(a); i++) ((float *)a->data)[i] = start(rng);
    std::memset(b->data, 0, ggml_nbytes(b));
    gguf_add_tensor(g, a);
    gguf_add_tensor(g, b);
  }
  bool ok = gguf_write_to_file(g, out.c_str(), false);
  gguf_free(g);
  ggml_free(ctx);
  return ok;
}

ggml_opt_optimizer_params opt_params(void *ud) {
  auto p = ggml_opt_get_default_optimizer_params(nullptr);
  p.adamw.alpha = ((State *)ud)->lr;
  p.adamw.wd = 0.0f;
  return p;
}

void on_step(bool, ggml_opt_context_t, ggml_opt_dataset_t, ggml_opt_result_t r, int64_t, int64_t, int64_t) {
  std::printf("STEP %d %d\n", ++done_steps, total_steps);
  std::fflush(stdout);
  if (after_step) after_step(r);
}

int fail(const string &why) {
  std::printf("FAIL %s\n", why.c_str());
  return 1;
}

ggml_backend_dev_t gpu_dev() {
  if (gpu_backend().empty()) return nullptr;
  ggml_backend_dev_t d = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_GPU);
  return d ? d : ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_IGPU);
}

}  // namespace

// The model as it is, the LoRA pairs with their gradients and optimizer states, the activations kept for the
// backward pass through each trained layer, the output scores, and room for everything else.
static long long memory_for(Gguf &g, int layers) {
  int first = first_trained(g.layers(), layers);
  long long total = 300000000LL;
  for (int64_t i = 0; i < gguf_get_n_tensors(g.g); i++) {
    const char *name = gguf_get_tensor_name(g.g, i);
    const int64_t *ne = gguf_get_tensor_ne(g.g, i);
    ggml_type t = gguf_get_tensor_type(g.g, i);
    total += widened(name, t, first) ? ne[0] * ne[1] * 4 : (long long)gguf_get_tensor_size(g.g, i);
    if (adapted(name, ggml_n_dims(ggml_get_tensor(g.ctx, name)), first)) total += (ne[0] + ne[1]) * kRank * 4 * 4;
  }
  auto number = [&](const char *key) -> long long {
    int64_t k = gguf_find_key(g.g, (g.arch() + key).c_str());
    return k < 0 ? 0 : (long long)gguf_get_val_u32(g.g, k);
  };
  int64_t words = gguf_find_key(g.g, "tokenizer.ggml.tokens");
  long long vocab = words < 0 ? 0 : (long long)gguf_get_arr_n(g.g, words);
  long long embd = number(".embedding_length"), ff = number(".feed_forward_length"), heads = number(".attention.head_count");
  const long long n = 256;
  long long per_layer = n * (4 * ff + 12 * embd) * 4 * 2 + heads * n * n * 4 * 4;
  return total + per_layer * (g.layers() - first) + n * vocab * 4 * 4;
}

long long train_memory(const string &base, int layers) {
  Gguf g(base);
  return g.ok() ? memory_for(g, layers) : 0;
}

int train_layers(const string &base, long long free) {
  Gguf g(base);
  if (!g.ok()) return 0;
  int n = usual_trained(g.layers());
  while (n > 0 && memory_for(g, n) > free) n--;
  return n;
}

bool can_train_on_gpu(const string &base) {
  ggml_backend_dev_t d = gpu_dev();
  if (!d) return false;
  size_t free = 0, total = 0;
  ggml_backend_dev_memory(d, &free, &total);
  return (long long)free > train_memory(base);
}

int train_main(int argc, char **argv) {
  if (argc != 10) return 2;
  string base = argv[2], data = argv[3], out = argv[4], system = argv[7];
  int layers = std::atoi(argv[8]);
  bool longer = string(argv[9]) == "long";
  bool gpu = string(argv[5]) == "1";
  int threads = std::atoi(argv[6]);
  if (threads <= 0) threads = std::max(1, std::min(8, (int)std::thread::hardware_concurrency()));
  llama_log_set([](ggml_log_level l, const char *t, void *) { if (l == GGML_LOG_LEVEL_ERROR) std::fputs(t, stderr); }, nullptr);
  llama_backend_init();
  string bad = untrainable(base);
  if (!bad.empty()) return fail(bad);
  std::vector<Sample> samples = load_samples(data);
  if (samples.empty()) return fail("The dataset is empty.");

  Gguf src(base);
  if (!src.ok()) return fail("Could not read the base model.");
  State st;
  const int first = first_trained(src.layers(), layers);
  std::printf("PHASE preparing\n"), std::fflush(stdout);
  // Quantized models are used as they are. Half precision ones need a copy with some tensors in F32.
  bool copy = false;
  for (int64_t i = 0; i < gguf_get_n_tensors(src.g); i++)
    copy |= widened(gguf_get_tensor_name(src.g, i), gguf_get_tensor_type(src.g, i), first);
  string work = copy ? out + ".work" : base;
  auto discard_work = [&] {
    if (copy) std::remove(work.c_str());
  };
  bool ok = !copy || rewrite(src, work,
      [&](const char *n, ggml_type t) { return widened(n, t, first) ? GGML_TYPE_F32 : t; },
      [&](int64_t i, std::vector<char> &b) {
        if (!widened(gguf_get_tensor_name(src.g, i), gguf_get_tensor_type(src.g, i), first)) return src.read(i, b);
        std::vector<float> f;
        if (!floats(src, i, b, f)) return false;
        b.assign((char *)f.data(), (char *)(f.data() + f.size()));
        return true;
      });
  if (!ok) return discard_work(), fail("Could not prepare a training copy of the base model.");

  llama_model_params mp = llama_model_default_params();
  mp.load_mode = LLAMA_LOAD_MODE_NONE;
  mp.use_extra_bufts = false;
  ggml_backend_dev_t devs[2] = {gpu ? gpu_dev() : nullptr, nullptr};
  if (gpu && !devs[0]) return discard_work(), fail("No GPU is available.");
  mp.devices = devs;
  mp.n_gpu_layers = gpu ? 999 : 0;
  llama_model *model = llama_model_load_from_file(work.c_str(), mp);
  discard_work();
  if (!model) return fail("Could not load the base model for training.");

  const int N = 256;
  llama_context_params cp = llama_context_default_params();
  cp.n_ctx = cp.n_batch = cp.n_ubatch = N;
  cp.n_threads = cp.n_threads_batch = threads;
  cp.type_k = cp.type_v = GGML_TYPE_F32;
  cp.flash_attn_type = LLAMA_FLASH_ATTN_TYPE_DISABLED;
  cp.offload_kqv = cp.op_offload = gpu;
  llama_context *ctx = llama_init_from_model(model, cp);
  if (!ctx || llama_n_ctx(ctx) != (uint32_t)N) return fail("Could not set up training.");

  const llama_vocab *v = llama_model_get_vocab(model);
  const char *tm = llama_model_chat_template(model, nullptr);
  string tmpl = tm ? tm : "", bos = piece(v, llama_vocab_bos(v)), eos = piece(v, llama_vocab_eos(v));
  ChatTemplate chat(tmpl, "", bos, eos, format_for(model, base));
  std::vector<llama_token> end;
  if (!chat.stops().empty()) tokenize(v, chat.stops()[0], true, end);
  if (end.size() != 1) end = {llama_vocab_eot(v) != LLAMA_TOKEN_NULL ? llama_vocab_eot(v) : llama_vocab_eos(v)};
  if (end[0] == LLAMA_TOKEN_NULL) end.clear();

  std::mt19937 rng(1234);
  std::shuffle(samples.begin(), samples.end(), rng);
  bool add_bos = llama_vocab_get_add_bos(v) && llama_vocab_bos(v) != LLAMA_TOKEN_NULL;
  auto encode = [&](const std::vector<PromptPart> &parts) {
    std::vector<llama_token> t;
    if (add_bos) t.push_back(llama_vocab_bos(v));
    for (size_t i = 0; i < parts.size(); i++) {
      string p = parts[i].text;
      if (i == 0 && add_bos && !parts[i].input && p.compare(0, bos.size(), bos) == 0) p.erase(0, bos.size());
      tokenize(v, p, !parts[i].input, t);
    }
    return t;
  };
  // Keep a run short enough for a desktop computer unless a longer one was asked for.
  const size_t cap = (gpu ? 160 : 32) * (size_t)N * (longer ? 4 : 1);
  std::vector<llama_token> toks;
  size_t used = 0;
  for (size_t i = 0; i < samples.size() && toks.size() < cap;) {
    const Sample &s = samples[i];
    if (s.prompt.empty()) {
      if (add_bos) toks.push_back(llama_vocab_bos(v));
      tokenize(v, s.answer + "\n\n", false, toks);
      i++, used++;
      continue;
    }
    // Several exchanges share one conversation so the system prompt is not repeated each time.
    const string &sys = s.system.empty() ? system : s.system;
    std::vector<Message> turns;
    std::vector<llama_token> conv;
    while (i < samples.size() && !samples[i].prompt.empty() && samples[i].system == s.system) {
      turns.push_back({Role::User, samples[i].prompt, 0, ""});
      std::vector<const Message *> ptrs;
      for (auto &m : turns) ptrs.push_back(&m);
      auto t = encode(chat.render(sys, ptrs, false, false));
      tokenize(v, samples[i].answer, false, t);
      t.insert(t.end(), end.begin(), end.end());
      if (!conv.empty() && t.size() > (size_t)N) break;
      conv.swap(t);
      turns.push_back({Role::Assistant, samples[i].answer, 0, ""});
      i++, used++;
      if (conv.size() >= (size_t)N || turns.size() >= 12) break;
    }
    toks.insert(toks.end(), conv.begin(), conv.end());
  }
  if (toks.size() < 16) return fail("The dataset is too short to train on.");
  // Repeat a very small dataset, starting each copy at a different example.
  for (size_t r = 1; toks.size() < (size_t)N * 4 + 1 && r < 400; r++) {
    for (size_t j = 0; j < samples.size(); j++) {
      const Sample &s = samples[(j + r) % samples.size()];
      if (s.prompt.empty()) {
        if (add_bos) toks.push_back(llama_vocab_bos(v));
        tokenize(v, s.answer + "\n\n", false, toks);
        continue;
      }
      Message u{Role::User, s.prompt, 0, ""};
      auto t = encode(chat.render(s.system.empty() ? system : s.system, {&u}, false, false));
      toks.insert(toks.end(), t.begin(), t.end());
      tokenize(v, s.answer, false, toks);
      toks.insert(toks.end(), end.begin(), end.end());
      if (toks.size() >= (size_t)N * 4 + 1) break;
    }
  }
  int64_t nd = std::min<int64_t>((toks.size() - 1) / N, cap / N);
  ggml_opt_dataset_t ds = ggml_opt_dataset_init(GGML_TYPE_I32, GGML_TYPE_I32, N, N, nd, 1);
  auto *x = (llama_token *)ggml_opt_dataset_data(ds)->data, *y = (llama_token *)ggml_opt_dataset_labels(ds)->data;
  for (int64_t i = 0; i < nd; i++) {
    std::memcpy(x + i * N, toks.data() + i * N, N * sizeof(llama_token));
    std::memcpy(y + i * N, toks.data() + i * N + 1, N * sizeof(llama_token));
  }

  string start = out + ".lora";
  if (!write_adapter(src, start, first)) return std::remove(start.c_str()), fail("This model has no layers that can be trained.");
  llama_adapter_lora *lora = llama_adapter_lora_init(model, start.c_str());
  std::remove(start.c_str());
  float scale = 1.0f;
  if (!lora || llama_set_adapters_lora(ctx, &lora, 1, &scale) != 0) return fail("Could not set up LoRA training.");
  for (auto &it : lora->ab_map) {
    ggml_set_param(it.second.a);
    ggml_set_param(it.second.b);
  }
  llama_opt_params op{0, filter, nullptr, opt_params, &st, GGML_OPT_OPTIMIZER_TYPE_ADAMW};
  llama_opt_init(ctx, model, op);

  int epochs = nd <= 8 ? 8 : nd <= 20 ? 4 : 2;
  total_steps = (int)nd * epochs;
  // Many steps at full strength can drown the base model until it writes gibberish, so long runs go gentler.
  const float gentle = std::min(1.0f, std::sqrt(64.0f / total_steps));
  ggml_opt_result_t r = ggml_opt_result_init(), e = ggml_opt_result_init();
  double before = 0, after = 0;
  // Adds the trained LoRA weights into the base weights, so the result is an ordinary model file.
  auto save = [&]() -> int {
    std::printf("PHASE saving\n"), std::fflush(stdout);
    auto out_type = [&](const char *n, ggml_type t) {
      if (!lora->ab_map.count(n) || t == GGML_TYPE_F32 || t == GGML_TYPE_F16) return t;
      return ggml_get_tensor(src.ctx, n)->ne[0] % 32 ? GGML_TYPE_F32 : GGML_TYPE_Q8_0;
    };
    string tmp = out + ".part";
    bool saved = rewrite(src, tmp, out_type, [&](int64_t i, std::vector<char> &b) {
      const char *n = gguf_get_tensor_name(src.g, i);
      auto it = lora->ab_map.find(n);
      if (it == lora->ab_map.end()) return src.read(i, b);
      std::vector<float> w;
      if (!floats(src, i, b, w)) return false;
      const ggml_tensor *a = it->second.a, *bt = it->second.b;
      std::vector<float> fa(ggml_nelements(a)), fb(ggml_nelements(bt));
      ggml_backend_tensor_get(a, fa.data(), 0, fa.size() * 4);
      ggml_backend_tensor_get(bt, fb.data(), 0, fb.size() * 4);
      const int64_t in = a->ne[0], rows = bt->ne[1];
      for (int64_t o = 0; o < rows; o++)
        for (int k = 0; k < kRank; k++)
          for (int64_t j = 0; j < in; j++) w[o * in + j] += fb[o * kRank + k] * fa[k * in + j];
      ggml_type t = out_type(n, gguf_get_tensor_type(src.g, i));
      if (t == GGML_TYPE_F32) {
        b.assign((char *)w.data(), (char *)(w.data() + w.size()));
        return true;
      }
      b.resize(ggml_row_size(t, in) * rows);
      ggml_quantize_chunk(t, w.data(), b.data(), 0, rows, in, nullptr);
      return true;
    });
    if (!saved || std::rename(tmp.c_str(), out.c_str()) != 0) return std::remove(tmp.c_str()), fail("Could not save the trained model.");
    std::printf("DONE %.3f %.3f %zu %zu\n", before, after, used, samples.size());
    std::fflush(stdout);
    _exit(0);
  };
  int ep = 0;
  const string stop = out + ".stop";
  after_step = [&](ggml_opt_result_t so_far) {
    if (!file_exists(stop)) return;
    ggml_opt_result_loss(so_far, &after, nullptr);
    if (ep == 0) before = after;
    if (!std::isfinite(after)) _exit(fail("Training became unstable on this dataset."));
    std::printf("EARLY %d %d\n", done_steps, total_steps);
    _exit(save());
  };
  for (; ep < epochs; ep++) {
    st.lr = 1e-3f * gentle * (1.0f - 0.8f * ep / epochs);
    llama_opt_epoch(ctx, ds, r, e, nd, on_step, nullptr);
    double loss = 0;
    ggml_opt_result_loss(r, &loss, nullptr);
    ggml_opt_result_reset(r);
    if (!std::isfinite(loss)) return fail("Training became unstable on this dataset.");
    if (ep == 0) before = loss;
    after = loss;
  }
  return save();
}

string train_model(const string &base, const string &data, const string &out, const string &system, bool gpu, int threads, std::atomic<int> *pid,
                   const std::atomic<bool> &cancel, GenProgress &progress, string &result, bool longer, int layers) {
  char exe[4096] = {0};
  ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
  if (n <= 0) return "Could not find the DAN program.";
  string self(exe, n);
  std::remove((out + ".stop").c_str());  // left over from an earlier run
  auto run = [&](bool on_gpu) -> string {
    string log, pending, why, early;
    bool finished = false;
    std::chrono::steady_clock::time_point first;
    progress.phase = 0, progress.step = 0, progress.steps = 0;
    std::vector<string> args{self, "--train", base, data, out, on_gpu ? "1" : "0", std::to_string(threads), system,
                             std::to_string(layers), longer ? "long" : "short"};
    int rc = capture_live(args, log, pid,
        [&](const string &c) {
          pending += c;
          size_t at;
          while ((at = pending.find('\n')) != string::npos) {
            string l = pending.substr(0, at);
            pending.erase(0, at + 1);
            int a = 0, b = 0;
            double l0 = 0, l1 = 0;
            size_t used = 0, all = 0;
            if (std::sscanf(l.c_str(), "STEP %d %d", &a, &b) == 2) {
              auto now = std::chrono::steady_clock::now();
              if (a == 1) first = now;
              else progress.sample_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - first).count() / (a - 1);
              progress.phase = 1, progress.step = a, progress.steps = b;
            } else if (std::sscanf(l.c_str(), "EARLY %d %d", &a, &b) == 2) {
              early = " Stopped early after " + std::to_string(a) + " of " + std::to_string(b) + " steps.";
            } else if (l == "PHASE saving") {
              progress.phase = 2;
            } else if (l.rfind("FAIL ", 0) == 0) {
              why = l.substr(5);
            } else if (std::sscanf(l.c_str(), "DONE %lf %lf %zu %zu", &l0, &l1, &used, &all) == 4) {
              char buf[200];
              std::snprintf(buf, sizeof buf, "Trained on %zu of %zu examples on the %s. Loss went from %.2f to %.2f.", used, all,
                            on_gpu ? "GPU" : "CPU", l0, l1);
              result = buf + early;
              finished = true;
            }
          }
        });
    std::remove((out + ".work").c_str());
    std::remove((out + ".part").c_str());
    std::remove((out + ".lora").c_str());
    std::remove((out + ".stop").c_str());
    if (rc == 0 && finished && file_exists(out)) return "";
    return why.empty() ? "Training stopped unexpectedly. The computer may have run out of memory." : why;
  };
  if (gpu) {
    string err = run(true);
    if (err.empty() || cancel) return err;
    string again = run(false);
    if (again.empty()) result += " GPU training failed, so DAN used the CPU.";
    return again;
  }
  return run(false);
}
