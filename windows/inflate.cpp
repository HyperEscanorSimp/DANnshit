// A small DEFLATE decoder behind the few zlib calls upload.cpp uses.
#include "win.h"

#include <algorithm>
#include <cstring>

namespace {

struct ZStream {
  const unsigned char *next_in;
  unsigned avail_in;
  unsigned long total_in;
  unsigned char *next_out;
  unsigned avail_out;
  unsigned long total_out;
  const char *msg;
  void *state, *zalloc, *zfree, *opaque;
  int data_type;
  unsigned long adler, reserved;
};

struct Huff {
  short count[16], sym[288];
  bool build(const unsigned char *len, int n) {
    memset(count, 0, sizeof count);
    for (int i = 0; i < n; i++) count[len[i]]++;
    count[0] = 0;
    int left = 1;
    for (int i = 1; i < 16; i++) {
      left = (left << 1) - count[i];
      if (left < 0) return false;
    }
    short offs[16] = {0};
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + count[i];
    for (int i = 0; i < n; i++)
      if (len[i]) sym[offs[len[i]]++] = (short)i;
    return true;
  }
};

struct State {
  bool raw = false, started = false;
  std::vector<unsigned char> out;
  size_t pos = 0;
  const unsigned char *in = nullptr;
  size_t n = 0, at = 0;
  unsigned bits = 0, nbits = 0;
  bool bad = false;

  unsigned get(int k) {
    while (nbits < (unsigned)k) {
      if (at >= n) return bad = true, 0;
      bits |= (unsigned)in[at++] << nbits;
      nbits += 8;
    }
    unsigned v = bits & ((1u << k) - 1);
    bits >>= k, nbits -= k;
    return v;
  }
  int decode(const Huff &h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
      code |= get(1);
      if (bad) return -1;
      int c = h.count[len];
      if (code - c < first) return h.sym[index + (code - first)];
      index += c, first = (first + c) << 1, code <<= 1;
    }
    return bad = true, -1;
  }
  void codes(const Huff &l, const Huff &d) {
    static const short lb[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short le[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short db[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const short de[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
      int s = decode(l);
      if (bad || s == 256) return;
      if (s < 256) {
        out.push_back((unsigned char)s);
        continue;
      }
      s -= 257;
      if (s >= 29) return void(bad = true);
      int len = lb[s] + get(le[s]);
      int ds = decode(d);
      if (bad || ds >= 30) return void(bad = true);
      size_t dist = db[ds] + get(de[ds]);
      if (bad || dist > out.size() || out.size() > (300u << 20)) return void(bad = true);
      size_t from = out.size() - dist;
      for (int i = 0; i < len; i++) out.push_back(out[from + i]);
    }
  }
  void run() {
    if (!raw) {
      if (n < 2 || (in[0] & 15) != 8 || ((in[0] << 8) | in[1]) % 31) return;
      at = 2;
    }
    int last;
    do {
      last = get(1);
      int type = get(2);
      if (bad) return;
      if (type == 0) {
        bits = nbits = 0;
        if (at + 4 > n) return;
        unsigned len = in[at] | in[at + 1] << 8;
        at += 4;
        if (at + len > n) return;
        out.insert(out.end(), in + at, in + at + len);
        at += len;
      } else if (type == 1) {
        unsigned char ll[288], dl[30];
        for (int i = 0; i < 288; i++) ll[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        memset(dl, 5, 30);
        Huff l, d;
        l.build(ll, 288), d.build(dl, 30);
        codes(l, d);
      } else if (type == 2) {
        static const unsigned char order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        int nl = get(5) + 257, nd = get(5) + 1, nc = get(4) + 4;
        if (nl > 286 || nd > 30) return;
        unsigned char cl[19] = {0};
        for (int i = 0; i < nc; i++) cl[order[i]] = get(3);
        Huff c;
        if (bad || !c.build(cl, 19)) return;
        unsigned char lens[320] = {0};
        for (int i = 0; i < nl + nd;) {
          int s = decode(c);
          if (bad) return;
          if (s < 16) {
            lens[i++] = (unsigned char)s;
            continue;
          }
          unsigned char v = 0;
          int rep;
          if (s == 16) {
            if (!i) return;
            v = lens[i - 1], rep = 3 + get(2);
          } else if (s == 17) rep = 3 + get(3);
          else rep = 11 + get(7);
          if (i + rep > nl + nd) return;
          while (rep--) lens[i++] = v;
        }
        Huff l, d;
        if (!l.build(lens, nl) || !d.build(lens + nl, nd)) return;
        codes(l, d);
      } else return;
      if (bad) return;
    } while (!last);
  }
};

int init(ZStream *z, int bits, const char *, int) {
  auto *s = new State;
  s->raw = bits < 0;
  z->state = s;
  return 0;
}

int inflate(ZStream *z, int) {
  auto *s = (State *)z->state;
  if (!s->started) {
    s->started = true;
    s->in = z->next_in, s->n = z->avail_in;
    s->run();
  }
  size_t k = std::min<size_t>(z->avail_out, s->out.size() - s->pos);
  if (k) memcpy(z->next_out, s->out.data() + s->pos, k);
  s->pos += k, z->next_out += k, z->avail_out -= (unsigned)k;
  return s->pos == s->out.size() ? 1 : 0;
}

int end(ZStream *z) {
  delete (State *)z->state;
  return 0;
}

}  // namespace

void *dan::zlib_symbol(const char *n) {
  if (!strcmp(n, "inflateInit2_")) return (void *)init;
  if (!strcmp(n, "inflate")) return (void *)inflate;
  if (!strcmp(n, "inflateEnd")) return (void *)end;
  return nullptr;
}
