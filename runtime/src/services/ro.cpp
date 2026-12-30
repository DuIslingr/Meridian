// SPDX-License-Identifier: GPL-3.0-or-later
// ldr:ro, the service behind nn::ro: loads and unloads NRO files. See nxrt/ro.h for how a translated module gets there.
// Commands, checks and results: https://switchbrew.org/wiki/RO_services and Atmosphere's stratosphere/ro (GPL-2.0: facts only). That the image is
// put back from the game's own file, with the kernel's permissions, and the build id as the key: kar-ns2-recomp by Duck912 (GPL-3.0-or-later),
// commit 0d7aaeb.
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/nxmodule.h"
#include "nxrt/ro.h"
#include "nxrt/svc.h"
#include "../loader/unpack.h"
#include "services_internal.h"

namespace nxrt::ro {
namespace {

using ipc::Request;
using ipc::Response;
using services::res;

constexpr const char* kTag = "ro";
constexpr uint32_t kAlreadyLoaded = res(22, 3), kBadNro = res(22, 4), kBadNrr = res(22, 6), kTooManyNro = res(22, 7), kTooManyNrr = res(22, 8),
                   kNotAuthorized = res(22, 9), kBadBss = res(22, 11), kInternalError = res(22, 1023), kBadAddress = res(22, 1025), kBadSize = res(22, 1026),
                   kNotLoaded = res(22, 1028), kNotRegistered = res(22, 1029);
constexpr size_t kMaxNro = 64, kMaxNrr = 64;

struct Loaded {
    const Nro* nro;
    Module* image;
    std::array<uint8_t, 32> id;
};

std::mutex g_mu;                    // everything below, and one load or unload at a time
std::vector<Nro> g_known;
std::vector<Loaded> g_loaded;
std::vector<uint64_t> g_nrr;        // where the registered NRRs are

unsigned long long ull(uint64_t v) { return v; }
template <class T>
T rd(uint64_t a) { T v; std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(a)), sizeof v); return v; }
uint64_t pages(uint64_t n) { return (n + mem::kPage - 1) & ~(mem::kPage - 1); }

// CRC-32 as zlib has it, eight bytes at a time: a module may be tens of megabytes, and the game waits.
uint32_t crc32(const uint8_t* p, size_t n) {
    static const auto t = [] {
        std::array<std::array<uint32_t, 256>, 8> a{};
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            a[0][i] = c;
        }
        for (uint32_t i = 0; i < 256; i++)
            for (int k = 1; k < 8; k++) a[k][i] = a[0][a[k - 1][i] & 0xFF] ^ (a[k - 1][i] >> 8);
        return a;
    }();
    uint32_t c = ~0u;
    for (; n >= 8; p += 8, n -= 8) {
        uint32_t lo, hi;
        std::memcpy(&lo, p, 4);
        std::memcpy(&hi, p + 4, 4);
        lo ^= c;
        c = t[7][lo & 0xFF] ^ t[6][lo >> 8 & 0xFF] ^ t[5][lo >> 16 & 0xFF] ^ t[4][lo >> 24] ^ t[3][hi & 0xFF] ^ t[2][hi >> 8 & 0xFF] ^ t[1][hi >> 16 & 0xFF] ^ t[0][hi >> 24];
    }
    for (; n; p++, n--) c = t[0][(c ^ *p) & 0xFF] ^ (c >> 8);
    return ~c;
}

std::string hex(const std::array<uint8_t, 32>& id) {
    std::string s;
    for (uint8_t b : id) {
        s += "0123456789abcdef"[b >> 4];
        s += "0123456789abcdef"[b & 15];
    }
    return s;
}

// The name the SDK's linker leaves at the start of the read-only data: a zero, a length, the path of the build. "" when there is none.
std::string name_in(uint64_t ro, uint64_t size) {
    if (size < 8 || rd<uint32_t>(ro) != 0) return {};
    const uint32_t n = rd<uint32_t>(ro + 4);
    if (!n || n > 0x200 || n > size - 8) return {};
    std::string s(reinterpret_cast<const char*>(static_cast<uintptr_t>(ro + 8)), n);
    if (std::any_of(s.begin(), s.end(), [](unsigned char c) { return c < 0x20 || c > 0x7E; })) return {};
    return s.substr(s.find_last_of("\\/") + 1);          // npos + 1: from the start
}

void tell_unknown(uint64_t nro, uint64_t size, uint64_t ro, uint64_t ro_size, const std::string& id, bool changed) {
    const std::string name = name_in(ro, ro_size);
    NXLOG_E(kTag, "The game loads the program module %s (build id %s, 0x%llx bytes), %s. Its code cannot run. Give the .nro file to nxrt_add_game(... NROS ...) "
            "and build again.", name.empty() ? "without a name" : name.c_str(), id.substr(0, 40).c_str(), ull(size),
            changed ? "whose code is not the one this port was made from (a mod or another version?)" : "which this port was made without");
    const std::string dir = config_get_str("ro", "save_unknown", "");
    if (dir.empty()) return;
    std::error_code ec;
    const std::filesystem::path file = std::filesystem::path(dir) / (id.substr(0, 16) + ".nro");
    std::filesystem::create_directories(dir, ec);
    std::ofstream f(file, std::ios::binary);
    f.write(reinterpret_cast<const char*>(static_cast<uintptr_t>(nro)), static_cast<std::streamsize>(size));
    if (f.flush()) NXLOG_I(kTag, "written to %s", file.string().c_str());
    else NXLOG_E(kTag, "cannot write %s", file.string().c_str());
}

// The memory image of a packed file, `image_size` bytes. System version 23 brought these: the first page holds the headers, the rest of the file is
// an LZ4 frame, and a second header at 0x80 has the file's real size. Its checksum of the unpacked bytes is not looked at: what matters of them is
// compared with the translation, and the frame has to give exactly the right size.
bool unpack_nro(const uint8_t* file, uint64_t size, uint64_t image_size, std::vector<uint8_t>& out) {
    const uint64_t at = reinterpret_cast<uintptr_t>(file);
    const uint32_t length = rd<uint32_t>(at + 0x90);
    if (!(rd<uint32_t>(at + 0x1C) & 1) || rd<uint32_t>(at + 0x3C) != 0x80 || rd<uint32_t>(at + 0x80) != 0x3041524Eu /* NRA0 */ ||
        rd<uint32_t>(at + 0x98) != 0x20 || rd<uint32_t>(at + 0x9C) != 0xE0 || length < mem::kPage || pages(length) != size)
        return false;
    if (image_size / 256 > size) return false;           // LZ4 makes at most 255 bytes of one: a damaged header, no reason to take that memory
    out.resize(static_cast<size_t>(image_size));
    std::memcpy(out.data(), file, mem::kPage);
    return unpack::lz4_frame(file + mem::kPage, length - mem::kPage, out.data() + mem::kPage, out.size() - mem::kPage);
}

// MapManualLoadModuleMemory(pid, nro address, nro size, bss address, bss size) -> address. The process id takes the first eight bytes.
uint32_t load(Request& req, Response& rsp) {
    const uint64_t nro = req.arg<uint64_t>(8), size = req.arg<uint64_t>(16), bss = req.arg<uint64_t>(24), bss_size = req.arg<uint64_t>(32);
    std::lock_guard<std::mutex> lk(g_mu);
    if (nro % mem::kPage || bss % mem::kPage) return kBadAddress;
    if (!size || size % mem::kPage || bss_size % mem::kPage || nro + size < nro || bss + bss_size < bss) return kBadSize;
    if (!mem::is_mapped(nro, size)) return kBadAddress;
    if (g_loaded.size() >= kMaxNro) return kTooManyNro;

    uint32_t part[6];                                                       // offset and size of code, read-only data, data
    std::memcpy(part, reinterpret_cast<const void*>(static_cast<uintptr_t>(nro + 0x20)), sizeof part);
    if (rd<uint32_t>(nro + 0x10) != 0x304F524Eu /* NRO0 */ || rd<uint32_t>(nro + 0x18) != size) return kBadNro;
    const uint64_t zeros = pages(rd<uint32_t>(nro + 0x38));
    const bool packed = rd<uint32_t>(nro + 0x1C) & 2;
    uint64_t at = 0;
    for (int i = 0; i < 6; i += 2) {
        if (part[i] != at || part[i + 1] % mem::kPage) return kBadNro;
        at += part[i + 1];
    }
    // The memory for .bss also takes what a packed file needs beyond its own pages.
    if (packed ? at <= size || at - size + zeros != bss_size : zeros != bss_size) return packed && at > size ? kBadBss : kBadNro;
    if (!packed && at != size) return kBadNro;

    const auto id = rd<std::array<uint8_t, 32>>(nro + 0x40);
    if (std::any_of(g_loaded.begin(), g_loaded.end(), [&](const Loaded& l) { return l.id == id; })) return kAlreadyLoaded;

    // The console asks here whether a registered NRR lists the file. That guards the console against code its owner may not run; what runs here
    // is what the port was built with, so there is nothing to ask.
    const uint8_t* image_data = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(nro));
    std::vector<uint8_t> unpacked;
    if (packed) {
        if (!unpack_nro(image_data, size, at, unpacked)) return kBadNro;
        image_data = unpacked.data();
    }
    const std::string text = hex(id);
    const uint32_t crc = crc32(image_data, part[4]);
    const Nro* found = nullptr;
    bool same_id = false;
    for (const Nro& k : g_known) {
        if (text != k.build_id) continue;
        same_id = true;
        if (crc == *k.code_crc && at + zeros == *k.image_size) found = &k;
    }
    if (!found) {
        tell_unknown(nro, size, reinterpret_cast<uintptr_t>(image_data) + part[2], part[3], text, same_id);
        return kNotAuthorized;
    }

    LoadOptions opt;
    opt.name = found->nx->name;
    opt.base = found->nx->base;
    std::string err;
    Module* image = module_load_nro_memory(image_data, static_cast<size_t>(at), opt, &err);
    if (!image) return kInternalError;                                      // logged by the loader
    if (!nxmodule_register(image, found->nx, *found->abi).ok()) {
        module_unload_nro(image);
        return kInternalError;
    }
    g_loaded.push_back({found, image, id});
    NXLOG_I(kTag, "%s loaded at 0x%llx (%zu loaded)", found->nx->name, ull(opt.base), g_loaded.size());
    rsp.push<uint64_t>(opt.base);
    return 0;
}

void unload(const Loaded& l) {
    nxmodule_unregister(l.nro->nx);
    svc_forget_permission_locks(l.image->base(), l.image->size());
    module_unload_nro(l.image);
}

// UnmapManualLoadModuleMemory(pid, address)
uint32_t unload_command(Request& req, Response&) {
    const uint64_t at = req.arg<uint64_t>(8);
    std::lock_guard<std::mutex> lk(g_mu);
    if (at % mem::kPage) return kBadAddress;
    const auto it = std::find_if(g_loaded.begin(), g_loaded.end(), [&](const Loaded& l) { return l.nro->nx->base == at; });
    if (it == g_loaded.end()) return kNotLoaded;
    unload(*it);
    NXLOG_I(kTag, "%s unloaded", it->nro->nx->name);
    g_loaded.erase(it);
    return 0;
}

// RegisterModuleInfo(pid, nrr address, nrr size): the list of the files the game may load. Its layout behind the first word is not the same on
// both consoles, and nothing here depends on it.
uint32_t add_list(Request& req, Response&) {
    const uint64_t nrr = req.arg<uint64_t>(8), size = req.arg<uint64_t>(16);
    std::lock_guard<std::mutex> lk(g_mu);
    if (nrr % mem::kPage) return kBadAddress;
    if (!size || size % mem::kPage || nrr + size < nrr) return kBadSize;
    if (!mem::is_mapped(nrr, size)) return kBadAddress;
    if (g_nrr.size() >= kMaxNrr) return kTooManyNrr;
    if (rd<uint32_t>(nrr) != 0x3052524Eu /* NRR0 */) return kBadNrr;
    g_nrr.push_back(nrr);
    return 0;
}

// UnregisterModuleInfo(pid, nrr address)
uint32_t remove_list(Request& req, Response&) {
    const uint64_t nrr = req.arg<uint64_t>(8);
    std::lock_guard<std::mutex> lk(g_mu);
    if (nrr % mem::kPage) return kBadAddress;
    const auto it = std::find(g_nrr.begin(), g_nrr.end(), nrr);
    if (it == g_nrr.end()) return kNotRegistered;
    g_nrr.erase(it);
    return 0;
}

bool give_up(std::string* err, const std::string& why) {
    if (err) *err = why;
    NXLOG_E(kTag, "%s", why.c_str());
    return false;
}

}  // namespace

bool declare(const Nro* list, size_t count, std::string* err) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_loaded.empty()) return give_up(err, "a module is loaded");
    for (const Nro& k : g_known) mem::release_fixed(k.nx->base);
    g_known.clear();
    for (size_t i = 0; i < count; i++) {
        const Nro& n = list[i];
        const std::string name = n.nx->name;
        if (*n.abi != kAbiVersion) return give_up(err, name + " was translated by a recompiler of another version: build it again");
        const uint64_t size = (*n.image_size + mem::kAllocGranularity - 1) & ~(mem::kAllocGranularity - 1);
        if (n.nx->base < mem::kNroBase || n.nx->base - mem::kNroBase > mem::kNroSize - size)
            return give_up(err, name + " was translated for an address outside the range for modules a game loads");
        if (!mem::reserve_fixed(n.nx->base, size, n.nx->name)) return give_up(err, "the address of " + name + " is taken");
        g_known.push_back(n);
    }
    if (count) NXLOG_I(kTag, "%zu modules the game may load while it runs", count);
    return true;
}

size_t loaded() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_loaded.size();
}

}  // namespace nxrt::ro

namespace nxrt::services {

void register_ro() {
    add("ldr:ro", [] {
        return make_iface("IRoInterface", [](ipc::Service& s) {
            s.add_cmd(0, "MapManualLoadModuleMemory", ro::load);
            s.add_cmd(1, "UnmapManualLoadModuleMemory", ro::unload_command);
            s.add_cmd(2, "RegisterModuleInfo", ro::add_list);
            s.add_cmd(3, "UnregisterModuleInfo", ro::remove_list);
            s.add_cmd(4, "RegisterProcessHandle", [](ipc::Request&, ipc::Response&) -> uint32_t { return 0; });
            s.add_cmd(10, "RegisterModuleInfoWithUserProcessHandle", ro::add_list);
        });
    });
}

// The list of declare() stays: it is part of the program.
void ro_reset() {
    std::lock_guard<std::mutex> lk(ro::g_mu);
    for (const ro::Loaded& l : ro::g_loaded) ro::unload(l);
    ro::g_loaded.clear();
    ro::g_nrr.clear();
}

}  // namespace nxrt::services
