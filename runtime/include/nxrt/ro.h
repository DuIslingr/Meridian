// SPDX-License-Identifier: GPL-3.0-or-later
// Program modules a game loads while it runs: NRO files, through nn::ro and the service ldr:ro (src/services/ro.cpp).
//
// The console puts such a file at a free address and runs it. Here its code has to be translated beforehand, for one address: nxrt_add_game(...
// NROS <romfs>) lifts every .nro it is given for a place of its own in [mem::kNroBase, +kNroSize), and the generated table goes to declare()
// before the game starts. When the game loads a file, the service finds its translation by the module id and a checksum of code and read-only
// data, puts the bytes at that place and registers the functions. The rest is the game's own code: nn::ro relocates the module, links it with
// the others and runs its constructors, as on the console. Unloading takes everything back out.
//
// A file without a translation cannot run. The log names it, and [ro] save_unknown = <folder> writes it there, for a game that keeps its modules
// inside archives of its own: add the folder to NROS and build again.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include <nxrecomp/ctx.h>   // NxModule

namespace nxrt::ro {

// One translated NRO; the recompiler makes all of it.
struct Nro {
    const NxModule* nx;
    const uint32_t* abi;
    const char* build_id;           // the module id in the file's header, 64 hex digits
    const uint32_t* code_crc;       // CRC-32 of everything before its data
    const uint64_t* image_size;     // with .bss, whole pages
};

// The modules the game may load. Reserves their addresses, so that nothing else gets them. False, with the reason in *err, when one cannot be
// used. Replaces an earlier list (tests); none of its modules may be loaded then.
bool declare(const Nro* list, size_t count, std::string* err = nullptr);
size_t loaded();                    // how many the game has loaded now

}  // namespace nxrt::ro
