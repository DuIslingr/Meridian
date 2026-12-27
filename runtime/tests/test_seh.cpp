// SPDX-License-Identifier: GPL-3.0-or-later
// NX_TRY (include/nxrt/win_compat.h): the Linux stand-in for __try/__except. Every way out of a block must unlink its frame, and a fault in
// a catch body belongs to the outer block, as on Windows.
#include <cstdint>
#include <stdexcept>

#ifndef _WIN32
#include "nxrt/win_compat.h"
#endif
#include "test_framework.h"

NXTEST_GROUP(seh)

#ifdef _WIN32
NXTEST(linux_only) { ::nxtest::skip("Windows has __try"); }
#else

namespace {

// The fault sits in a called function, like at the real sites.
[[gnu::noinline]] void bad_store() { *reinterpret_cast<volatile uint32_t*>(uintptr_t{8}) = 1; }

// The innermost frame linked on this thread.
[[gnu::noinline]] NX_TRY_FRAME* top_frame() {
    NX_TRY_FRAME probe;
    NX_TRY_FRAME* top = nxrt_seh_push(&probe)->prev;
    nxrt_seh_pop(&probe);
    return top;
}

[[gnu::noinline]] bool return_from_try() {
    NX_TRY {
        return true;
    } NX_SEH_CATCH(return false);
}

[[gnu::noinline]] bool return_from_catch() {
    NX_TRY {
        bad_store();
        return false;
    } NX_SEH_CATCH(return true);
}

[[gnu::noinline]] void throw_from_try() {
    NX_TRY {
        throw std::runtime_error("x");
    } NX_SEH_CATCH();
}

// True when a fault after fn() reaches this function's own block.
[[gnu::noinline]] bool outer_catches_after(bool (*fn)()) {
    NX_TRY {
        fn();
        bad_store();
        return false;
    } NX_SEH_CATCH(return true);
}

volatile int g_inner = 0;

[[gnu::noinline]] void fault_in_catch() {
    NX_TRY {
        bad_store();
    } NX_CATCH {
        (void)nxrt_rec_;
        (void)nxrt_ep_;
        g_inner = g_inner + 1;
        if (g_inner < 3) bad_store();      // bounded: a frame that is still linked catches its own handler's fault
    } NX_END_TRY;
}

[[gnu::noinline]] void catches_another_code() {
    NX_TRY {
        bad_store();
    } NX_SEH_CATCH_IS(EXCEPTION_ILLEGAL_INSTRUCTION, g_inner = g_inner + 1);
}

[[gnu::noinline]] DWORD outer_code(void (*fn)()) {
    NX_TRY {
        fn();
        return 0;
    } NX_CATCH {
        (void)nxrt_ep_;
        return nxrt_rec_->ExceptionCode;
    } NX_END_TRY;
}

}  // namespace

NXTEST(return_from_the_try_body_unlinks) {
    NX_TRY_FRAME* const top = top_frame();
    CHECK(return_from_try());
    REQUIRE(top_frame() == top);
    CHECK(outer_catches_after(return_from_try));
    CHECK(top_frame() == top);
}

NXTEST(return_from_the_catch_body_unlinks) {
    NX_TRY_FRAME* const top = top_frame();
    CHECK(return_from_catch());
    REQUIRE(top_frame() == top);
    CHECK(outer_catches_after(return_from_catch));
    CHECK(top_frame() == top);
}

NXTEST(a_cpp_exception_through_the_block_unlinks) {
    NX_TRY_FRAME* const top = top_frame();
    bool caught = false;
    try { throw_from_try(); } catch (const std::runtime_error&) { caught = true; }
    CHECK(caught);
    CHECK(top_frame() == top);
}

NXTEST(a_fault_in_the_catch_body_goes_to_the_outer_block) {
    NX_TRY_FRAME* const top = top_frame();
    g_inner = 0;
    CHECK_EQ(outer_code(fault_in_catch), static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION));
    CHECK_EQ(static_cast<int>(g_inner), 1);
    CHECK(top_frame() == top);
}

NXTEST(a_code_the_inner_block_does_not_want_goes_to_the_outer_block) {
    NX_TRY_FRAME* const top = top_frame();
    g_inner = 0;
    CHECK_EQ(outer_code(catches_another_code), static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION));
    CHECK_EQ(static_cast<int>(g_inner), 0);
    CHECK(top_frame() == top);
}

#endif  // !_WIN32
