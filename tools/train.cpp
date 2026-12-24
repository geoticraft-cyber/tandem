// SPDX-License-Identifier: GPL-2.0-only OR MIT
// tandem-train: counts the tokens and literals of page files, groups the pages by k-means into the format's
// table sets, builds length-limited prefix codes and writes them as C. usage: tandem-train out.c pages...
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "../src/match.h"

// bits that a token costs more than its code: the time of the slow way
static unsigned over(unsigned token, unsigned code) {
    const unsigned slow = 4;
    static const std::vector<uint8_t> raw = [] {
        std::vector<uint8_t> r(TD_TOKENS);
        for (unsigned i = 0; i < TD_TOKENS; ++i) r[i] = td_entry(i, 0) & 63;
        return r;
    }();
    return !code || raw[token] + code > TD_FAST_BITS ? slow : 0;
}

using Vec = std::vector<double>;
using Item = std::vector<std::pair<uint16_t, uint16_t>>; // symbol, count

// optimal code lengths of at most limit bits by package-merge; 0 for a weight of 0
static std::vector<uint8_t> lengths(const Vec& w, unsigned limit) {
    struct Node { double w; int a, b; };
    std::vector<Node> pool;
    std::vector<int> leaf;
    for (size_t i = 0; i < w.size(); ++i)
        if (w[i] > 0) { pool.push_back({w[i], -1, int(i)}); leaf.push_back(int(pool.size()) - 1); }
    std::sort(leaf.begin(), leaf.end(), [&](int x, int y) { return pool[x].w < pool[y].w; });
    std::vector<uint8_t> len(w.size());
    if (leaf.size() == 1) { len[pool[leaf[0]].b] = 1; return len; }
    std::vector<int> cur = leaf;
    for (unsigned l = 1; l < limit; ++l) {
        std::vector<int> pack;
        for (size_t i = 0; i + 1 < cur.size(); i += 2) {
            pool.push_back({pool[cur[i]].w + pool[cur[i + 1]].w, cur[i], cur[i + 1]});
            pack.push_back(int(pool.size()) - 1);
        }
        std::vector<int> next;
        std::merge(leaf.begin(), leaf.end(), pack.begin(), pack.end(), std::back_inserter(next),
                   [&](int x, int y) { return pool[x].w < pool[y].w; });
        cur = next;
    }
    std::vector<int> stack(cur.begin(), cur.begin() + 2 * (leaf.size() - 1));
    while (!stack.empty()) {
        Node n = pool[stack.back()];
        stack.pop_back();
        if (n.a < 0) len[n.b]++;
        else { stack.push_back(n.a); stack.push_back(n.b); }
    }
    return len;
}

// canonical codes, bit-reversed, as the streams are read from the low bit
static std::vector<unsigned> codes(const std::vector<uint8_t>& len) {
    std::vector<unsigned> c(len.size());
    unsigned next = 0;
    for (unsigned l = 1; l <= 16; ++l, next <<= 1)
        for (size_t i = 0; i < len.size(); ++i)
            if (len[i] == l) {
                unsigned v = next++, r = 0;
                for (unsigned b = 0; b < l; ++b) r |= (v >> b & 1) << (l - 1 - b);
                c[i] = r;
            }
    return c;
}

// token lengths with the rare ones left to the escape, the last symbol
static std::vector<uint8_t> token_lengths(const Vec& w) {
    std::vector<uint8_t> best;
    double best_cost = 1e300, sum = 0;
    for (double x : w) sum += x;
    for (double share : {0.2, 0.35, 0.5, 0.75, 1.0, 1.5}) {
        Vec v(TD_TOKENS + 1);
        for (unsigned i = 0; i < TD_TOKENS; ++i) (w[i] > share * sum / (1 << TD_TOKEN_BITS) ? v[i] : v[TD_TOKENS]) += w[i];
        v[TD_TOKENS] = std::max(v[TD_TOKENS], 1e-3 * sum);
        size_t used = 0;
        for (double x : v) used += x > 0;
        if (used > (1U << TD_TOKEN_BITS)) continue;
        auto l = lengths(v, TD_TOKEN_BITS);
        double cost = 0;
        for (unsigned i = 0; i < TD_TOKENS; ++i) cost += w[i] * ((l[i] ? l[i] : l[TD_TOKENS] + TD_TOKEN_RAW_BITS) + over(i, l[i]));
        if (cost < best_cost) best_cost = cost, best = l;
    }
    return best;
}

// sets codes for the pages by k-means: 4 threads, each from other pages to start with, the best of all is kept
template <class F>
static std::vector<std::vector<uint8_t>> cluster(const std::vector<Item>& pages, unsigned sets, unsigned symbols, bool tokens, F make) {
    using Codes = std::vector<std::vector<uint8_t>>;
    const unsigned threads = 4, starts = 6;
    std::vector<std::pair<double, Codes>> tries(threads, {1e300, {}});
    Vec all(symbols, 0);
    double sum = 0;
    for (auto& p : pages) for (auto& x : p) all[x.first] += x.second, sum += x.second;
    auto cost = [&](const Item& p, const std::vector<uint8_t>& code) {
        double c = 0;
        for (auto& x : p) { unsigned l = code[x.first]; c += x.second * ((l ? l : code[symbols] + TD_TOKEN_RAW_BITS) + (tokens ? over(x.first, l) : 0)); }
        return c;
    };
    auto codes_of = [&](std::vector<Vec>& w) {
        Codes code;
        for (auto& v : w) { // a little of the whole in every set, for pages it was not trained on
            double s = 1;
            for (double x : v) s += x;
            for (unsigned i = 0; i < symbols; ++i) v[i] += 0.02 * s * (all[i] / sum) + (tokens ? 0 : 2e-5 * s);
            code.push_back(make(v));
        }
        return code;
    };
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back([&, t] {
            for (unsigned start = 0; start < starts; ++start) {
                std::mt19937 rnd(start * threads + t + 1);
                // the first sets are of some pages, each from those that cost most over the sets before it
                std::vector<Vec> w(1, all);
                std::vector<double> best(pages.size(), 1e300);
                Codes code = codes_of(w);
                for (unsigned k = 0; k < sets; ++k) {
                    double over = 0;
                    std::vector<double> d(pages.size());
                    for (size_t p = 0; p < pages.size(); ++p) {
                        best[p] = std::min(best[p], cost(pages[p], code.back()));
                        over += d[p] = best[p];
                    }
                    std::vector<Vec> one(1, Vec(symbols, 0));
                    for (int i = 0; i < 20; ++i) {
                        double at = std::uniform_real_distribution<double>(0, over)(rnd);
                        size_t p = 0;
                        while (p + 1 < pages.size() && (at -= d[p]) > 0) ++p;
                        for (int near = 0; near < 5 && p + near < pages.size(); ++near)
                            for (auto& x : pages[p + near]) one[0][x.first] += x.second;
                        if (i >= int(rnd() % 6)) break;
                    }
                    code.push_back(codes_of(one)[0]);
                }
                code.erase(code.begin());
                double total = 0;
                for (int it = 0; it < 20; ++it) {
                    std::vector<Vec> next(sets, Vec(symbols, 0));
                    total = 0;
                    for (auto& p : pages) {
                        double b = 1e300;
                        unsigned at = 0;
                        for (unsigned k = 0; k < sets; ++k) { double c = cost(p, code[k]); if (c < b) b = c, at = k; }
                        for (auto& x : p) next[at][x.first] += x.second;
                        total += b;
                    }
                    if (total < tries[t].first) tries[t] = {total, code};
                    code = codes_of(next);
                }
            }
        });
    for (auto& t : pool) t.join();
    auto& b = *std::min_element(tries.begin(), tries.end(), [](auto& x, auto& y) { return x.first < y.first; });
    fprintf(stderr, "%u sets: %.0f bytes\n", sets, b.first / 8);
    return b.second;
}

template <class T>
static void print(FILE* f, const T* v, size_t n) {
    fprintf(f, "{");
    for (size_t i = 0; i < n; ++i) fprintf(f, "%s%u,", i % 16 ? "" : "\n", unsigned(v[i]));
    fprintf(f, "\n},\n");
}

int main(int argc, char** argv) {
    std::vector<Item> tok, lit;
    for (int a = 2; a < argc; ++a) {
        FILE* f = fopen(argv[a], "rb");
        if (!f) { perror(argv[a]); return 1; }
        static uint8_t page[TD_PAGE], diff[TD_PAGE], lits[TD_LIT_ROOM];
        static uint16_t table[1 << TD_HASH_BITS];
        static struct td_seqs seqs;
        while (fread(page, TD_PAGE, 1, f) == 1) {
            unsigned nl, n = td_match(table, td_differences(page, diff) ? diff : page, &seqs, lits, &nl);
            std::vector<uint16_t> t(TD_TOKENS), l(256);
            for (unsigned i = 0; i < n; ++i) {
                td_v8 ll = {seqs.len[i].ll}, ml = {seqs.len[i].ml}, off = {seqs.off[i]}, token, raw;
                td_tokens(ll, ml, off, &token, &raw);
                t[token[0]]++;
            }
            for (unsigned i = 0; i < nl; ++i) l[lits[i]]++;
            Item x, y;
            for (unsigned i = 0; i < TD_TOKENS; ++i) if (t[i]) x.push_back({uint16_t(i), t[i]});
            for (unsigned i = 0; i < 256; ++i) if (l[i]) y.push_back({uint16_t(i), l[i]});
            if (n) tok.push_back(x);
            if (nl >= TD_CODED_MIN) lit.push_back(y);
        }
        fclose(f);
    }
    if (tok.empty()) { fprintf(stderr, "no pages\n"); return 1; }
    auto T = cluster(tok, TD_TOKEN_SETS, TD_TOKENS, true, token_lengths);
    auto L = cluster(lit, TD_LIT_RAW, 256, false, [](const Vec& w) { return lengths(w, TD_LIT_BITS); });

    static struct td_tables t;
    for (auto& row : t.lit_cost) row[TD_LIT_RAW] = TD_LIT_BITS; // never the best one
    for (unsigned s = 0; s < TD_TOKEN_SETS; ++s) {
        auto c = codes(T[s]);
        for (unsigned i = 0; i <= TD_TOKENS; ++i) {
            unsigned l = T[s][i];
            t.token_enc[s][i] = uint16_t(l ? c[i] << 5 | l : 0);
            if (i < TD_TOKENS) t.token_cost[i][s] = uint8_t((l ? l : T[s][TD_TOKENS] + TD_TOKEN_RAW_BITS) + over(i, l));
            if (!l) continue;
            uint32_t e = i << 10 | l << 6;
            if (i < TD_TOKENS && (td_entry(i, l) & 63) <= TD_FAST_BITS) e = td_entry(i, l);
            for (unsigned x = c[i]; x < 1U << TD_TOKEN_BITS; x += 1U << l) t.token_dec[s][x] = e;
        }
    }
    for (unsigned s = 0; s < TD_LIT_RAW; ++s) {
        auto c = codes(L[s]);
        double mean = 0;
        for (unsigned l : L[s]) mean += l * std::pow(0.5, l);
        t.lit_mean[s] = uint8_t(std::min(255L, std::lround(mean * 32)));
        for (unsigned i = 0; i < 256; ++i) {
            unsigned l = L[s][i];
            t.lit_enc[s][i] = uint16_t(c[i] << 4 | l);
            t.lit_cost[i][s] = uint8_t(l);
            for (unsigned x = c[i]; x < 1U << TD_LIT_BITS; x += 1U << l) t.lit_dec[s][x] = uint16_t(i << 8 | l);
        }
    }
    FILE* f = fopen(argv[1], "w");
    if (!f) { perror(argv[1]); return 1; }
    fprintf(f, "// SPDX-License-Identifier: GPL-2.0-only OR MIT\n/* Written by tandem-train. Do not edit. */\n#include \"format.h\"\n\n"
               "const struct td_tables td_tables __attribute__((aligned(64))) = {\n.token_dec = {\n");
    for (auto& x : t.token_dec) print(f, x, 1U << TD_TOKEN_BITS);
    fprintf(f, "},\n.lit_dec = {\n");
    for (auto& x : t.lit_dec) print(f, x, 1U << TD_LIT_BITS);
    fprintf(f, "},\n.token_enc = {\n");
    for (auto& x : t.token_enc) print(f, x, TD_TOKENS + 1);
    fprintf(f, "},\n.token_cost = {\n");
    for (auto& x : t.token_cost) print(f, x, TD_TOKEN_SETS);
    fprintf(f, "},\n.lit_enc = {\n");
    for (auto& x : t.lit_enc) print(f, x, 256);
    fprintf(f, "},\n.lit_cost = {\n");
    for (auto& x : t.lit_cost) print(f, x, TD_LIT_SETS);
    fprintf(f, "},\n.lit_mean = ");
    print(f, t.lit_mean, TD_LIT_SETS);
    fprintf(f, "};\n");
    return fclose(f) != 0;
}
