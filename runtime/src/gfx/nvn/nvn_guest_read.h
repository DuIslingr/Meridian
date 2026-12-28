// SPDX-License-Identifier: GPL-3.0-or-later
// Copies out of (and into) the game's memory that survive the game giving it back. A GPU address still maps memory that svcUnmapPhysicalMemory
// has taken away since, and a binding (64 KB for a program's constants is common) often runs past what is left: the shader never looks at that
// part, but a copy of the binding does.
#pragma once
#include <cstddef>
#include <cstdint>

namespace nxrt::nvn::be::gpu {

// n bytes of the game's memory into dst. Pages that are gone read as zeros; false when there were any. A page found gone is remembered per
// thread until the next submission, so a binding that is drawn again and again faults once.
bool guest_read(void* dst, const void* src, size_t n);
// n bytes into the game's memory. Pages that are gone are left out; false when there were any.
bool guest_write(void* dst, const void* src, size_t n);
// Every page of [p, p + n) can be read now: for code that reads the game's memory in place.
bool guest_there(const void* p, size_t n);
// A submission begins: pages found gone are tried again.
void guest_read_next_submission();
uint64_t guest_gone_reads();   // copies that met such a page (statistics)

}  // namespace nxrt::nvn::be::gpu
