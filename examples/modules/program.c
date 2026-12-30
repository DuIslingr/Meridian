// SPDX-License-Identifier: GPL-3.0-or-later
// A program that loads modules while it runs, as games do with nn::ro: it asks the service ldr:ro to put an NRO into memory, relocates it, links it
// with what is there, runs its constructors and calls it. A game has this from the SDK; this is the same in a page of C.
// The result is the process's exit code: 0, or the step that failed.
#include "ipc.h"

__asm__(".section .rodata\n"
        ".balign 4096\ncounter_file: .incbin \"counter.nro\"\ncounter_end:\n"
        ".balign 4096\nrelay_file: .incbin \"relay.nro\"\nrelay_end:\n"
        ".text\n");
extern const char counter_file[], counter_end[], relay_file[], relay_end[];
extern const char _start[];

typedef struct { long long tag; u64 value; } Dyn;
typedef struct { u64 offset, info; long long addend; } Rela;
typedef struct { u32 name; unsigned char info, other; unsigned short section; u64 value, size; } Sym;
typedef struct { u64 base; const char* names; const Sym* symbols; u32 count; const Rela *rela, *plt; u64 rela_size, plt_size; const u64* init; u64 init_size; } Module;

static Module g_modules[3];              // the program, counter, relay; base 0: not loaded
static Handle g_ro;
static char* g_heap;
static int g_noted;
static int g_stop;
static u64 g_wrong, g_used;

EXPORT void note(int value) { __atomic_store_n(&g_noted, value, __ATOMIC_SEQ_CST); }

static int same(const char* a, const char* b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}
static void copy(char* to, const char* from, u64 n) {
    for (u64 i = 0; i < n; i++) to[i] = from[i];
}

static void read_module(Module* m, u64 base) {
    const u32* mod0 = (const u32*)(base + *(const u32*)(base + 4));
    m->rela_size = m->plt_size = m->init_size = 0;
    for (const Dyn* d = (const Dyn*)((u64)mod0 + (long long)(int)mod0[1]); d->tag; d++) {
        const u64 at = base + d->value;
        if (d->tag == 4) m->count = ((const u32*)at)[1];
        if (d->tag == 5) m->names = (const char*)at;
        if (d->tag == 6) m->symbols = (const Sym*)at;
        if (d->tag == 7) m->rela = (const Rela*)at;
        if (d->tag == 8) m->rela_size = d->value;
        if (d->tag == 2) m->plt_size = d->value;
        if (d->tag == 23) m->plt = (const Rela*)at;
        if (d->tag == 25) m->init = (const u64*)at;
        if (d->tag == 27) m->init_size = d->value;
    }
    m->base = base;
}

static u64 find(const char* name) {
    for (int k = 0; k < 3; k++) {
        const Module* m = &g_modules[k];
        if (!m->base) continue;
        for (u32 i = 1; i < m->count; i++)
            if (m->symbols[i].section && same(m->names + m->symbols[i].name, name)) return m->base + m->symbols[i].value;
    }
    return 0;
}

static int relocate(const Module* m, const Rela* r, u64 size) {
    for (u64 i = 0; i < size / sizeof(Rela); i++) {
        const u32 kind = (u32)r[i].info;
        u64* slot = (u64*)(m->base + r[i].offset);
        if (kind == 0x403) {                                  // the module's own address
            *slot = m->base + (u64)r[i].addend;
        } else if (kind == 0x401 || kind == 0x402 || kind == 0x101) {
            const u64 at = find(m->names + m->symbols[r[i].info >> 32].name);
            if (!at) return 0;
            *slot = at + (u64)r[i].addend;
        } else {
            return 0;
        }
    }
    return 1;
}

static u32 map(const char* file, u64 size, u64* base) {
    u64 bss = *(const u32*)(file + 0x38);
    if (*(const u32*)(file + 0x1C) & 2) bss += *(const u32*)(file + 0x30) + *(const u32*)(file + 0x34) - size;       // a packed file grows
    const u64 args[5] = {0, (u64)file, size, bss ? (u64)g_heap + 0x100000 : 0, bss};
    return ipc_call(g_ro, 0, 1, 0, args, 5, base, 0);
}
static u32 unmap(u64 base) {
    const u64 args[2] = {0, base};
    return ipc_call(g_ro, 1, 1, 0, args, 2, 0, 0);
}

static u32 load(int k) {
    const char* file = k == 1 ? counter_file : relay_file;
    const u64 size = (u64)((k == 1 ? counter_end : relay_end) - file);
    copy(g_heap, file, size);
    u64 base = 0;
    const u32 rc = map(g_heap, size, &base);
    if (rc) return rc;
    Module* m = &g_modules[k];
    read_module(m, base);
    if (!relocate(m, m->rela, m->rela_size) || !relocate(m, m->plt, m->plt_size)) return ~0u;
    for (u64 i = 0; i < m->init_size / 8; i++) ((void (*)(void))m->init[i])();
    return 0;
}
static u32 unload(int k) {
    const u64 base = g_modules[k].base;
    g_modules[k].base = 0;
    return unmap(base);
}

static int call(const char* name, int x) {
    int (*f)(int) = (int (*)(int))find(name);
    return f ? f(x) : -2;
}

// Uses one module for as long as the main thread loads and unloads the other.
static void use(void* arg) {
    (void)arg;
    int (*steady)(int) = (int (*)(int))find("steady");
    for (int i = 0; !__atomic_load_n(&g_stop, __ATOMIC_SEQ_CST); i = (i + 1) & 0xFFFF)
    {
        if (steady(i) != 5 * i) __atomic_fetch_add(&g_wrong, 1, __ATOMIC_SEQ_CST);
        __atomic_fetch_add(&g_used, 1, __ATOMIC_SEQ_CST);
    }
    svc_exit_thread();
}

int program_main(void* exception_info, Handle main_thread) {
    if (exception_info || !main_thread) return 1;
    void* heap = 0;
    if (svc_set_heap_size(&heap, 0x200000) || !heap) return 2;
    g_heap = (char*)heap;
    read_module(&g_modules[0], (u64)_start);
    if (ipc_service(&g_ro, "ldr:ro")) return 3;
    const u64 none = 0;
    if (ipc_call(g_ro, 4, 1, 0xFFFF8001u, &none, 1, 0, 0)) return 4;
    char* nrr = g_heap + 0x180000;                            // the list of allowed files; a game reads it from its RomFS
    copy(nrr, "NRR0", 4);
    const u64 list[3] = {0, (u64)nrr, 0x1000};
    if (ipc_call(g_ro, 2, 1, 0, list, 3, 0, 0)) return 5;

    if (load(1)) return 10;
    MemoryInfo info;
    if (svc_query_memory(&info, g_modules[1].base) || info.state != 8 || info.permission != 5) return 11;
    if (call("count", 1) != 106 || g_noted != 106) return 12;
    if (call("count", 1) != 111) return 13;
    if (load(2)) return 14;
    if (call("relay", 2) != 1117 || g_noted != 117) return 15;           // through both modules and back into the program
    u64 base = 0;
    if (map(counter_file, (u64)(counter_end - counter_file), &base) != 0x616) return 16;       // it is there already
    copy(g_heap, relay_file, (u64)(relay_end - relay_file));
    g_heap[0x40] ^= 1;
    if (map(g_heap, (u64)(relay_end - relay_file), &base) != 0x1216) return 17;                // a module nobody translated

    // One goes and comes back while the other stays: new data, linked with the same functions again.
    const u64 data = g_modules[2].base + *(const u32*)(relay_file + 0x30);
    if (svc_set_memory_permission(data, 0x1000, 1)) return 20;                                 // as nn::ro does with what it has relocated
    if (unload(2)) return 21;
    if (svc_query_memory(&info, data) || info.state != 0) return 22;
    if (unmap(data & ~0xFFFull) != 0x80816) return 23;
    if (load(2) || call("relay", 3) != 1123) return 24;

    // The first goes too; what the second one calls is found again once it is back.
    if (unload(2) || unload(1)) return 30;
    if (load(1) || load(2)) return 31;
    if (call("relay", 0) != 1105) return 32;

    // Modules come and go while another thread runs translated code.
    Handle thread;
    if (svc_create_thread(&thread, use, 0, g_heap + 0x200000, 44, -2) || svc_start_thread(thread)) return 40;
    // 200 times, and as long as the other thread has not begun
    for (int i = 0; i < 200 || (i < 20000 && !__atomic_load_n(&g_used, __ATOMIC_SEQ_CST)); i++)
        if (unload(2) || load(2) || call("relay", 0) != 1105 + 5 * (i + 1)) return 41;
    const u64 used = __atomic_load_n(&g_used, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_stop, 1, __ATOMIC_SEQ_CST);
    if (svc_wait_one(thread, 5000000000ll)) return 42;
    svc_close_handle(thread);
    if (g_wrong) return 43;
    if (!used) return 44;

    if (unload(2) || unload(1)) return 50;
    const u64 gone[2] = {0, (u64)nrr};
    if (ipc_call(g_ro, 3, 1, 0, gone, 2, 0, 0) || ipc_call(g_ro, 3, 1, 0, gone, 2, 0, 0) != 0x80A16) return 51;
    static const char done[] = "Two modules were loaded, linked, called and unloaded";
    svc_print(done, sizeof done - 1);
    return 0;
}
