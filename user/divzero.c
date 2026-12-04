#include <stdio.h>
#include <ulib.h>

// zero 是全局变量且初值为 0。GCC 在 -O2 下会把 1/zero 这类除零表达式
// 按“未定义行为”折叠成常量（这里会得到 0），从而看不到 RISC-V 硬件
// 除零返回 -1 的行为。用 noipa（禁止过程间常量传播）加上 inline asm
// 屏障，强制生成真正的 div 指令。
volatile int zero;

__attribute__((noinline, noipa))
static int
runtime_div(int a, int b) {
    asm volatile("" : "+r"(a), "+r"(b));
    return a / b;
}

int
main(void) {
    cprintf("value is %d.\n", runtime_div(1, zero));
    panic("FAIL: T.T\n");
}
