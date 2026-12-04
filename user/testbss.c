#include <stdio.h>
#include <ulib.h>

#define ARRAYSIZE (1024*1024)

uint32_t bigarray[ARRAYSIZE];

int
main(void) {
    cprintf("Making sure bss works right...\n");
    int i;
    for (i = 0; i < ARRAYSIZE; i ++) {
        if (bigarray[i] != 0) {
            panic("bigarray[%d] isn't cleared!\n", i);
        }
    }
    for (i = 0; i < ARRAYSIZE; i ++) {
        bigarray[i] = i;
    }
    for (i = 0; i < ARRAYSIZE; i ++) {
        if (bigarray[i] != i) {
            panic("bigarray[%d] didn't hold its value!\n", i);
        }
    }

    cprintf("Yes, good.  Now doing a wild write off the end...\n");
    cprintf("testbss may pass.\n");

    // 故意越界写，用于测试非法内存访问。
    // 这里用指针运算而不是数组下标：GCC 在 -O2 下能静态推断出
    // bigarray[ARRAYSIZE + 1024] 越界并给出 -Warray-bounds 警告，
    // 而本测试本来就是“故意越界”，该警告只是噪声。
    *(volatile uint32_t *)((uintptr_t)bigarray +
                           (ARRAYSIZE + 1024) * sizeof(uint32_t)) = 0;
    // asm volatile ("int $0x14");
    exit(0);
    panic("FAIL: T.T\n");
}

