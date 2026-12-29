// EXPECT-INSN: \bbl\s+0x[0-9a-f]+ <setjmp>
/* 27_longjmp: a guest longjmp back into a function that is still running: over several frames, with the value 0 (setjmp then returns 1), again
 * and again to the same place, to the outer of two, and past a function that has a setjmp of its own. longjmp_br ends in `br x30`, as in some
 * versions of the SDK's library, longjmp in `ret`.
 */
#include "rt2.h"

#ifdef __aarch64__
typedef u64 jmp_buf[22];
extern "C" {
int setjmp(jmp_buf) __attribute__((returns_twice));
[[noreturn]] void longjmp(jmp_buf, int);
[[noreturn]] void longjmp_br(jmp_buf, int);
}
#define RESTORE "ldp x19, x20, [x0]\n ldp x21, x22, [x0, #16]\n ldp x23, x24, [x0, #32]\n ldp x25, x26, [x0, #48]\n ldp x27, x28, [x0, #64]\n" \
    "ldp x29, x30, [x0, #80]\n ldr x2, [x0, #104]\n mov sp, x2\n ldp d8, d9, [x0, #112]\n ldp d10, d11, [x0, #128]\n ldp d12, d13, [x0, #144]\n" \
    "ldp d14, d15, [x0, #160]\n cmp w1, #0\n csinc w0, w1, wzr, ne\n"
asm(".text\n .global setjmp\n .type setjmp, %function\n setjmp:\n"
    "stp x19, x20, [x0]\n stp x21, x22, [x0, #16]\n stp x23, x24, [x0, #32]\n stp x25, x26, [x0, #48]\n stp x27, x28, [x0, #64]\n"
    "stp x29, x30, [x0, #80]\n mov x2, sp\n str x2, [x0, #104]\n stp d8, d9, [x0, #112]\n stp d10, d11, [x0, #128]\n stp d12, d13, [x0, #144]\n"
    "stp d14, d15, [x0, #160]\n mov x0, #0\n ret\n .size setjmp, .-setjmp\n"
    ".global longjmp\n .type longjmp, %function\n longjmp:\n" RESTORE "ret\n .size longjmp, .-longjmp\n"
    ".global longjmp_br\n .type longjmp_br, %function\n longjmp_br:\n" RESTORE "br x30\n .size longjmp_br, .-longjmp_br\n");
#else
#include <setjmp.h>
#define longjmp_br longjmp
#endif

static u64 nrec;
static void rec(u64 v) { results[nrec++] = v; }

static jmp_buf outer, inner;

__attribute__((noinline)) static int deep(int n, int value, bool br) {
    volatile int keep = n;
    if (n == 0) {
        if (br) longjmp_br(outer, value);
        longjmp(outer, value);
    }
    return deep(n - 1, value, br) + keep;
}

__attribute__((noinline)) static int once(int depth, int value, bool br) {
    volatile int before = depth * 100;
    const int r = setjmp(outer);
    if (r == 0) return deep(depth, value, br);
    return before + r;
}

__attribute__((noinline)) static int middle(int value) {       // has a setjmp of its own, which the jump to outer passes by
    if (setjmp(inner)) return -1;
    return deep(2, value, true);
}

struct Level { jmp_buf at; Level* up; };
__attribute__((noinline)) static int recursive(int n, Level* up) {        // the same function several times on the stack: the right one goes on
    Level here;
    here.up = up;
    volatile int level = n;
    const int r = setjmp(here.at);
    if (r) return level * 10 + r;
    if (n) return recursive(n - 1, &here) + 1000;
    longjmp(here.up->up->at, 7);
}

extern "C" void test_main(void) {
    rec(once(0, 5, false));
    rec(once(3, 5, true));
    rec(once(3, 0, false));
    volatile int rounds = 0;
    const int r = setjmp(outer);
    rec(500 + r);
    if (++rounds < 4) deep(rounds, rounds, rounds & 1);
    volatile bool again = false;
    if (setjmp(outer) == 0) rec(middle(9));
    else again = true;
    rec(again);
    if (setjmp(inner) == 0) longjmp(inner, 77);
    rec(recursive(3, nullptr));
}
