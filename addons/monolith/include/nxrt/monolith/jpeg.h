// SPDX-License-Identifier: GPL-3.0-or-later
// JPEG pictures of the menus: nn::image::JpegDecoder::Decode through the system's libjpeg-turbo.
// The sdk's decoder is libjpeg-turbo built for the console; lifted, its NEON loops run element by element and one picture took 60-115 ms, with the
// main game thread waiting for it. The host library decodes the same data to the same pixels (accurate DCT, plain chroma upsampling, as the
// sdk sets them). It is opened at run time: without it, and for anything but a plain YCbCr picture without errors, the sdk's decoder runs as before.
// NXRT_SDK_JPEG=1 keeps the sdk's decoder.
#pragma once
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "nxrt/abi.h"
#include "nxrt/dispatch.h"
#include "nxrt/log.h"
#include "nxrt/module.h"
#include "nxrt/nxmodule.h"

namespace nxrt::monolith::jpeg {

inline constexpr const char* kDecode = "_ZN2nn5image11JpegDecoder6DecodeEPvmi";

// The part of the TurboJPEG 2 API used here (still in version 3).
struct Turbo {
    void* (*init)() = nullptr;
    int (*header)(void*, const unsigned char*, unsigned long, int*, int*, int*, int*) = nullptr;
    int (*decompress)(void*, const unsigned char*, unsigned long, unsigned char*, int, int, int, int, int) = nullptr;
    int (*destroy)(void*) = nullptr;
    bool ok() const { return init && header && decompress && destroy; }
};
inline Turbo load_turbo() {
    Turbo t;
#ifdef _WIN32
    HMODULE lib = LoadLibraryA("turbojpeg.dll");
    const auto sym = [&](const char* n) { return reinterpret_cast<void*>(GetProcAddress(lib, n)); };
#else
    void* lib = dlopen("libturbojpeg.so.0", RTLD_NOW | RTLD_LOCAL);
    const auto sym = [&](const char* n) { return dlsym(lib, n); };
#endif
    if (!lib) return t;
    t.init = reinterpret_cast<decltype(t.init)>(sym("tjInitDecompress"));
    t.header = reinterpret_cast<decltype(t.header)>(sym("tjDecompressHeader3"));
    t.decompress = reinterpret_cast<decltype(t.decompress)>(sym("tjDecompress2"));
    t.destroy = reinterpret_cast<decltype(t.destroy)>(sym("tjDestroy"));
    return t;
}
inline const Turbo& turbo() { static const Turbo t = load_turbo(); return t; }

struct Handle {   // one per thread that decodes
    void* h = nullptr;
    ~Handle() { if (h) turbo().destroy(h); }
};

// The guest object: +0x10 state (2: analyzed), +0x18 data, +0x20 size, +0x28 resolution denominator, +0x2c pixel format, +0x30 width, +0x34 height.
// False: nothing the caller can use was written, the sdk's decoder has to do it.
inline bool decode(uint64_t self, uint64_t out, uint64_t out_size, int row_align) {
    const auto u32 = [self](int o) { uint32_t v; std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(self + o)), 4); return v; };
    const auto u64 = [self](int o) { uint64_t v; std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uintptr_t>(self + o)), 8); return v; };
    constexpr int kTjRgb = 0, kTjRgba = 7, kTjYCbCr = 1, kFastUpsample = 256, kAccurateDct = 4096;
    const int format = static_cast<int>(u32(0x2c)), w = static_cast<int>(u32(0x30)), h = static_cast<int>(u32(0x34));
    const uint64_t data = u64(0x18), size = u64(0x20);
    if (static_cast<int>(u32(0x10)) < 2 || u32(0x28) != 1 || (format != 0xa && format != 0xe) || !data || !size || !out) return false;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || row_align <= 0 || row_align > 4096) return false;
    const int bpp = format == 0xa ? 3 : 4, row = (w + row_align - 1) / row_align * row_align;
    if (out_size < (static_cast<uint64_t>(row) * (h - 1) + w) * bpp) return false;
    static thread_local Handle t;
    if (!t.h && !(t.h = turbo().init())) return false;
    const auto* src = reinterpret_cast<const unsigned char*>(static_cast<uintptr_t>(data));
    int jw = 0, jh = 0, sub = 0, space = -1;
    if (turbo().header(t.h, src, static_cast<unsigned long>(size), &jw, &jh, &sub, &space) != 0) return false;
    if (jw != w || jh != h || space != kTjYCbCr) return false;
    return turbo().decompress(t.h, src, static_cast<unsigned long>(size), reinterpret_cast<unsigned char*>(static_cast<uintptr_t>(out)), w, row * bpp, h,
                              bpp == 3 ? kTjRgb : kTjRgba, kFastUpsample | kAccurateDct) == 0;   // a warning too: the sdk decides about damaged data
}

inline std::atomic<uint64_t> g_sdk{0};   // the sdk's Decode

inline void hle_decode(::Ctx* c) {   // Result Decode(this, void* out, size_t out_size, int row_align)
    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t self = c->x[0];
    uint32_t dim[2]; std::memcpy(dim, reinterpret_cast<const void*>(static_cast<uintptr_t>(self + 0x30)), 8);
    const bool host = decode(self, c->x[1], c->x[2], static_cast<int>(c->x[3]));
    if (host) c->x[0] = 0;
    else nxrt::dispatch_call(c, g_sdk.load());
    static std::atomic<int> n{0};
    if (n.fetch_add(1) < 100)
        NXLOG_I("monolith", "jpeg: %ux%u in %.1f ms (%s)", dim[0], dim[1], std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
                host ? "libjpeg-turbo" : "the sdk's decoder");
}

inline bool install() {
    if (std::getenv("NXRT_SDK_JPEG")) return false;
    const uint64_t def = nxrt::nxmodule_find_export(kDecode);
    if (!def || !turbo().ok()) {
        NXLOG_I("monolith", "jpeg: %s: the sdk's decoder is used", def ? "libturbojpeg was not found" : "no decoder in the sdk");
        return false;
    }
    g_sdk = def;
    nxrt::hle_register(kDecode, hle_decode);
    nxrt::module_override_symbol(kDecode);
    return true;
}

}  // namespace nxrt::monolith::jpeg
