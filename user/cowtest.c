#include <stdio.h>
#include <ulib.h>

// COW 测试：父进程先初始化全局数据，fork 后子进程修改数据，
// 父进程应仍然看到自己原来的值（说明写时复制成功）。
#define N 256
int shared_value = 0x1234;
int data_array[N];

int
main(void) {
    int i, pid, status;

    cprintf("cowtest: start\n");
    for (i = 0; i < N; i ++) {
        data_array[i] = i;
    }

    pid = fork();
    if (pid == 0) {
        // 子进程写共享页，应触发 COW，复制出私有页面。
        shared_value = 0x5678;
        for (i = 0; i < N; i ++) {
            data_array[i] = i * 2;
        }
        assert(shared_value == 0x5678);
        assert(data_array[100] == 200);
        cprintf("cowtest: child done\n");
        exit(0);
    }

    assert(pid > 0);
    assert(waitpid(pid, &status) == 0 && status == 0);

    // 父进程的数据不应被子进程的修改影响。
    assert(shared_value == 0x1234);
    assert(data_array[100] == 100);
    cprintf("cowtest pass.\n");
    return 0;
}
