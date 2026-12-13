// SFERA: independent lossless codecs. No compression libraries are used.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace sfera {
using Bytes = std::vector<uint8_t>;
constexpr size_t MAX_FILE = 100u * 1024 * 1024;
constexpr size_t BLOCK = 1024u * 1024;
struct Invalid : std::runtime_error { using std::runtime_error::runtime_error; };

uint32_t hash32(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu;
    return x ^ (x >> 16);
}
uint32_t load32(const uint8_t* p) {
    uint32_t x; std::memcpy(&x, p, 4); return x;
}
uint32_t checksum(const uint8_t* p, size_t n) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t x = i;
            for (int b = 0; b < 8; ++b) x = (x >> 1) ^ (0xedb88320u & (0u - (x & 1)));
            t[i] = x;
        }
        return t;
    }();
    uint32_t crc = ~0u;
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 255] ^ (crc >> 8);
    return ~crc;
}
void put32(Bytes& b, uint32_t x) {
    for (int i = 0; i < 4; ++i) { b.push_back(uint8_t(x)); x >>= 8; }
}
void varint(Bytes& b, uint64_t x) {
    while (x >= 128) { b.push_back(uint8_t(x) | 128); x >>= 7; }
    b.push_back(uint8_t(x));
}
struct Reader {
    const uint8_t* p; size_t n, pos = 0;
    uint8_t byte() { if (pos == n) throw Invalid("Truncated archive"); return p[pos++]; }
    uint32_t u32() { uint32_t x = 0; for (int i = 0; i < 4; ++i) x |= uint32_t(byte()) << (8 * i); return x; }
    uint64_t var() {
        uint64_t x = 0;
        for (int s = 0; s <= 56; s += 7) {
            uint8_t c = byte(); x |= uint64_t(c & 127) << s;
            if (!(c & 128)) return x;
        }
        throw Invalid("Invalid integer");
    }
    Bytes take(size_t count) {
        if (count > n - pos) throw Invalid("Truncated block");
        Bytes b(p + pos, p + pos + count); pos += count; return b;
    }
};

// Carry-aware byte range coder; probabilities are independently adapted.
struct Encoder {
    uint64_t low = 0; uint32_t range = ~0u;
    uint8_t cache = 0; size_t pending = 1; Bytes out;
    void shift() {
        uint32_t lo = uint32_t(low), carry = uint32_t(low >> 32);
        if (lo < 0xff000000u || carry) {
            uint8_t c = cache;
            do { out.push_back(uint8_t(c + carry)); c = 255; } while (--pending);
            cache = uint8_t(lo >> 24);
        }
        ++pending; low = uint32_t(lo << 8);
    }
    void normalize() { while (range < (1u << 24)) { range <<= 8; shift(); } }
    void bit(uint16_t& p, unsigned b, unsigned rate = 5) {
        uint32_t bound = (range >> 12) * p;
        if (!b) { range = bound; p += (4096 - p) >> rate; }
        else { low += bound; range -= bound; p -= p >> rate; }
        normalize();
    }
    void probability(unsigned p, unsigned b) {
        uint32_t bound = (range >> 12) * std::clamp(p, 1u, 4095u);
        if (!b) range = bound; else { low += bound; range -= bound; }
        normalize();
    }
    void symbol(unsigned cum, unsigned freq, unsigned total) {
        range /= total; low += uint64_t(cum) * range; range *= freq; normalize();
    }
    Bytes finish() { for (int i = 0; i < 5; ++i) shift(); return std::move(out); }
};
struct Decoder {
    Reader in; uint32_t range = ~0u, code = 0;
    explicit Decoder(const Bytes& b) : in{b.data(), b.size()} {
        if (in.byte() != 0) throw Invalid("Invalid range stream");
        for (int i = 0; i < 4; ++i) code = (code << 8) | in.byte();
    }
    void normalize() { while (range < (1u << 24)) { range <<= 8; code = (code << 8) | in.byte(); } }
    unsigned bit(uint16_t& p, unsigned rate = 5) {
        uint32_t bound = (range >> 12) * p; unsigned b = code >= bound;
        if (!b) { range = bound; p += (4096 - p) >> rate; }
        else { code -= bound; range -= bound; p -= p >> rate; }
        normalize(); return b;
    }
    unsigned probability(unsigned p) {
        uint32_t bound = (range >> 12) * std::clamp(p, 1u, 4095u);
        unsigned b = code >= bound;
        if (!b) range = bound; else { code -= bound; range -= bound; }
        normalize(); return b;
    }
    unsigned target(unsigned total) { range /= total; return code / range; }
    void symbol(unsigned cum, unsigned freq) { code -= cum * range; range *= freq; normalize(); }
    void end() const { if (in.pos != in.n) throw Invalid("Trailing range data"); }
};
using Probs = std::vector<uint16_t>;
void encode_tree(Encoder& e, Probs& p, size_t base, unsigned value, unsigned bits) {
    unsigned node = 1;
    for (int i = int(bits) - 1; i >= 0; --i) {
        unsigned b = (value >> i) & 1; e.bit(p[base + node], b); node = node * 2 + b;
    }
}
unsigned decode_tree(Decoder& d, Probs& p, size_t base, unsigned bits) {
    unsigned node = 1;
    for (unsigned i = 0; i < bits; ++i) node = node * 2 + d.bit(p[base + node]);
    return node - (1u << bits);
}
void encode_number(Encoder& e, Probs& p, size_t base, uint32_t value) {
    // Elias gamma with independently modelled exponent and mantissa bits.
    unsigned bits = 0;
    for (uint32_t x = value; x >>= 1;) ++bits;
    for (unsigned i = 0; i < bits; ++i) e.bit(p[base + i], 1);
    e.bit(p[base + bits], 0);
    for (int i = int(bits) - 1; i >= 0; --i) e.bit(p[base + 32 + unsigned(i)], (value >> i) & 1);
}
uint32_t decode_number(Decoder& d, Probs& p, size_t base, uint32_t limit) {
    unsigned bits = 0;
    while (d.bit(p[base + bits])) { if (++bits > 26) throw Invalid("Integer too large"); }
    uint32_t x = 1;
    for (int i = int(bits) - 1; i >= 0; --i) x = x * 2 + d.bit(p[base + 32 + unsigned(i)]);
    if (x > limit) throw Invalid("Integer exceeds block");
    return x;
}

// Lazy LZ parsing, hash chains, four repeated distances and order-1 literals.
Bytes lz_encode_bounded(const Bytes& src, unsigned max_chain) {
    const size_t n = src.size();
    std::vector<int32_t> head(1u << 19, -1), chain(n, -1);
    Probs lit(256 * 256, 2048), model(1024, 2048);
    Encoder e; std::array<uint32_t, 4> reps{1, 1, 1, 1};
    unsigned prev = 0, state = 0;
    auto insert = [&](size_t pos) {
        if (pos + 4 > n) return;
        unsigned h = hash32(load32(src.data() + pos)) & (head.size() - 1);
        chain[pos] = head[h]; head[h] = int32_t(pos);
    };
    auto find = [&](size_t pos) {
        std::pair<uint32_t, uint32_t> best{0, 0};
        if (pos + 4 > n) return best;
        auto check = [&](size_t at) {
            size_t max = n - pos, len = 0;
            if (src[at + best.first] != src[pos + best.first]) return;
            while (len + 8 <= max) {
                uint64_t a, b; std::memcpy(&a, src.data() + at + len, 8); std::memcpy(&b, src.data() + pos + len, 8);
                if (a != b) break; len += 8;
            }
            while (len < max && src[at + len] == src[pos + len]) ++len;
            if (len > best.first) best = {uint32_t(len), uint32_t(pos - at)};
        };
        for (auto dist : reps) { if (dist <= pos) check(pos - dist); if (best.first == n - pos) return best; }
        int32_t at = head[hash32(load32(src.data() + pos)) & (head.size() - 1)];
        for (unsigned tries = 0; at >= 0 && pos - size_t(at) <= (1u << 21) && tries < max_chain; ++tries) {
            check(size_t(at)); if (best.first >= 4096 || best.first == n - pos) break; at = chain[size_t(at)];
        }
        if (best.first < 4) best.first = 0;
        return best;
    };
    size_t pos = 0;
    while (pos < n) {
        auto best = find(pos); insert(pos);
        if (best.first >= 4 && best.first < 512 && pos + 1 < n) {
            auto next = find(pos + 1);
            if (next.first > best.first + 1) best.first = 0;
        }
        e.bit(model[state], best.first != 0);
        if (!best.first) {
            encode_tree(e, lit, prev * 256, src[pos], 8);
            prev = src[pos++]; state = (state << 1) & 7;
        } else {
            unsigned rep = 4;
            for (unsigned k = 0; k < 4; ++k) if (reps[k] == best.second) { rep = k; break; }
            e.bit(model[16 + state], rep < 4);
            if (rep < 4) encode_tree(e, model, 32, rep, 2);
            else encode_number(e, model, 192, best.second);
            encode_number(e, model, 64 + (rep < 4 ? 64 : 0), best.first - 3);
            uint32_t dist = best.second;
            for (unsigned k = rep < 4 ? rep : 3; k > 0; --k) reps[k] = reps[k - 1];
            reps[0] = dist;
            for (size_t k = 1; k < best.first; ++k) insert(pos + k);
            pos += best.first; prev = src[pos - 1]; state = ((state << 1) | 1) & 7;
        }
    }
    return e.finish();
}
Bytes lz_encode(const Bytes& src) { return lz_encode_bounded(src, 96); }
Bytes lz_decode(const Bytes& payload, size_t n) {
    Decoder d(payload); Probs lit(256 * 256, 2048), model(1024, 2048);
    std::array<uint32_t, 4> reps{1, 1, 1, 1}; unsigned prev = 0, state = 0;
    Bytes out; out.reserve(n);
    while (out.size() < n) {
        if (!d.bit(model[state])) {
            prev = decode_tree(d, lit, prev * 256, 8); out.push_back(uint8_t(prev)); state = (state << 1) & 7;
        } else {
            bool repeated = d.bit(model[16 + state]);
            unsigned rep = repeated ? decode_tree(d, model, 32, 2) : 4;
            uint32_t dist = repeated ? reps[rep] : decode_number(d, model, 192, uint32_t(out.size()));
            uint32_t len = decode_number(d, model, 64 + (repeated ? 64 : 0), uint32_t(n)) + 3;
            if (dist > out.size() || !dist || len > n - out.size()) throw Invalid("Invalid LZ reference");
            for (unsigned k = rep < 4 ? rep : 3; k > 0; --k) reps[k] = reps[k - 1];
            reps[0] = dist;
            size_t pos = out.size(); out.resize(pos + len);
            if (dist == 1) std::memset(out.data() + pos, out[pos - 1], len);
            else for (size_t k = 0; k < len; ++k) out[pos + k] = out[pos + k - dist];
            prev = out.back(); state = ((state << 1) | 1) & 7;
        }
    }
    d.end(); return out;
}

// Context mixing: orders 0, 1, 2, 4 and a word context; no trained dictionaries.
struct State {
    uint16_t probability = 2048, count = 0;
    void update(unsigned bit) {
        unsigned rate = count < 16 ? 3 : count < 64 ? 4 : 5;
        if (!bit) probability += (4096 - probability) >> rate;
        else probability -= probability >> rate;
        if (count < 1023) ++count;
    }
};
struct ContextModel {
    std::vector<State> order0{256}, order1{65536}, order2{1u << 19}, order4{1u << 20}, words{1u << 19};
    uint32_t history = 0, word = 0, lastword = 0;
    unsigned prediction(unsigned prefix, std::array<State*, 5>& s) {
        s = {&order0[prefix], &order1[((history & 255) << 8) | prefix],
             &order2[hash32((history & 65535) * 257u + prefix) & (order2.size() - 1)],
             &order4[hash32(history * 257u + prefix) & (order4.size() - 1)],
             &words[hash32((word ? word : lastword) * 257u + prefix) & (words.size() - 1)]};
        unsigned p = s[0]->probability;
        constexpr unsigned prior[5] = {1, 12, 12, 18, 32};
        for (unsigned i = 1; i < s.size(); ++i) {
            unsigned c = std::min<unsigned>(s[i]->count, 256);
            p = (p * prior[i] + s[i]->probability * c) / (prior[i] + c);
        }
        return p;
    }
    void byte(unsigned c) {
        history = (history << 8) | c;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 128) word = (word * 263 + (c | 32)) & 0x7fffffffu;
        else { if (word) lastword = word; word = 0; }
    }
};
Bytes cm_encode(const Bytes& src) {
    ContextModel m; Encoder e; std::array<State*, 5> states;
    for (unsigned c : src) {
        unsigned prefix = 1;
        for (int i = 7; i >= 0; --i) {
            unsigned p = m.prediction(prefix, states), bit = (c >> i) & 1;
            e.probability(p, bit); for (auto s : states) s->update(bit);
            prefix = prefix * 2 + bit;
        }
        m.byte(c);
    }
    return e.finish();
}
Bytes cm_decode(const Bytes& payload, size_t n) {
    ContextModel m; Decoder d(payload); std::array<State*, 5> states; Bytes out(n);
    for (auto& c : out) {
        unsigned prefix = 1;
        for (unsigned i = 0; i < 8; ++i) {
            unsigned p = m.prediction(prefix, states), bit = d.probability(p);
            for (auto s : states) s->update(bit); prefix = prefix * 2 + bit;
        }
        c = uint8_t(prefix - 256); m.byte(c);
    }
    d.end(); return out;
}

// Burrows-Wheeler: prefix doubling and counting sort, O(n log n), O(n) memory.
std::pair<Bytes, uint32_t> bwt(const Bytes& src) {
    const size_t n = src.size();
    std::vector<uint32_t> p(n), cls(n), next(n), shifted(n), count(std::max<size_t>(256, n));
    for (auto c : src) ++count[c];
    for (size_t i = 1; i < 256; ++i) count[i] += count[i - 1];
    for (size_t i = 0; i < n; ++i) p[--count[src[i]]] = uint32_t(i);
    unsigned classes = 1; cls[p[0]] = 0;
    for (size_t i = 1; i < n; ++i) { if (src[p[i]] != src[p[i - 1]]) ++classes; cls[p[i]] = classes - 1; }
    for (size_t len = 1; len < n && classes < n; len *= 2) {
        for (size_t i = 0; i < n; ++i) shifted[i] = uint32_t((p[i] + n - len) % n);
        std::fill(count.begin(), count.begin() + classes, 0);
        for (auto pos : shifted) ++count[cls[pos]];
        for (unsigned i = 1; i < classes; ++i) count[i] += count[i - 1];
        for (size_t i = n; i-- > 0;) { auto pos = shifted[i]; p[--count[cls[pos]]] = pos; }
        unsigned groups = 1; next[p[0]] = 0;
        for (size_t i = 1; i < n; ++i) {
            auto a = p[i - 1], b = p[i];
            if (cls[a] != cls[b] || cls[(a + len) % n] != cls[(b + len) % n]) ++groups;
            next[b] = groups - 1;
        }
        cls.swap(next); classes = groups;
    }
    Bytes out(n); uint32_t primary = 0;
    for (size_t i = 0; i < n; ++i) {
        out[i] = src[(p[i] + n - 1) % n]; if (!p[i]) primary = uint32_t(i);
    }
    return {std::move(out), primary};
}
Bytes unbwt(const Bytes& src, uint32_t primary) {
    size_t n = src.size(); if (!n || primary >= n) throw Invalid("Invalid BWT index");
    std::array<uint32_t, 256> count{}, start{};
    for (auto c : src) ++count[c];
    for (unsigned i = 1; i < 256; ++i) start[i] = start[i - 1] + count[i - 1];
    std::vector<uint32_t> lf(n);
    for (size_t i = 0; i < n; ++i) lf[i] = start[src[i]]++;
    Bytes out(n); uint32_t pos = primary;
    for (size_t i = n; i-- > 0;) { out[i] = src[pos]; pos = lf[pos]; }
    return out;
}
struct Frequencies {
    static constexpr unsigned N = 258;
    std::array<unsigned, N> freq; std::array<unsigned, N + 1> tree{}; unsigned total = N;
    Frequencies() { freq.fill(1); rebuild(); }
    void rebuild() {
        tree.fill(0); total = 0;
        for (unsigned i = 0; i < N; ++i) {
            total += freq[i]; for (unsigned j = i + 1; j <= N; j += j & -j) tree[j] += freq[i];
        }
    }
    unsigned cumulative(unsigned s) const { unsigned n = 0; for (; s; s -= s & -s) n += tree[s]; return n; }
    unsigned find(unsigned value) const {
        if (value >= total) throw Invalid("Invalid entropy symbol");
        unsigned idx = 0;
        for (unsigned bit = 256; bit; bit >>= 1) {
            unsigned next = idx + bit;
            if (next <= N && tree[next] <= value) { value -= tree[next]; idx = next; }
        }
        return idx;
    }
    void update(unsigned s) {
        freq[s] += 4; total += 4;
        for (unsigned j = s + 1; j <= N; j += j & -j) tree[j] += 4;
        if (total >= 16384) { for (auto& x : freq) x = (x + 1) / 2; rebuild(); }
    }
};
Bytes bwt_encode(const Bytes& src) {
    auto [sorted, primary] = bwt(src); Encoder e; Frequencies models[2]; unsigned state = 0;
    auto symbol = [&](unsigned s) {
        auto& m = models[state]; e.symbol(m.cumulative(s), m.freq[s], m.total); m.update(s); state = s < 2;
    };
    std::array<uint8_t, 256> list; std::iota(list.begin(), list.end(), uint8_t(0));
    unsigned run = 0;
    auto flush = [&] {
        if (!run) return;
        unsigned x = run - 1;
        while (true) { symbol(x & 1); if (x < 2) break; x = (x - 2) / 2; }
        run = 0;
    };
    for (auto c : sorted) {
        unsigned k = 0; while (list[k] != c) ++k;
        if (!k) { ++run; continue; }
        flush(); symbol(k + 1);
        std::memmove(list.data() + 1, list.data(), k); list[0] = c;
    }
    flush(); symbol(257); Bytes out; varint(out, primary); auto coded = e.finish();
    out.insert(out.end(), coded.begin(), coded.end()); return out;
}
Bytes bwt_decode(const Bytes& payload, size_t n) {
    Reader r{payload.data(), payload.size()}; uint64_t primary = r.var();
    if (primary >= n) throw Invalid("Invalid BWT primary index");
    Bytes coded = r.take(r.n - r.pos); Decoder d(coded); Frequencies models[2]; unsigned state = 0;
    auto symbol = [&] {
        auto& m = models[state]; unsigned s = m.find(d.target(m.total));
        d.symbol(m.cumulative(s), m.freq[s]); m.update(s); state = s < 2; return s;
    };
    std::array<uint8_t, 256> list; std::iota(list.begin(), list.end(), uint8_t(0));
    Bytes sorted; sorted.reserve(n); uint64_t run = 0, weight = 1;
    for (;;) {
        unsigned s = symbol();
        if (s < 2) {
            run += (s + 1) * weight; weight *= 2;
            if (run > n - sorted.size() || weight > 2 * n + 2) throw Invalid("Invalid BWT run");
            continue;
        }
        sorted.insert(sorted.end(), size_t(run), list[0]); run = 0; weight = 1;
        if (s == 257) break;
        if (sorted.size() == n) throw Invalid("BWT output overflow");
        unsigned k = s - 1; uint8_t c = list[k]; sorted.push_back(c);
        std::memmove(list.data() + 1, list.data(), k); list[0] = c;
    }
    if (sorted.size() != n) throw Invalid("BWT size mismatch");
    d.end(); return unbwt(sorted, uint32_t(primary));
}

// PPM-D style escape coding with symbol exclusion. The sparse context trie is
// learned from this block alone; contexts of up to six bytes are considered.
template<unsigned MaxOrder = 6>
struct PpmModel {
    struct Node { uint32_t child = 0, next = 0, total = 0; uint16_t count = 0; uint8_t symbol = 0; };
    static constexpr unsigned ORDER = MaxOrder;
    std::vector<Node> nodes{1};
    std::array<int32_t, ORDER + 1> contexts;
    std::array<uint32_t, 256> root_children{};
    PpmModel() { contexts.fill(-1); contexts[0] = 0; nodes.reserve(1u << 20); }
    struct Distribution { unsigned total = 0, unique = 0, cumulative = 0, frequency = 0; };
    Distribution distribution(unsigned context, const std::array<bool, 256>& excluded, int symbol) const {
        Distribution d;
        for (uint32_t at = nodes[context].child; at; at = nodes[at].next) {
            auto& node = nodes[at];
            if (excluded[node.symbol]) continue;
            unsigned freq = 2u * node.count - 1;
            if (node.symbol == symbol) { d.cumulative = d.total; d.frequency = freq; }
            d.total += freq; ++d.unique;
        }
        return d;
    }
    void exclude(unsigned context, std::array<bool, 256>& excluded) const {
        for (uint32_t at = nodes[context].child; at; at = nodes[at].next) excluded[nodes[at].symbol] = true;
    }
    void update(uint8_t c) {
        std::array<int32_t, ORDER + 1> next; next.fill(-1); next[0] = 0;
        for (int order = ORDER; order >= 0; --order) {
            int32_t ctx = contexts[order]; if (ctx < 0) continue;
            uint32_t at = order == 0 ? root_children[c] : nodes[size_t(ctx)].child, previous = 0;
            if (order != 0) {
                while (at && nodes[at].symbol != c) { previous = at; at = nodes[at].next; }
            }
            if (!at) {
                at = uint32_t(nodes.size()); Node node; node.symbol = c; node.next = nodes[size_t(ctx)].child;
                nodes.push_back(node); nodes[size_t(ctx)].child = at;
                if (!order) root_children[c] = at;
            } else if (previous) {
                nodes[previous].next = nodes[at].next; nodes[at].next = nodes[size_t(ctx)].child; nodes[size_t(ctx)].child = at;
            }
            ++nodes[at].count; ++nodes[size_t(ctx)].total;
            if (nodes[size_t(ctx)].total >= 8192) {
                nodes[size_t(ctx)].total = 0;
                for (uint32_t k = nodes[size_t(ctx)].child; k; k = nodes[k].next) {
                    nodes[k].count = (nodes[k].count + 1) / 2; nodes[size_t(ctx)].total += nodes[k].count;
                }
            }
            if (order < int(ORDER)) next[order + 1] = int32_t(at);
        }
        contexts = next;
    }
};
template<unsigned Order>
Bytes ppm_encode_order(const Bytes& src) {
    PpmModel<Order> m; Encoder e;
    for (uint8_t c : src) {
        std::array<bool, 256> excluded{}; bool encoded = false;
        for (int order = PpmModel<Order>::ORDER; order >= 0; --order) {
            int32_t ctx = m.contexts[order]; if (ctx < 0) continue;
            auto d = m.distribution(unsigned(ctx), excluded, c);
            if (!d.unique) continue;
            if (d.frequency) { e.symbol(d.cumulative, d.frequency, d.total + d.unique); encoded = true; break; }
            e.symbol(d.total, d.unique, d.total + d.unique); m.exclude(unsigned(ctx), excluded);
        }
        if (!encoded) {
            unsigned cumulative = 0, total = 0;
            for (unsigned s = 0; s < 256; ++s) if (!excluded[s]) { ++total; cumulative += s < c; }
            e.symbol(cumulative, 1, total);
        }
        m.update(c);
    }
    return e.finish();
}
Bytes ppm_encode(const Bytes& src) { return ppm_encode_order<6>(src); }
Bytes ppm_encode_order4(const Bytes& src) { return ppm_encode_order<4>(src); }
Bytes ppm_encode_order5_tagged(const Bytes& src) {
    Bytes out{'P', 5};
    auto payload = ppm_encode_order<5>(src);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}
template<unsigned Order>
Bytes ppm_decode_order(const Bytes& payload, size_t n) {
    PpmModel<Order> m; Decoder d(payload); Bytes out; out.reserve(n);
    while (out.size() < n) {
        std::array<bool, 256> excluded{}; int c = -1;
        for (int order = PpmModel<Order>::ORDER; order >= 0; --order) {
            int32_t ctx = m.contexts[order]; if (ctx < 0) continue;
            auto distribution = m.distribution(unsigned(ctx), excluded, -1);
            if (!distribution.unique) continue;
            unsigned target = d.target(distribution.total + distribution.unique);
            if (target < distribution.total) {
                unsigned cumulative = 0;
                for (uint32_t at = m.nodes[size_t(ctx)].child; at; at = m.nodes[at].next) {
                    auto& node = m.nodes[at]; if (excluded[node.symbol]) continue;
                    unsigned freq = 2u * node.count - 1;
                    if (target < cumulative + freq) { c = node.symbol; d.symbol(cumulative, freq); break; }
                    cumulative += freq;
                }
                if (c < 0) throw Invalid("Invalid PPM symbol");
                break;
            }
            if (target >= distribution.total + distribution.unique) throw Invalid("Invalid PPM escape");
            d.symbol(distribution.total, distribution.unique); m.exclude(unsigned(ctx), excluded);
        }
        if (c < 0) {
            unsigned total = 0;
            for (bool skip : excluded) total += !skip;
            if (!total) throw Invalid("Empty PPM alphabet");
            unsigned target = d.target(total), cumulative = 0;
            if (target >= total) throw Invalid("Invalid PPM literal");
            for (unsigned s = 0; s < 256; ++s) if (!excluded[s]) {
                if (cumulative == target) { c = int(s); d.symbol(cumulative, 1); break; }
                ++cumulative;
            }
        }
        out.push_back(uint8_t(c)); m.update(uint8_t(c));
    }
    d.end(); return out;
}
Bytes ppm_decode(const Bytes& payload, size_t n) { return ppm_decode_order<6>(payload, n); }
Bytes ppm_decode_order4(const Bytes& payload, size_t n) { return ppm_decode_order<4>(payload, n); }
Bytes ppm_decode_order5_tagged(const Bytes& payload, size_t n) {
    Reader r{payload.data(), payload.size()};
    if (r.byte() != 'P' || r.byte() != 5) throw Invalid("Invalid tagged PPM stream");
    return ppm_decode_order<5>(r.take(r.n - r.pos), n);
}

bool word_byte(uint8_t c) {
    return c >= 128 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
struct WordEntry { std::string word; uint32_t count = 0; };
std::vector<WordEntry> make_dictionary(const Bytes& src) {
    std::unordered_map<std::string, uint32_t> counts;
    for (size_t pos = 0; pos < src.size();) {
        if (!word_byte(src[pos])) { ++pos; continue; }
        size_t end = pos;
        while (end < src.size() && word_byte(src[end])) ++end;
        if (end - pos >= 3 && end - pos <= 64) {
            ++counts[std::string(reinterpret_cast<const char*>(src.data() + pos), end - pos)];
        }
        pos = end;
    }
    std::vector<WordEntry> entries;
    for (auto& [word, count] : counts) {
        if (count >= 2 && count * (word.size() - 2) > word.size()) entries.push_back({std::move(word), count});
    }
    std::sort(entries.begin(), entries.end(), [](const WordEntry& a, const WordEntry& b) {
        uint64_t gain_a = uint64_t(a.count) * (a.word.size() - 2) - a.word.size();
        uint64_t gain_b = uint64_t(b.count) * (b.word.size() - 2) - b.word.size();
        if (gain_a != gain_b) return gain_a > gain_b;
        return a.word < b.word;
    });
    if (entries.size() > 1024) entries.resize(1024);
    return entries;
}
Bytes word_encode(const Bytes& src) {
    auto dictionary = make_dictionary(src);
    if (dictionary.empty()) return src;
    std::unordered_map<std::string, unsigned> lookup;
    for (unsigned i = 0; i < dictionary.size(); ++i) lookup.emplace(dictionary[i].word, i);
    Probs literal(256 * 256, 2048), number(96, 2048);
    Encoder e; uint16_t kind = 2048; unsigned previous = 0;
    auto literal_byte = [&](uint8_t c) {
        e.bit(kind, 0); encode_tree(e, literal, previous * 256, c, 8); previous = c;
    };
    for (size_t pos = 0; pos < src.size();) {
        if (word_byte(src[pos])) {
            size_t end = pos;
            while (end < src.size() && word_byte(src[end])) ++end;
            std::string word(reinterpret_cast<const char*>(src.data() + pos), end - pos);
            auto found = lookup.find(word);
            if (found != lookup.end()) {
                e.bit(kind, 1); encode_number(e, number, 0, found->second + 1);
                previous = uint8_t(word.back()); pos = end; continue;
            }
        }
        literal_byte(src[pos++]);
    }
    auto stream = e.finish(); Bytes out{'W', 1};
    varint(out, dictionary.size());
    for (const auto& entry : dictionary) {
        varint(out, entry.word.size());
        out.insert(out.end(), entry.word.begin(), entry.word.end());
    }
    varint(out, stream.size()); out.insert(out.end(), stream.begin(), stream.end());
    return out;
}
Bytes text_token_encode(const Bytes& src) {
    if (src.size() < 512) return {};
    auto var_size = [](size_t value) { size_t n = 1; while (value >= 128) { value >>= 7; ++n; } return n; };
    std::vector<std::pair<size_t, size_t>> strings;
    for (size_t i = 0; i < src.size();) {
        if (src[i] != '"') { ++i; continue; }
        size_t start = i++;
        bool escaped = false, closed = false;
        while (i < src.size()) {
            uint8_t c = src[i++];
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') { closed = true; break; }
        }
        if (!closed) return {};
        strings.emplace_back(start, i);
    }
    if (strings.size() < 32) return {};
    for (size_t i = 0; i < strings.size(); ++i) {
        size_t end = strings[i].second;
        size_t next = i + 1 < strings.size() ? strings[i + 1].first : src.size();
        size_t colon = end;
        while (colon < next && (src[colon] == ' ' || src[colon] == '\t' || src[colon] == '\r' || src[colon] == '\n')) ++colon;
        if (colon < next && src[colon] == ':') {
            ++colon;
            while (colon < next && (src[colon] == ' ' || src[colon] == '\t' || src[colon] == '\r' || src[colon] == '\n')) ++colon;
            strings[i].second = colon;
        }
    }
    std::unordered_map<std::string, uint32_t> counts;
    for (auto [start, end] : strings) if (end - start >= 3)
        ++counts[std::string(reinterpret_cast<const char*>(src.data() + start), end - start)];
    std::vector<WordEntry> dictionary;
    for (auto& [word, count] : counts) {
        if (count >= 2 && uint64_t(count) * (word.size() - 2) > word.size() + var_size(word.size()) + 2)
            dictionary.push_back({std::move(word), count});
    }
    std::sort(dictionary.begin(), dictionary.end(), [&](const WordEntry& a, const WordEntry& b) {
        uint64_t ga = uint64_t(a.count) * (a.word.size() - 2) - a.word.size() - var_size(a.word.size()) - 2;
        uint64_t gb = uint64_t(b.count) * (b.word.size() - 2) - b.word.size() - var_size(b.word.size()) - 2;
        return ga != gb ? ga > gb : a.word < b.word;
    });
    if (dictionary.size() > 254) dictionary.resize(254);
    if (dictionary.empty()) return {};
    std::unordered_map<std::string, uint8_t> lookup;
    for (unsigned i = 0; i < dictionary.size(); ++i) lookup.emplace(dictionary[i].word, uint8_t(i));
    Bytes tokens; size_t position = 0;
    auto literal = [&](size_t end) {
        while (position < end) { uint8_t c = src[position++]; tokens.push_back(c); if (c == 0xff) tokens.push_back(0xff); }
    };
    struct TokenAction { size_t start, end; uint8_t value; };
    std::vector<TokenAction> actions;
    for (auto [start, end] : strings) {
        auto found = lookup.find(std::string(reinterpret_cast<const char*>(src.data() + start), end - start));
        if (found != lookup.end()) actions.push_back({start, end, found->second});
    }
    std::sort(actions.begin(), actions.end(), [](const TokenAction& a, const TokenAction& b) { return a.start < b.start; });
    for (const auto& action : actions) {
        if (action.start < position) continue;
        literal(action.start); tokens.push_back(0xff); tokens.push_back(action.value);
        position = action.end;
    }
    literal(src.size());
    auto pack = [&](unsigned codec, const Bytes& coded) {
        Bytes out{'T', 1}; varint(out, dictionary.size());
        for (const auto& entry : dictionary) { varint(out, entry.word.size()); out.insert(out.end(), entry.word.begin(), entry.word.end()); }
        varint(out, tokens.size()); out.push_back(uint8_t(codec)); varint(out, coded.size()); out.insert(out.end(), coded.begin(), coded.end());
        return out;
    };
    Bytes best = pack(1, lz_encode(tokens));
    Bytes bwt = pack(3, bwt_encode(tokens));
    if (bwt.size() < best.size()) best = std::move(bwt);
    size_t archive_estimate = best.size() + 10 + (src.size() >= 128 ? 1 : 0) + (src.size() >= 16384 ? 1 : 0);
    if (archive_estimate * 100 >= src.size() * 97) return {};
    return best;
}
Bytes text_token_decode(const Bytes& payload, size_t n) {
    Reader r{payload.data(), payload.size()};
    if (r.byte() != 'T' || r.byte() != 1) throw Invalid("Invalid text-token stream");
    uint64_t count = r.var();
    if (count > 254) throw Invalid("Invalid text dictionary");
    if (!count) throw Invalid("Invalid text dictionary");
    std::vector<Bytes> dictionary; dictionary.reserve(size_t(count));
    for (size_t i = 0; i < count; ++i) {
        uint64_t length = r.var();
        if (length < 3 || length > r.n - r.pos) throw Invalid("Invalid text dictionary entry");
        dictionary.emplace_back(r.p + r.pos, r.p + r.pos + size_t(length)); r.pos += size_t(length);
    }
    uint64_t token_size = r.var(); unsigned codec = r.byte(); uint64_t coded_size = r.var();
    if (coded_size != r.n - r.pos || token_size > n * 2 + 65536) throw Invalid("Invalid text token length");
    Bytes coded = r.take(size_t(coded_size)), tokens;
    if (codec == 1) tokens = lz_decode(coded, size_t(token_size));
    else if (codec == 3) tokens = bwt_decode(coded, size_t(token_size));
    else if (codec == 5) tokens = ppm_decode(coded, size_t(token_size));
    else if (codec == 6) tokens = ppm_decode_order4(coded, size_t(token_size));
    else if (codec == 7) tokens = ppm_decode_order5_tagged(coded, size_t(token_size));
    else throw Invalid("Invalid text token codec");
    Reader stream{tokens.data(), tokens.size()}; Bytes out; out.reserve(n);
    while (stream.pos < stream.n) {
        uint8_t c = stream.byte();
        if (c != 0xff) { if (out.size() >= n) throw Invalid("Text token overflow"); out.push_back(c); continue; }
        uint8_t index = stream.byte();
        if (index == 0xff) { if (out.size() >= n) throw Invalid("Text token overflow"); out.push_back(index); }
        else {
            if (index >= dictionary.size() || dictionary[index].size() > n - out.size()) throw Invalid("Invalid text reference");
            out.insert(out.end(), dictionary[index].begin(), dictionary[index].end());
        }
    }
    if (out.size() != n) throw Invalid("Text token size mismatch");
    return out;
}
Bytes rle_encode(const Bytes& src) {
    Bytes out{'R', 1};
    size_t pos = 0;
    while (pos < src.size()) {
        size_t run_end = pos + 1;
        while (run_end < src.size() && src[run_end] == src[pos]) ++run_end;
        if (run_end - pos >= 3) {
            out.push_back(1);
            varint(out, run_end - pos);
            out.push_back(src[pos]);
            pos = run_end;
            continue;
        }
        size_t literal = pos;
        pos = run_end;
        while (pos < src.size()) {
            size_t next = pos + 1;
            while (next < src.size() && src[next] == src[pos]) ++next;
            if (next - pos >= 3) break;
            pos = next;
        }
        out.push_back(0);
        varint(out, pos - literal);
        out.insert(out.end(), src.begin() + literal, src.begin() + pos);
    }
    return out;
}
Bytes rle_decode(const Bytes& payload, size_t n) {
    Reader r{payload.data(), payload.size()};
    if (r.byte() != 'R' || r.byte() != 1) throw Invalid("Invalid RLE stream");
    Bytes out; out.reserve(n);
    while (out.size() < n) {
        uint8_t kind = r.byte();
        uint64_t length = r.var();
        if (!length || length > n - out.size()) throw Invalid("Invalid RLE length");
        if (kind == 0) {
            auto bytes = r.take(size_t(length));
            out.insert(out.end(), bytes.begin(), bytes.end());
        } else if (kind == 1) {
            uint8_t value = r.byte();
            out.insert(out.end(), size_t(length), value);
        } else {
            throw Invalid("Invalid RLE token");
        }
    }
    if (r.pos != r.n || out.size() != n) throw Invalid("Invalid RLE stream size");
    return out;
}
Bytes delta(const Bytes& src, unsigned stride, bool inverse);
Bytes shuffle(const Bytes& src, unsigned width, bool inverse);
Bytes record_transform(const Bytes& src, unsigned width, bool inverse) {
    return inverse ? delta(shuffle(src, width, true), width, true)
                   : shuffle(delta(src, width, false), width, false);
}
Bytes record_pack(unsigned width, unsigned codec, const Bytes& payload) {
    Bytes out{'D', 1};
    varint(out, width);
    out.push_back(uint8_t(codec));
    varint(out, payload.size());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}
Bytes record_encode(const Bytes& src) {
    constexpr unsigned widths[] = {
        3, 4, 5, 6, 7, 8, 9, 10, 12, 14, 15, 16, 18, 20, 21, 24,
        28, 30, 32, 36, 40, 48, 56, 64, 80, 96, 128
    };
    unsigned sample_size = unsigned(std::min<size_t>(32768, src.size()));
    Bytes sample(src.begin(), src.begin() + sample_size);
    std::vector<std::pair<size_t, unsigned>> ranked;
    size_t baseline = lz_encode(sample).size();
    for (unsigned width : widths) {
        if (width * 2 > sample.size()) continue;
        ranked.emplace_back(lz_encode(record_transform(sample, width, false)).size(), width);
    }
    if (ranked.empty()) return {};
    std::sort(ranked.begin(), ranked.end());
    if (ranked.front().first >= baseline * 0.96) return {};
    if (ranked.size() > 6) ranked.resize(6);
    Bytes best = record_pack(ranked.front().second, 0, record_transform(src, ranked.front().second, false));
    auto consider = [&](unsigned width, unsigned codec, Bytes payload) {
        auto packed = record_pack(width, codec, payload);
        if (packed.size() < best.size()) best = std::move(packed);
    };
    for (auto [_, width] : ranked) {
        Bytes transformed = record_transform(src, width, false);
        consider(width, 1, lz_encode(transformed));
        consider(width, 2, cm_encode(transformed));
        consider(width, 3, bwt_encode(transformed));
    }
    return best;
}
Bytes record_decode(const Bytes& payload, size_t n) {
    Reader r{payload.data(), payload.size()};
    if (r.byte() != 'D' || r.byte() != 1) throw Invalid("Invalid record stream");
    uint64_t width = r.var();
    if (width < 2 || width > 256 || width > n) throw Invalid("Invalid record width");
    unsigned codec = r.byte();
    uint64_t size = r.var();
    if (size > r.n - r.pos || size != r.n - r.pos || size > n) throw Invalid("Invalid record payload");
    Bytes encoded = r.take(size_t(size)), transformed;
    switch (codec) {
        case 0: transformed = std::move(encoded); break;
        case 1: transformed = lz_decode(encoded, n); break;
        case 2: transformed = cm_decode(encoded, n); break;
        case 3: transformed = bwt_decode(encoded, n); break;
        default: throw Invalid("Unknown record codec");
    }
    if (transformed.size() != n) throw Invalid("Invalid record size");
    return record_transform(transformed, unsigned(width), true);
}
Bytes word_decode(const Bytes& payload, size_t n) {
    Reader r{payload.data(), payload.size()};
    if (r.byte() != 'W' || r.byte() != 1) throw Invalid("Invalid word stream");
    uint64_t count = r.var();
    if (!count || count > 1024) throw Invalid("Invalid word dictionary");
    std::vector<std::string> dictionary; dictionary.reserve(size_t(count));
    for (size_t i = 0; i < count; ++i) {
        uint64_t length = r.var();
        if (length < 3 || length > 64 || length > r.n - r.pos) throw Invalid("Invalid dictionary word");
        dictionary.emplace_back(reinterpret_cast<const char*>(r.p + r.pos), size_t(length));
        r.pos += size_t(length);
    }
    uint64_t stream_size = r.var();
    if (!stream_size || stream_size > r.n - r.pos || stream_size != r.n - r.pos) throw Invalid("Invalid word stream length");
    Bytes stream = r.take(size_t(stream_size));
    Decoder d(stream); Probs literal(256 * 256, 2048), number(96, 2048);
    uint16_t kind = 2048; unsigned previous = 0; Bytes out; out.reserve(n);
    while (out.size() < n) {
        if (d.bit(kind)) {
            uint32_t index = decode_number(d, number, 0, uint32_t(dictionary.size()));
            if (!index || index > dictionary.size() || dictionary[index - 1].empty() ||
                dictionary[index - 1].size() > n - out.size()) throw Invalid("Invalid dictionary reference");
            const auto& word = dictionary[index - 1];
            out.insert(out.end(), word.begin(), word.end()); previous = uint8_t(word.back());
        } else {
            previous = uint8_t(decode_tree(d, literal, previous * 256, 8));
            out.push_back(uint8_t(previous));
        }
    }
    d.end(); return out;
}

// Stride delta and byte shuffle keep all bytes and work without file names.
Bytes delta(const Bytes& src, unsigned stride, bool inverse) {
    Bytes out(src);
    for (size_t i = stride; i < src.size(); ++i) out[i] = inverse ? uint8_t(src[i] + out[i - stride]) : uint8_t(src[i] - src[i - stride]);
    return out;
}
Bytes shuffle(const Bytes& src, unsigned width, bool inverse) {
    Bytes out(src.size()); size_t records = src.size() / width, pos = 0;
    for (unsigned byte = 0; byte < width; ++byte)
        for (size_t row = 0; row < records; ++row) {
            size_t from = row * width + byte;
            if (!inverse) out[pos++] = src[from]; else out[from] = src[pos++];
        }
    std::copy(src.begin() + records * width, src.end(), out.begin() + records * width); return out;
}
struct DelimitedLayout {
    std::vector<std::pair<size_t, size_t>> cells;
    size_t rows = 0, separators = 0, end = 0;
};
DelimitedLayout scan_delimited(const Bytes& src, uint8_t delimiter) {
    DelimitedLayout layout;
    size_t start = 0;
    size_t row_separators = 0, completed_cells = 0, completed_separators = 0;
    bool quoted = false, only_space = true, field_start = true;
    for (size_t i = 0; i < src.size(); ++i) {
        uint8_t c = src[i];
        if (c == '"') {
            if (quoted && i + 1 < src.size() && src[i + 1] == '"') { ++i; continue; }
            if (quoted) quoted = false;
            else if (field_start || only_space) quoted = true;
            else continue;
        }
        if (!quoted && (c == delimiter || c == '\n')) {
            layout.cells.emplace_back(start, i + 1 - start);
            start = i + 1;
            if (c == '\n') {
                ++layout.rows;
                layout.end = start;
                completed_cells = layout.cells.size();
                completed_separators += row_separators;
                row_separators = 0;
            } else ++row_separators;
            field_start = true;
            only_space = true;
        } else if (!quoted) {
            if (c != ' ' && c != '\t') only_space = false;
            if (c == delimiter || c == '\n') field_start = true;
            else if (c != ' ' && c != '\t' && c != '\r') field_start = false;
        }
    }
    // Bytes after the last complete row (including an unterminated quoted
    // field) are deliberately left as a literal tail.
    layout.cells.resize(completed_cells);
    layout.separators = completed_separators;
    return layout;
}
Bytes columns(const Bytes& src, uint8_t delimiter, bool inverse) {
    auto layout = scan_delimited(src, delimiter);
    size_t rows = layout.rows, end = layout.end, separators = layout.separators;
    if (rows < 2 || separators % rows || !separators) return src;
    size_t width = separators / rows + 1;
    if (width > 128 || layout.cells.size() != rows * width) return src;
    if (!inverse) {
        for (size_t i = 0; i < layout.cells.size(); ++i) {
            auto [start, length] = layout.cells[i];
            bool newline = src[start + length - 1] == '\n';
            if (newline != (i % width == width - 1)) return src;
        }
    } else {
        for (size_t row = 0; row < rows; ++row) {
            auto [start, length] = layout.cells[(width - 1) * rows + row];
            if (src[start + length - 1] != '\n') return src;
        }
    }
    Bytes out; out.reserve(src.size());
    for (size_t i = 0; i < layout.cells.size(); ++i) {
        size_t index = inverse ? (i % width) * rows + i / width : (i % rows) * width + i / rows;
        auto [start, length] = layout.cells[index];
        out.insert(out.end(), src.begin() + start, src.begin() + start + length);
    }
    out.insert(out.end(), src.begin() + end, src.end());
    return out;
}
// Predict decimal digits against the previous row in a regular CSV/TSV table.
// Modulo-10 differences remain digits and are exactly reversible column by column.
Bytes digit_delta(const Bytes& src, uint8_t delimiter, bool inverse) {
    auto layout = scan_delimited(src, delimiter);
    size_t rows = layout.rows, separators = layout.separators;
    if (rows < 2 || !separators || separators % rows) return src;
    size_t width = separators / rows + 1;
    if (width > 128 || layout.cells.size() != rows * width) return src;
    Bytes out(src);
    for (size_t row = 1; row < rows; ++row) {
        for (size_t col = 0; col < width; ++col) {
            size_t i = row * width + col, prev = (row - 1) * width + col;
            auto [at, len] = layout.cells[i];
            auto [prev_at, prev_len] = layout.cells[prev];
            size_t field_end = at + len - 1, previous_end = prev_at + prev_len - 1;
            if (field_end > at && src[field_end - 1] == '\r' && src[field_end] == '\n') --field_end;
            if (previous_end > prev_at && src[previous_end - 1] == '\r' && src[previous_end] == '\n') --previous_end;
            size_t first = at;
            while (first < field_end && (src[first] == ' ' || src[first] == '\t')) ++first;
            if (first < field_end && src[first] == '"') continue;
            size_t previous_first = prev_at;
            while (previous_first < previous_end && (src[previous_first] == ' ' || src[previous_first] == '\t')) ++previous_first;
            if (previous_first < previous_end && src[previous_first] == '"') continue;
            for (size_t k = 0; k < std::min(field_end - at, previous_end - prev_at); ++k) {
                uint8_t current = src[at + k];
                uint8_t previous = inverse ? out[prev_at + k] : src[prev_at + k];
                if (current >= '0' && current <= '9' && previous >= '0' && previous <= '9') {
                    unsigned a = current - '0', b = previous - '0';
                    out[at + k] = uint8_t('0' + (inverse ? (a + b) % 10 : (a + 10 - b) % 10));
                }
            }
        }
    }
    return out;
}
// Subtract the decimal digit sequence of the previous row as one number.
// Unlike digit_delta, carries/borrows cross digit positions, which makes
// counters, dates, and decimal fields produce longer runs of zero digits.
Bytes number_delta(const Bytes& src, uint8_t delimiter, bool inverse) {
    auto layout = scan_delimited(src, delimiter);
    size_t rows = layout.rows, separators = layout.separators;
    if (rows < 2 || !separators || separators % rows) return src;
    size_t width = separators / rows + 1;
    if (width > 128 || layout.cells.size() != rows * width) return src;
    Bytes out(src);
    for (size_t row = 1; row < rows; ++row) {
        for (size_t col = 0; col < width; ++col) {
            size_t i = row * width + col, previous = (row - 1) * width + col;
            auto [at, len] = layout.cells[i];
            auto [previous_at, previous_len] = layout.cells[previous];
            size_t field_end = at + len - 1, previous_end = previous_at + previous_len - 1;
            if (field_end > at && src[field_end - 1] == '\r' && src[field_end] == '\n') --field_end;
            if (previous_end > previous_at && src[previous_end - 1] == '\r' && src[previous_end] == '\n') --previous_end;
            size_t first = at;
            while (first < field_end && (src[first] == ' ' || src[first] == '\t')) ++first;
            if (first < field_end && src[first] == '"') continue;
            size_t previous_first = previous_at;
            while (previous_first < previous_end && (src[previous_first] == ' ' || src[previous_first] == '\t')) ++previous_first;
            if (previous_first < previous_end && src[previous_first] == '"') continue;
            std::vector<size_t> digits, previous_digits;
            for (size_t k = 0; at + k < field_end; ++k)
                if (src[at + k] >= '0' && src[at + k] <= '9') digits.push_back(at + k);
            for (size_t k = 0; previous_at + k < previous_end; ++k)
                if (src[previous_at + k] >= '0' && src[previous_at + k] <= '9') previous_digits.push_back(previous_at + k);
            if (digits.empty()) continue;
            unsigned carry = 0;
            for (size_t k = 0; k < digits.size(); ++k) {
                size_t current_pos = digits[digits.size() - 1 - k];
                unsigned previous_digit = 0;
                if (k < previous_digits.size()) {
                    size_t previous_pos = previous_digits[previous_digits.size() - 1 - k];
                    uint8_t value = inverse ? out[previous_pos] : src[previous_pos];
                    previous_digit = value - '0';
                }
                unsigned current_digit = (inverse ? out[current_pos] : src[current_pos]) - '0';
                if (inverse) {
                    unsigned value = current_digit + previous_digit + carry;
                    out[current_pos] = uint8_t('0' + value % 10);
                    carry = value / 10;
                } else {
                    int value = int(current_digit) - int(previous_digit) - int(carry);
                    if (value < 0) { value += 10; carry = 1; } else carry = 0;
                    out[current_pos] = uint8_t('0' + value);
                }
            }
        }
    }
    return out;
}
Bytes transform(const Bytes& src, uint8_t method, bool inverse = false) {
    if (!method) return src;
    if (method <= 5) return delta(src, 1u << (method - 1), inverse);
    constexpr unsigned widths[] = {2, 3, 4, 6, 8, 12, 16, 20, 24, 32};
    if (method >= 6 && method < 16) return shuffle(src, widths[method - 6], inverse);
    if (method >= 16 && method < 26) {
        unsigned width = widths[method - 16];
        return inverse ? delta(shuffle(src, width, true), width, true) : shuffle(delta(src, width, false), width, false);
    }
    if (method >= 26 && method <= 29) {
        uint8_t delimiter = (method == 26 || method == 28) ? ',' : '\t';
        bool digits = method >= 28;
        if (!inverse) {
            Bytes filtered = digits ? digit_delta(src, delimiter, false) : src;
            return columns(filtered, delimiter, false);
        }
        Bytes rows = columns(src, delimiter, true);
        return digits ? digit_delta(rows, delimiter, true) : rows;
    }
    if (method == 30 || method == 31) {
        uint8_t delimiter = method == 30 ? ',' : '\t';
        if (!inverse) return columns(number_delta(src, delimiter, false), delimiter, false);
        return number_delta(columns(src, delimiter, true), delimiter, true);
    }
    throw Invalid("Unknown transform");
}
double entropy(const Bytes& b) {
    // Integer-friendly collision estimate is sufficient for candidate selection.
    std::array<uint32_t, 256> f{}; for (auto c : b) ++f[c];
    double sum = 0; for (auto n : f) sum += double(n) * n;
    return sum / std::max(1.0, double(b.size()) * b.size());
}
struct Candidate { uint8_t method = 0, filter = 0; Bytes bytes; };
size_t varint_size(uint64_t value);
Candidate encode_block(const Bytes& src, bool fast) {
    Candidate best{0, 0, src};
    auto consider = [&](uint8_t method, uint8_t filter, Bytes b) {
        if (b.size() < best.bytes.size()) best = Candidate{method, filter, std::move(b)};
    };
    // A periodic block uses an explicit in-archive pattern; no outside dictionary.
    for (size_t period = 1; period <= std::min<size_t>(256, src.size() / 2); ++period) {
        if (std::equal(src.begin() + period, src.end(), src.begin())) {
            Bytes b; varint(b, period); b.insert(b.end(), src.begin(), src.begin() + period);
            consider(4, 0, std::move(b)); break;
        }
    }
    if (best.method == 4) return best;
    Bytes lz = lz_encode(src); size_t lzsize = lz.size(); consider(1, 0, std::move(lz));
    bool structured = false;
    if (src.size() >= 256) {
        for (uint8_t delimiter : {uint8_t(','), uint8_t(';'), uint8_t('\t')}) {
            auto layout = scan_delimited(src, delimiter);
            if (layout.rows >= 8 && layout.separators >= layout.rows && layout.separators % layout.rows == 0) {
                size_t width = layout.separators / layout.rows + 1;
                if (width >= 2 && width <= 64 && layout.cells.size() == layout.rows * width) {
                    structured = true;
                    break;
                }
            }
        }
    }
    // Avoid expensive alternatives for high-entropy data, verified by actual LZ output.
    bool promising = lzsize < src.size() * 0.97 || entropy(src) > 1.0 / 128;
    size_t printable = 0;
    for (auto c : src) printable += c >= 32 && c != 127 || c == '\n' || c == '\r' || c == '\t';
    bool textlike = printable >= src.size() * 0.95;
    if (src.size() >= 256 && promising && best.bytes.size() > src.size() / 80) {
        if (!fast) consider(2, 0, cm_encode(src));
        if (src.size() >= 1024) consider(3, 0, bwt_encode(src));
        if (!fast && textlike && !structured && src.size() >= 1024) {
            consider(5, 0, ppm_encode(src));
            consider(6, 0, ppm_encode_order4(src));
            consider(7, 0, word_encode(src));
            consider(7, 0, ppm_encode_order5_tagged(src));
        }
    }
    if (src.size() >= 256 && promising) consider(7, 0, rle_encode(src));
    if (src.size() >= 128 * 1024 && textlike && src[0] == '[' && std::find(src.begin(), src.end(), uint8_t(':')) != src.end() &&
        best.bytes.size() > src.size() / 80) {
        auto tokens = text_token_encode(src);
        if (!tokens.empty()) consider(7, 0, std::move(tokens));
    }
    if (src.size() >= 1024 && promising && !textlike && best.bytes.size() > src.size() / 200) {
        auto record = record_encode(src);
        if (!record.empty()) consider(7, 0, std::move(record));
    }
    if (src.size() >= 1024 && promising && best.bytes.size() > src.size() / 100) {
        size_t sample_size = std::min<size_t>(32768, src.size());
        Bytes sample(src.begin(), src.begin() + sample_size);
        size_t baseline = lz_encode(sample).size(), score = baseline; uint8_t selected = 0;
        for (uint8_t filter = 1; filter < 32; ++filter) {
            auto t = transform(sample, filter); size_t s = lz_encode(t).size();
            if (s < score) { score = s; selected = filter; }
        }
        if (selected && score < baseline * 0.96) {
            auto filtered = transform(src, selected);
            consider(1, selected, lz_encode(filtered));
            if (!fast) consider(2, selected, cm_encode(filtered));
            consider(3, selected, bwt_encode(filtered));
            if (!fast && textlike && !structured) {
                consider(5, selected, ppm_encode(filtered));
                consider(6, selected, ppm_encode_order4(filtered));
                consider(7, selected, ppm_encode_order5_tagged(filtered));
            }
        }
    }
    if (src.size() >= 256 && promising) {
        for (uint8_t filter : {26, 27, 28, 29, 30, 31}) {
            // The column filters preserve quoted fields and leave any
            // incomplete trailing row untouched; numeric filters skip quotes.
            auto filtered = transform(src, filter);
            if (filtered == src) continue;
            consider(1, filter, lz_encode(filtered));
            consider(3, filter, bwt_encode(filtered));
            if (!fast && (!structured || src.size() < 1024)) consider(5, filter, ppm_encode(filtered));
            if (!fast && textlike && (!structured || src.size() < 1024)) consider(6, filter, ppm_encode_order4(filtered));
            if (!fast && textlike && (!structured || src.size() < 1024)) consider(7, filter, ppm_encode_order5_tagged(filtered));
        }
    }
    if (src.size() >= 1024 && promising && !structured && best.bytes.size() > src.size() / 80) {
        for (uint8_t filter : {uint8_t(30), uint8_t(31)}) {
            Bytes transformed = transform(src, filter);
            if (transformed == src) continue;
            consider(1, filter, lz_encode(transformed));
            if (!fast) consider(2, filter, cm_encode(transformed));
            consider(3, filter, bwt_encode(transformed));
        }
    }
    return best;
}
Candidate encode_wav_block(const Bytes& src, bool fast) {
    Candidate best{0, 0, src};
    auto raw_lz = lz_encode_bounded(src, fast ? 24 : 64);
    if (raw_lz.size() < best.bytes.size()) best = {1, 0, std::move(raw_lz)};
    if (!fast && src.size() >= 8192 && best.bytes.size() > src.size() * 85 / 100) {
        auto raw_bwt = bwt_encode(src);
        if (raw_bwt.size() < best.bytes.size()) best = {3, 0, std::move(raw_bwt)};
    }
    if (src.size() < 8192) return best;
    const size_t sample_size = std::min<size_t>(32768, src.size());
    Bytes sample(src.begin(), src.begin() + sample_size);
    Bytes filtered_sample = transform(sample, 18);
    const size_t raw_probe = lz_encode_bounded(sample, 24).size();
    const size_t filtered_probe = lz_encode_bounded(filtered_sample, 24).size();
    if (filtered_probe * 100 >= raw_probe * 98) return best;
    Bytes filtered = transform(src, 18);
    auto filtered_lz = lz_encode_bounded(filtered, fast ? 24 : 64);
    if (filtered_lz.size() < best.bytes.size()) best = {1, 18, std::move(filtered_lz)};
    if (!fast && best.bytes.size() > src.size() * 42 / 100) {
        auto filtered_bwt = bwt_encode(filtered);
        if (filtered_bwt.size() < best.bytes.size()) best = {3, 18, std::move(filtered_bwt)};
    }
    return best;
}
size_t varint_size(uint64_t value) { size_t size = 1; while (value >= 128) { value >>= 7; ++size; } return size; }
Bytes decode_block(const Bytes& payload, size_t n, uint8_t method, uint8_t filter, bool allow_embedded = true);
Bytes hex_lanes_decode(const Bytes& payload, size_t n);
Bytes decode_block(const Bytes& payload, size_t n, uint8_t method, uint8_t filter, bool allow_embedded) {
    Bytes out;
    switch (method) {
        case 0: if (payload.size() != n || filter) throw Invalid("Invalid raw block"); out = payload; break;
        case 1: out = lz_decode(payload, n); break;
        case 2: out = cm_decode(payload, n); break;
        case 3: out = bwt_decode(payload, n); break;
        case 5: out = ppm_decode(payload, n); break;
        case 6: out = ppm_decode_order4(payload, n); break;
        case 7:
            if (payload.size() >= 2 && payload[0] == 'R' && payload[1] == 1) out = rle_decode(payload, n);
            else if (payload.size() >= 2 && payload[0] == 'P' && payload[1] == 5) out = ppm_decode_order5_tagged(payload, n);
            else if (payload.size() >= 2 && payload[0] == 'D' && payload[1] == 1) out = record_decode(payload, n);
            else if (payload.size() >= 2 && payload[0] == 'T' && payload[1] == 1) out = text_token_decode(payload, n);
            else if (payload.size() >= 2 && payload[0] == 'H' && payload[1] == 1) {
                if (!allow_embedded) throw Invalid("Nested lane container");
                out = hex_lanes_decode(payload, n);
            }
            else out = word_decode(payload, n);
            break;
        case 4: {
            if (filter) throw Invalid("Invalid periodic block");
            Reader r{payload.data(), payload.size()}; size_t period = size_t(r.var());
            if (!period || period > 256 || period > n || period != r.n - r.pos) throw Invalid("Invalid pattern");
            out.resize(n); for (size_t i = 0; i < n; ++i) out[i] = r.p[r.pos + i % period]; break;
        }
        default: throw Invalid("Unknown block method");
    }
    return filter ? transform(out, filter, true) : out;
}
bool hex_value(uint8_t c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
bool hex_upper(uint8_t c) { return c >= 'A' && c <= 'F'; }
Bytes hex_lanes_encode(const Bytes& src, bool fast) {
    if (src.size() < 8192) return {};
    struct Run { size_t start, length; bool upper; };
    std::vector<Run> runs;
    size_t packed = 0;
    for (size_t pos = 0; pos < src.size();) {
        if (!hex_value(src[pos])) { ++pos; continue; }
        size_t end = pos + 1;
        bool lower = src[pos] >= 'a' && src[pos] <= 'f', upper = hex_upper(src[pos]);
        while (end < src.size() && hex_value(src[end])) {
            lower |= src[end] >= 'a' && src[end] <= 'f';
            upper |= hex_upper(src[end]);
            ++end;
        }
        size_t length = end - pos;
        if (length >= 32 && !(length & 1) && !(lower && upper)) {
            runs.push_back({pos, length, upper});
            packed += length;
        }
        pos = end;
    }
    if (runs.size() < 4 || packed < 4096 || packed < src.size() / 8) return {};
    Bytes text, binary, map;
    size_t position = 0;
    for (const auto& run : runs) {
        text.insert(text.end(), src.begin() + position, src.begin() + run.start);
        varint(map, run.start - position);
        varint(map, run.length * 2 + size_t(run.upper));
        for (size_t i = 0; i < run.length; i += 2) {
            auto nibble = [](uint8_t c) -> uint8_t {
                if (c >= '0' && c <= '9') return uint8_t(c - '0');
                return uint8_t((c | 32) - 'a' + 10);
            };
            binary.push_back(uint8_t((nibble(src[run.start + i]) << 4) | nibble(src[run.start + i + 1])));
        }
        position = run.start + run.length;
    }
    text.insert(text.end(), src.begin() + position, src.end());
    auto lane_candidate = [&](const Bytes& lane, bool allow_bwt) {
        Candidate best{0, 0, lane};
        auto lz = lz_encode_bounded(lane, fast ? 24 : 64);
        if (lz.size() < best.bytes.size()) best = {1, 0, std::move(lz)};
        if (allow_bwt && lane.size() >= 4096 && best.bytes.size() < lane.size() * 9 / 10) {
            auto bwt = bwt_encode(lane);
            if (bwt.size() < best.bytes.size()) best = {3, 0, std::move(bwt)};
        }
        return best;
    };
    // The binary lane is high-entropy and usually already compact. Avoid the
    // expensive full selector there; use BWT only on the repetitive text lane.
    auto text_candidate = lane_candidate(text, true);
    auto binary_candidate = lane_candidate(binary, false);
    auto map_candidate = lane_candidate(map, false);
    auto append_lane = [](Bytes& out, size_t original, const Candidate& lane) {
        varint(out, original);
        out.push_back(uint8_t(lane.method | (lane.filter << 3)));
        varint(out, lane.bytes.size());
        out.insert(out.end(), lane.bytes.begin(), lane.bytes.end());
    };
    Bytes out{'H', 1};
    varint(out, runs.size());
    append_lane(out, text.size(), text_candidate);
    append_lane(out, binary.size(), binary_candidate);
    append_lane(out, map.size(), map_candidate);
    if (out.size() + 10 >= src.size()) return {};
    return out;
}
Bytes hex_lanes_decode(const Bytes& payload, size_t output_size) {
    Reader r{payload.data(), payload.size()};
    if (r.byte() != 'H' || r.byte() != 1) throw Invalid("Invalid hex-lane stream");
    uint64_t count = r.var();
    if (count < 4 || count > output_size / 32) throw Invalid("Invalid hex run count");
    auto read_lane = [&](size_t maximum) {
        uint64_t original = r.var();
        uint8_t method = r.byte();
        uint64_t coded_size = r.var();
        if (original > maximum || coded_size > r.n - r.pos) throw Invalid("Invalid hex lane length");
        Bytes coded = r.take(size_t(coded_size));
        return decode_block(coded, size_t(original), method & 7, method >> 3, false);
    };
    Bytes text = read_lane(output_size), binary = read_lane(output_size / 2), map = read_lane(output_size);
    if (r.pos != r.n || binary.size() * 2 > output_size) throw Invalid("Invalid hex lane dimensions");
    Reader m{map.data(), map.size()};
    Bytes out; out.reserve(output_size);
    size_t text_pos = 0, binary_pos = 0;
    for (size_t i = 0; i < count; ++i) {
        uint64_t gap = m.var(), code = m.var();
        bool upper = (code & 1) != 0;
        uint64_t length = code >> 1;
        if (length < 32 || (length & 1) || gap > text.size() - text_pos || length / 2 > binary.size() - binary_pos ||
            gap + length > output_size - out.size()) throw Invalid("Invalid hex run map");
        out.insert(out.end(), text.begin() + text_pos, text.begin() + text_pos + size_t(gap));
        text_pos += size_t(gap);
        for (size_t j = 0; j < length / 2; ++j) {
            uint8_t byte = binary[binary_pos++];
            auto digit = [upper](uint8_t value) -> uint8_t {
                return value < 10 ? uint8_t('0' + value) : uint8_t((upper ? 'A' : 'a') + value - 10);
            };
            out.push_back(digit(byte >> 4)); out.push_back(digit(byte & 15));
        }
    }
    if (m.pos != m.n || binary_pos != binary.size() || text.size() - text_pos != output_size - out.size()) {
        throw Invalid("Hex lane size mismatch");
    }
    out.insert(out.end(), text.begin() + text_pos, text.end());
    return out;
}
Bytes compress(const Bytes& src, bool fast = false) {
    if (src.size() > MAX_FILE) throw Invalid("File exceeds 100 MiB");
    Bytes archive{'S', 'F', 'A', 1}; varint(archive, src.size()); put32(archive, checksum(src.data(), src.size()));
    const bool riff_wave = src.size() >= 12 && !std::memcmp(src.data(), "RIFF", 4) && !std::memcmp(src.data() + 8, "WAVE", 4);
    for (size_t pos = 0; pos < src.size(); pos += BLOCK) {
        size_t n = std::min(BLOCK, src.size() - pos); Bytes block(src.begin() + pos, src.begin() + pos + n);
        if (riff_wave) {
            auto audio = encode_wav_block(block, fast);
            archive.push_back(uint8_t(audio.method | (audio.filter << 3)));
            varint(archive, n); varint(archive, audio.bytes.size());
            archive.insert(archive.end(), audio.bytes.begin(), audio.bytes.end());
            continue;
        }
        // RTF-like files are mostly printable hexadecimal payloads. If the
        // reversible lane split is already well below 70% of the source, avoid
        // running the much costlier general PPM/BWT tournament on the same MB.
        auto lanes = hex_lanes_encode(block, fast);
        Candidate c;
        if (!lanes.empty() && lanes.size() * 10 < n * 7) {
            c = Candidate{7, 0, std::move(lanes)};
        } else {
            c = encode_block(block, fast);
            if (!lanes.empty()) {
                auto varint_size = [](size_t value) { size_t size = 1; while (value >= 128) { value >>= 7; ++size; } return size; };
                if (lanes.size() + varint_size(lanes.size()) < c.bytes.size() + varint_size(c.bytes.size())) {
                    c = Candidate{7, 0, std::move(lanes)};
                }
            }
        }
        archive.push_back(uint8_t(c.method | (c.filter << 3))); varint(archive, n); varint(archive, c.bytes.size());
        archive.insert(archive.end(), c.bytes.begin(), c.bytes.end());
    }
    return archive;
}
Bytes decompress(const Bytes& archive) {
    Reader r{archive.data(), archive.size()};
    if (r.byte() != 'S' || r.byte() != 'F' || r.byte() != 'A' || r.byte() != 1) throw Invalid("Not a SFERA v1 archive");
    uint64_t total = r.var(); if (total > MAX_FILE) throw Invalid("Original size exceeds limit"); uint32_t crc = r.u32();
    Bytes out; out.reserve(size_t(total));
    while (out.size() < total) {
        uint8_t method = r.byte(); uint64_t n = r.var(), size = r.var();
        if (!n || n > BLOCK || n > total - out.size() || size > n || size > r.n - r.pos) throw Invalid("Invalid block lengths");
        auto block = decode_block(r.take(size_t(size)), size_t(n), method & 7, method >> 3);
        out.insert(out.end(), block.begin(), block.end());
    }
    if (r.pos != r.n || checksum(out.data(), out.size()) != crc) throw Invalid("Archive checksum mismatch or trailing bytes");
    return out;
}
} // namespace sfera

#ifndef SFERA_NO_MAIN
int main(int argc, char** argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY); _setmode(_fileno(stdout), _O_BINARY);
#endif
    try {
        if (argc < 2 || (std::string(argv[1]) != "compress" && std::string(argv[1]) != "decompress")) {
            std::cerr << "Usage: sfera-codec compress|decompress [--fast] < input > output\n"; return 1;
        }
        std::ios::sync_with_stdio(false); std::cin.tie(nullptr);
        sfera::Bytes in; std::array<char, 65536> buffer{};
        size_t limit = std::string(argv[1]) == "compress" ? sfera::MAX_FILE : sfera::MAX_FILE + 4096;
        while (std::cin) {
            std::cin.read(buffer.data(), buffer.size()); size_t got = size_t(std::cin.gcount());
            if (got > limit - in.size()) throw sfera::Invalid("Input exceeds size limit");
            in.insert(in.end(), buffer.data(), buffer.data() + got);
        }
        auto out = std::string(argv[1]) == "compress" ? sfera::compress(in, argc > 2 && std::string(argv[2]) == "--fast") : sfera::decompress(in);
        std::cout.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
        if (!std::cout) throw std::runtime_error("Could not write output");
        return 0;
    } catch (const sfera::Invalid& e) { std::cerr << e.what() << '\n'; return 2; }
      catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 3; }
}
#endif
