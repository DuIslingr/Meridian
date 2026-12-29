// SPDX-License-Identifier: GPL-3.0-or-later
// Reads and writes of a guest word that may be gone: the kernel's calls get addresses of locks from the game, and a thread that touches a lock
// on a freed stack must get an error, not end the program. No cost while the page is there: the fault itself is turned into `false`, after
// every handler that can bring a page back (write watch, heap commit) has had its turn. `addr` has to be aligned.
#pragma once
#include <cstdint>

namespace nxrt::guest_word {

bool load32(uint64_t addr, uint32_t* out);
bool load64(uint64_t addr, uint64_t* out);
bool store32(uint64_t addr, uint32_t v);
enum class Cas { Done, Other, Gone };       // Other: the word holds something else
Cas cas32(uint64_t addr, uint32_t expected, uint32_t v);

#ifndef _WIN32
uint64_t resume_at(uint64_t rip);           // for the fault handler: where to go on after a fault in one of these, 0 for any other place
#endif

}  // namespace nxrt::guest_word
