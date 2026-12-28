// SPDX-License-Identifier: GPL-3.0-or-later
// The exclusive monitor (nxrecomp/ctx.h): a lock-free list keeps its entries when threads take and return the same ones.
#include "nxrecomp/cxx.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

extern "C" {
uint64_t nx_ex_gen[NX_EX_SLOTS];
void stx_diag(Ctx*, uint64_t, uint64_t, uint64_t, uint64_t, int) {}
}
static int g_failures;
static void check(bool ok, const char* what) {
    if (!ok) ++g_failures, printf("FAIL %s\n", what);
}

struct Node { uint64_t next; std::atomic<int> owners; uint64_t pad[2]; };
alignas(64) static uint64_t g_head;
static Node g_nodes[4];

static Ctx context() { Ctx c; memset(&c, 0, sizeof c); c.ex_addr = ~0ull; return c; }

// What the lifter makes of  1: ldaxr x8,[head]; cbz x8,out; ldr x9,[x8]; stlxr w10,x9,[head]; cbnz w10,1b
static Node* pop(Ctx* c) {
    const uint64_t head = reinterpret_cast<uint64_t>(&g_head);
    for (;;) {
        const uint64_t n = ldx64(c, head);
        if (!n) return nullptr;
        const uint64_t next = rd64(n);
        if (!stxg64(c, head, next)) return reinterpret_cast<Node*>(n);
    }
}
static void push(Ctx* c, Node* n) {
    const uint64_t head = reinterpret_cast<uint64_t>(&g_head);
    do wr64(reinterpret_cast<uint64_t>(n), ldx64(c, head));
    while (stxg64(c, head, reinterpret_cast<uint64_t>(n)));
}

int main() {
    alignas(16) uint64_t word = 5;
    const uint64_t a = reinterpret_cast<uint64_t>(&word);
    Ctx one = context(), two = context();
    check(ldx64(&one, a) == 5 && !stxg64(&one, a, 6) && word == 6, "a store of a word nobody touched");
    check(stxg64(&one, a, 7) == 1 && word == 6, "a store without a load fails");
    ldx64(&one, a);
    ldx64(&two, a), check(!stxg64(&two, a, 9), "the other's store");
    ldx64(&two, a), check(!stxg64(&two, a, 6), "and back");
    check(word == 6 && stxg64(&one, a, 8) == 1 && word == 6, "a word that changed and changed back is noticed");
    ldx64(&one, a), word = 1;
    check(stxg64(&one, a, 2) == 1, "a plain store of another value is noticed");
    ldx64(&one, a);
    check(!stxg64(&one, a, 2), "and the monitor is free again");
    alignas(16) uint64_t pair[2] = {1, 2};
    uint64_t lo, hi;
    ldxp128(&one, reinterpret_cast<uint64_t>(pair), &lo, &hi);
    check(lo == 1 && hi == 2 && !stxp64(&one, reinterpret_cast<uint64_t>(pair), 3, 4) && pair[0] == 3 && pair[1] == 4, "a pair");

    Ctx c = context();
    for (Node& n : g_nodes) push(&c, &n);
    std::atomic<int> twice{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; t++)
        threads.emplace_back([&] {
            Ctx mine = context();
            for (int i = 0; i < 200000; i++) {
                Node *x = pop(&mine), *y = pop(&mine);
                for (Node* n : {x, y}) if (n && n->owners.fetch_add(1)) ++twice;
                for (Node* n : {x, y}) if (n) n->owners.fetch_sub(1), push(&mine, n);
            }
        });
    for (auto& t : threads) t.join();
    int left = 0;
    for (; left < 5 && pop(&c); ++left) {}
    check(!twice, "an entry was given to two threads at once");
    check(left == 4, "the list has its four entries at the end");
    printf("%d failed\n", g_failures);
    return g_failures != 0;
}
