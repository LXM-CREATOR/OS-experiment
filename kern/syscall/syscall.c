#include <unistd.h>
#include <proc.h>
#include <syscall.h>
#include <trap.h>
#include <stdio.h>
#include <pmm.h>
#include <assert.h>
#include <console.h>
#include <error.h>
#include <vmm.h>
#include <kmalloc.h>
#include <string.h>

static int sys_exit(uint64_t arg[]);
static int sys_fork(uint64_t arg[]);
static int sys_wait(uint64_t arg[]);
static int sys_exec(uint64_t arg[]);
static int sys_yield(uint64_t arg[]);
static int sys_kill(uint64_t arg[]);
static int sys_getpid(uint64_t arg[]);
static int sys_putc(uint64_t arg[]);
static int sys_pgdir(uint64_t arg[]);

static int (*syscalls[])(uint64_t arg[]) = {
    [SYS_exit]              sys_exit,
    [SYS_fork]              sys_fork,
    [SYS_wait]              sys_wait,
    [SYS_exec]              sys_exec,
    [SYS_yield]             sys_yield,
    [SYS_kill]              sys_kill,
    [SYS_getpid]            sys_getpid,
    [SYS_putc]              sys_putc,
    [SYS_pgdir]             sys_pgdir,
};

#define NUM_SYSCALLS        ((sizeof(syscalls)) / (sizeof(syscalls[0])))

//lab5 function1 2411438
// 系统调用的寄存器约定：a0 = 调用号，a1~a5 = 参数，返回值写回 a0。
// 这些寄存器都保存在当前进程的 trapframe 中。

// sys_exit - 进程退出，不返回。
static int
sys_exit(uint64_t arg[])
{
    do_exit((int)arg[0]);
    return 0;
}

// sys_fork - 复制当前进程。
// 用户态 fork 必须让子进程沿用父进程的用户栈指针。
static int
sys_fork(uint64_t arg[])
{
    (void)arg;
    return do_fork(0, current->tf->gpr.sp, current->tf);
}

// sys_wait - 等待子进程退出。
static int
sys_wait(uint64_t arg[])
{
    int pid = (int)arg[0];
    int *store = (int *)arg[1];

    // 用户传来的写出指针必须位于合法且可写的用户地址空间。
    if (store != NULL &&
        !user_mem_check(current->mm, (uintptr_t)store, sizeof(int), 1))
    {
        return -E_INVAL;
    }
    return do_wait(pid, store);
}

// sys_exec - 用新程序替换当前进程映像。
static int
sys_exec(uint64_t arg[])
{
    const char *name = (const char *)arg[0];
    size_t len = (size_t)arg[1];
    unsigned char *binary = (unsigned char *)arg[2];
    size_t size = (size_t)arg[3];

    if (len == 0 || len > PROC_NAME_LEN || size == 0)
    {
        return -E_INVAL;
    }
    if (!user_mem_check(current->mm, (uintptr_t)name, len, 0) ||
        !user_mem_check(current->mm, (uintptr_t)binary, size, 0))
    {
        return -E_INVAL;
    }

    // 内核会先销毁旧地址空间，因此要先把程序名和 ELF 映像复制到内核内存。
    char *kname = kmalloc(len + 1);
    unsigned char *kbuf = kmalloc(size);
    if (kname == NULL || kbuf == NULL)
    {
        kfree(kname);
        kfree(kbuf);
        return -E_NO_MEM;
    }
    memcpy(kname, name, len);
    kname[len] = '\0';
    memcpy(kbuf, binary, size);

    int ret = do_execve(kname, len, kbuf, size);

    kfree(kname);
    kfree(kbuf);
    return ret;
}

// sys_yield - 主动让出 CPU。
static int
sys_yield(uint64_t arg[])
{
    (void)arg;
    return do_yield();
}

// sys_kill - 终止指定进程。
static int
sys_kill(uint64_t arg[])
{
    return do_kill((int)arg[0]);
}

// sys_getpid - 返回当前进程号。
static int
sys_getpid(uint64_t arg[])
{
    (void)arg;
    return current->pid;
}

// sys_putc - 向控制台输出一个字符。
static int
sys_putc(uint64_t arg[])
{
    cputchar((int)arg[0]);
    return 0;
}

// sys_pgdir - 打印当前进程的页表，用于调试。
static int
sys_pgdir(uint64_t arg[])
{
    (void)arg;
    print_pgdir((pde_t *)KADDR(current->pgdir));
    return 0;
}

// syscall - 系统调用总入口：取出调用号与参数并分发。
void
syscall(void)
{
    struct trapframe *tf = current->tf;
    uintptr_t num = tf->gpr.a0;

    uint64_t args[5] = {
        tf->gpr.a1, tf->gpr.a2, tf->gpr.a3,
        tf->gpr.a4, tf->gpr.a5,
    };

    int ret = -E_INVAL;
    if (num < NUM_SYSCALLS && syscalls[num] != NULL)
    {
        ret = syscalls[num](args);
    }

    // 返回值通过 trapframe 的 a0 带回用户态。
    tf->gpr.a0 = ret;
}
