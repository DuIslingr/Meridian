// SPDX-License-Identifier: GPL-3.0-or-later
// nx_catch_call: the catch frames of lifted functions that contain a catch clause (recomp ctx.h; ssbu-recomp's nro_catch_call is the
// model, only its name and idea are used). The lifter enters such a function as nx_catch_call(c, u_<entry>). This runs body(c, 0)
// under a setjmp frame keyed by the guest SP at entry (= the function's CFA). When the unwinder lands in that function it stores the
// landing pad in the frame and longjmps here, discarding every host frame above; the loop then calls body(c, pad), which resumes the
// lifted function at the pad. The same function may be landed in again (a try inside a loop), hence the loop.
#include "eh_internal.h"
#include "nxrt/dispatch.h"
#include "nxrt/eh.h"
#include "nxrt/nxmodule.h"

extern "C" void nx_catch_call(Ctx* c, void (*body)(Ctx*, uint64_t)) {
    using namespace nxrt::eh::detail;
    CatchRec rec;
    rec.body = body;
    rec.cfa = c->x[31];
    catch_stack().push_back(&rec);
    // State that dispatch_call / host_import set up and restore on the way out; a longjmp skips that, so put it back by hand.
    const char* const saved_hle = nxrt::hle_current_name();
    const char* const saved_in_import = c->in_import;
    const uint64_t saved_import_from = c->import_from;
    const uint32_t saved_cb_flags = nxrt::host_callback_flags();   // a host bit set inside a guest callback the exception left
    volatile uint64_t pad = 0;
    for (;;) {
        if (setjmp(rec.jb) == 0) {
            body(c, pad);
            break;
        }
        pad = rec.pad;                                   // landed here by an exception or a longjmp
        nxrt::hle_restore_current(saved_hle);
        c->in_import = saved_in_import;
        c->import_from = saved_import_from;
        nxrt::host_callback_restore(saved_cb_flags);
    }
    auto& st = catch_stack();
    for (size_t i = st.size(); i-- > 0;)
        if (st[i] == &rec) { st.resize(i); break; }
}

namespace nxrt::eh {

// A guest longjmp: it has put back the registers, and jumps to the instruction behind a setjmp call. The lifter made that address a pad of the
// function that called setjmp and enters the function through nx_catch_call. Its frame is the innermost one of that function that holds the
// guest's stack pointer. Returns when the address is no such place, or the function has returned already.
void jump_back(Ctx* c, uint64_t addr) {
    void (*body)(Ctx*, uint64_t) = nullptr;
    if (const NxModule* m = nxmodule_at(addr)) {
        int lo = 0, hi = m->nresume - 1;
        while (lo <= hi) {
            const int mid = (lo + hi) / 2;
            if (m->resume[mid].pad == addr) { body = m->resume[mid].fn; break; }
            if (m->resume[mid].pad < addr) lo = mid + 1; else hi = mid - 1;
        }
    }
    if (!body) return;
    auto& stack = detail::catch_stack();
    for (size_t i = stack.size(); i-- > 0;) {
        if (stack[i]->cfa <= c->x[31] || stack[i]->body != body) continue;
        detail::CatchRec* rec = stack[i];
        rec->pad = addr;
        rec->landed = true;
        stack.resize(i + 1);
        longjmp(rec->jb, 1);
    }
}

}  // namespace nxrt::eh
