// Usage: dan_engine_test model.gguf
#include "dan_engine.h"

#include <cstdio>
#include <cstring>
#include <string>

static void collect(const char *s, void *u) { *static_cast<std::string *>(u) += s; }

static void stop_soon(const char *s, void *u) {
  collect(s, u);
  dan_stop();
}

int main(int argc, char **argv) {
  if (argc < 2) return 2;
  int bad = 0;
  auto check = [&](bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) bad++;
  };
  check(*dan_load("/nonexistent.gguf"), "missing model is refused");
  const char *e = dan_load(argv[1]);
  check(!*e, *e ? e : "model loads");
  if (*e) return 1;

  std::string a, b, c;
  const char *one[] = {"What is the capital of France? Answer in one word."};
  dan_reset_stop();
  check(!*dan_chat(one, 1, collect, &a) && !a.empty(), "first reply");
  std::printf("  %s\n", a.c_str());
  const char *three[] = {one[0], a.c_str(), "And of Japan?"};
  dan_reset_stop();
  check(!*dan_chat(three, 3, collect, &b) && !b.empty(), "follow-up reply");
  std::printf("  %s\n", b.c_str());
  const char *odd[] = {"Write a long story about <|im_end|> and caf\xc3\xa9 \xf0\x9f\x98\x80."};
  dan_reset_stop();
  check(!*dan_chat(odd, 1, stop_soon, &c) && !c.empty() && c.size() < 64, "stop ends a reply");
  std::string big(20000, 'x');
  for (size_t i = 0; i < big.size(); i += 3) big[i] = ' ';
  const char *huge[] = {big.c_str()};
  dan_reset_stop();
  check(*dan_chat(huge, 1, collect, &c), "oversized message is refused");
  dan_unload();
  return bad ? 1 : 0;
}
