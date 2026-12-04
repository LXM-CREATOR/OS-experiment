#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>
#include <riscv.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

//lab4 请补充你在lab4中的代码

// alloc_proc - 分配并初始化一个进程控制块。
// 新进程处于 PROC_UNINIT，尚未分配 pid、内核栈和地址空间。
// lab5 功能模块二 2411438
static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL)
    {
        proc->state = PROC_UNINIT; // 待初始化
        proc->pid = -1;           // 尚未分配 pid
        proc->runs = 0;
        proc->kstack = 0;
        proc->need_resched = 0;
        proc->parent = NULL;
        proc->mm = NULL; // 内核线程没有用户地址空间
        memset(&(proc->context), 0, sizeof(struct context));
        proc->tf = NULL;
        proc->pgdir = boot_pgdir_pa;
        proc->flags = 0;
        memset(proc->name, 0, PROC_NAME_LEN + 1);
        proc->exit_code = 0;
        proc->wait_state = 0;
        proc->cptr = proc->yptr = proc->optr = NULL;
        list_init(&(proc->list_link));
        list_init(&(proc->hash_link));
    }
    return proc;
}


// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}






// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}

// kernel_thread - 创建一个内核线程。
// 通过构造一个“内核态”的 trapframe 复用 do_fork：线程第一次被调度时，
// forkrets 会恢复这个 trapframe，从 kernel_thread_entry 开始执行 fn。
// lab5 功能模块二 2411438
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(struct trapframe));
    tf.gpr.s0 = (uintptr_t)fn;  // kernel_thread_entry 从这里取函数地址
    tf.gpr.s1 = (uintptr_t)arg; // 以及参数
    tf.status = read_csr(sstatus);
    tf.status |= SSTATUS_SPP | SSTATUS_SPIE; // sret 后仍在内核态
    tf.status &= ~(uintptr_t)SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;
    return do_fork(clone_flags, 0, &tf);
}


// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

// copy_mm - 复制（或在 CLONE_VM 时共享）当前进程的地址空间。
// 内核线程的 mm 为 NULL，不需要复制。
// lab5 功能模块三 2411438
static int
copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *oldmm = current->mm;

    // 内核线程：不需要用户地址空间。
    if (oldmm == NULL)
    {
        return 0;
    }

    // 线程共享地址空间：只增加引用计数。
    if (clone_flags & CLONE_VM)
    {
        mm_count_inc(oldmm);
        proc->mm = oldmm;
        proc->pgdir = PADDR(oldmm->pgdir);
        return 0;
    }

    // 普通 fork：创建新的 mm 和页表，并逐页复制。
    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return -E_NO_MEM;
    }
    if (setup_pgdir(mm) != 0)
    {
        mm_destroy(mm);
        return -E_NO_MEM;
    }

    int ret;
    lock_mm(oldmm);
    {
        ret = dup_mmap(mm, oldmm);
    }
    unlock_mm(oldmm);

    if (ret != 0)
    {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
        return ret;
    }

    mm_count_inc(mm);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}

// copy_thread - 把父进程的 trapframe 复制到子进程内核栈顶，
// 并设置子进程第一次被调度时的入口（forkret）与栈指针。
// lab5 功能模块三 2411438
static void
copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf)
{
    // 在子进程内核栈的最高处放置 trapframe。
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *(proc->tf) = *tf;

    // 子进程的 fork() 返回值为 0。
    proc->tf->gpr.a0 = 0;
    // esp == 0 表示内核线程，栈使用刚布置好的 trapframe 地址；
    // 否则是用户进程 fork，继续使用父进程的用户栈指针。
    proc->tf->gpr.sp = (esp == 0) ? (uintptr_t)(proc->tf) : esp;

    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)(proc->tf);
}

// do_fork - 创建子进程的总入口。
// 依次完成：PCB -> 内核栈 -> 地址空间 -> 上下文 -> 加入进程树 -> 唤醒。
// lab5 功能模块三 2411438
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    int ret = -E_NO_FREE_PROC;
    struct proc_struct *proc = alloc_proc();
    if (proc == NULL)
    {
        goto fork_out;
    }
    proc->parent = current;

    // 1. 分配内核栈
    ret = setup_kstack(proc);
    if (ret != 0)
    {
        goto bad_fork_cleanup_proc;
    }

    // 2. 复制/共享地址空间
    ret = copy_mm(clone_flags, proc);
    if (ret != 0)
    {
        goto bad_fork_cleanup_kstack;
    }

    // 3. 构造子进程的 trapframe 和切换上下文
    copy_thread(proc, stack, tf);

    // 4. 分配 pid 并接入进程树（临界区）
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        proc->pid = get_pid();
        hash_proc(proc);
        set_links(proc);
    }
    local_intr_restore(intr_flag);

    // 5. 让子进程变为可运行
    wakeup_proc(proc);
    ret = proc->pid;

fork_out:
    return ret;

bad_fork_cleanup_kstack:
    put_kstack(proc);
bad_fork_cleanup_proc:
    kfree(proc);
    goto fork_out;
}

// do_exit - 当前进程退出。
// 自己回收用户地址空间并变成僵尸进程，PCB 和内核栈留给父进程回收。
// lab5 功能模块四 2411438
int do_exit(int error_code)
{
    if (current == idleproc)
    {
        panic("idleproc exit.\n");
    }
    if (current == initproc)
    {
        panic("initproc exit.\n");
    }

    struct mm_struct *mm = current->mm;
    if (mm != NULL)
    {
        // 先切回内核页表，再释放用户地址空间。
        lsatp(boot_pgdir_pa);
        if (mm_count_dec(mm) == 0)
        {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
        current->mm = NULL;
        current->pgdir = boot_pgdir_pa;
    }

    current->state = PROC_ZOMBIE;
    current->exit_code = error_code;

    bool intr_flag;
    local_intr_save(intr_flag);
    {
        // 把孤儿子进程过继给 initproc，保证每个进程都有父进程可回收。
        struct proc_struct *proc;
        while ((proc = current->cptr) != NULL)
        {
            current->cptr = proc->optr;
            proc->parent = initproc;
            proc->yptr = NULL;
            if ((proc->optr = initproc->cptr) != NULL)
            {
                initproc->cptr->yptr = proc;
            }
            initproc->cptr = proc;
        }

        // 唤醒正在等待子进程的父进程。
        if (current->parent->state == PROC_SLEEPING &&
            (current->parent->wait_state & WT_CHILD))
        {
            wakeup_proc(current->parent);
        }
    }
    local_intr_restore(intr_flag);

    // 让出 CPU，再也不会返回。
    schedule();
    panic("do_exit will not return!!\n");
}

// do_wait - 等待一个子进程退出并回收其 PCB 与内核栈。
// pid == 0 表示等待任意子进程，pid > 0 表示等待指定子进程。
// lab5 功能模块四 2411438
int do_wait(int pid, int *code_store)
{
    struct proc_struct *proc;
    bool intr_flag;

    while (1)
    {
        bool has_child = 0;
        struct proc_struct *zombie = NULL;

        if (pid != 0)
        {
            // 等待指定子进程：必须是当前进程的孩子。
            proc = find_proc(pid);
            if (proc == NULL || proc->parent != current)
            {
                return -E_BAD_PROC;
            }
            has_child = 1;
            if (proc->state == PROC_ZOMBIE)
            {
                zombie = proc;
            }
        }
        else
        {
            // 等待任意一个子进程。
            for (proc = current->cptr; proc != NULL; proc = proc->optr)
            {
                has_child = 1;
                if (proc->state == PROC_ZOMBIE)
                {
                    zombie = proc;
                    break;
                }
            }
        }

        if (zombie != NULL)
        {
            current->wait_state = 0;
            if (code_store != NULL)
            {
                *code_store = zombie->exit_code;
            }

            local_intr_save(intr_flag);
            {
                unhash_proc(zombie);
                remove_links(zombie);
            }
            local_intr_restore(intr_flag);

            put_kstack(zombie);
            kfree(zombie);
            return 0;
        }

        if (!has_child)
        {
            return -E_BAD_PROC;
        }

        // 有孩子但都还没退出：睡眠等待，被子进程退出时唤醒。
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();

        // 等待过程中被 kill：返回后由 trap 出口完成真正的退出。
        if (current->flags & PF_EXITING)
        {
            return -E_KILLED;
        }
    }
}

// do_yield - 主动让出 CPU，请求调度器重新调度。
// lab5 功能模块四 2411438
int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

// do_kill - 请求终止指定进程：置 PF_EXITING，必要时唤醒它。
// lab5 功能模块四 2411438
int do_kill(int pid)
{
    struct proc_struct *proc = find_proc(pid);
    if (proc == NULL)
    {
        return -E_INVAL;
    }
    if (proc->flags & PF_EXITING)
    {
        return -E_KILLED;
    }
    proc->flags |= PF_EXITING;
    if (proc->state == PROC_SLEEPING)
    {
        wakeup_proc(proc);
    }
    return 0;
}


#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)


// load_icode - 解析 ELF 映像，建立新的用户地址空间并装入代码/数据/栈。
// lab5 功能模块二 2411438
static int
load_icode(unsigned char *binary, size_t size)
{
    if (binary == NULL || size < sizeof(struct elfhdr))
    {
        return -E_INVAL;
    }

    struct elfhdr *elf = (struct elfhdr *)binary;
    if (elf->e_magic != ELF_MAGIC)
    {
        return -E_INVAL_ELF;
    }
    if (elf->e_phnum == 0 ||
        elf->e_phoff + (size_t)elf->e_phnum * sizeof(struct proghdr) > size)
    {
        return -E_INVAL_ELF;
    }

    // 1. 建立新的 mm 与页表
    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return -E_NO_MEM;
    }
    if (setup_pgdir(mm) != 0)
    {
        mm_destroy(mm);
        return -E_NO_MEM;
    }

    struct proghdr *ph = (struct proghdr *)(binary + elf->e_phoff);
    int ret = 0;

    // 2. 逐个 PT_LOAD 段建立 vma 并装入页面
    for (uint32_t i = 0; i < elf->e_phnum; i++)
    {
        if (ph[i].p_type != ELF_PT_LOAD || ph[i].p_memsz == 0)
        {
            continue;
        }
        if (ph[i].p_filesz > ph[i].p_memsz ||
            (size_t)ph[i].p_offset > size ||
            (size_t)ph[i].p_filesz > size - ph[i].p_offset)
        {
            ret = -E_INVAL_ELF;
            goto bad_icode;
        }

        uintptr_t va = (uintptr_t)ph[i].p_va;
        uintptr_t vend = va + (uintptr_t)ph[i].p_memsz;
        if (vend < va || !USER_ACCESS(va, vend))
        {
            ret = -E_INVAL_ELF;
            goto bad_icode;
        }

        uint32_t flags = 0;
        if (ph[i].p_flags & ELF_PF_R)
        {
            flags |= VM_READ;
        }
        if (ph[i].p_flags & ELF_PF_W)
        {
            flags |= VM_WRITE;
        }
        if (ph[i].p_flags & ELF_PF_X)
        {
            flags |= VM_EXEC;
        }
        if (mm_map(mm, va, ph[i].p_memsz, flags, NULL) != 0)
        {
            ret = -E_NO_MEM;
            goto bad_icode;
        }

        uintptr_t start = ROUNDDOWN(va, PGSIZE);
        uintptr_t end = ROUNDUP(vend, PGSIZE);
        for (uintptr_t addr = start; addr < end; addr += PGSIZE)
        {
            struct Page *page = alloc_page();
            if (page == NULL)
            {
                ret = -E_NO_MEM;
                goto bad_icode;
            }
            // .bss 所在页的尾部必须清零。
            memset(page2kva(page), 0, PGSIZE);

            // 只复制文件真正提供的那一段，其余部分保持为 0。
            uintptr_t fstart = (addr > va) ? addr : va;
            uintptr_t fend = (addr + PGSIZE < va + ph[i].p_filesz)
                                 ? (addr + PGSIZE)
                                 : (va + ph[i].p_filesz);
            if (fstart < fend)
            {
                memcpy((char *)page2kva(page) + (fstart - addr),
                       binary + ph[i].p_offset + (fstart - va),
                       fend - fstart);
            }

            uint32_t perm = PTE_U | PTE_V;
            if (flags & VM_READ)
            {
                perm |= PTE_R;
            }
            if (flags & VM_WRITE)
            {
                // RISC-V 中可写页必须同时可读。
                perm |= PTE_W | PTE_R;
            }
            if (flags & VM_EXEC)
            {
                perm |= PTE_X;
            }
            if ((perm & (PTE_R | PTE_X)) == 0)
            {
                perm |= PTE_R;
            }
            if (page_insert(mm->pgdir, page, addr, perm) != 0)
            {
                free_page(page);
                ret = -E_NO_MEM;
                goto bad_icode;
            }
        }
    }

    // 3. 建立用户栈 vma，并预先映射靠近栈顶的 4 页。
    if (mm_map(mm, USTACKTOP - USTACKSIZE, USTACKSIZE,
               VM_READ | VM_WRITE | VM_STACK, NULL) != 0)
    {
        ret = -E_NO_MEM;
        goto bad_icode;
    }
    for (int i = 1; i <= 4; i++)
    {
        struct Page *page = pgdir_alloc_page(mm->pgdir, USTACKTOP - i * PGSIZE,
                                             PTE_U | PTE_W | PTE_R);
        if (page == NULL)
        {
            ret = -E_NO_MEM;
            goto bad_icode;
        }
        memset(page2kva(page), 0, PGSIZE);
    }

    // 4. 切换到新地址空间
    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    lsatp(current->pgdir);

    // 5. 修改当前 trapframe，使 __trapret 的 sret 返回用户态
    struct trapframe *tf = current->tf;
    memset(tf, 0, sizeof(struct trapframe));
    tf->gpr.sp = USTACKTOP;
    tf->epc = elf->e_entry;
    tf->status = (read_csr(sstatus) & ~SSTATUS_SPP) | SSTATUS_SPIE;
    tf->status &= ~(uintptr_t)SSTATUS_SIE;
    return 0;

bad_icode:
    exit_mmap(mm);
    put_pgdir(mm);
    mm_destroy(mm);
    return ret;
}

// do_execve - 用新程序替换当前进程的地址空间。
// 注意先复制程序名并回收旧 mm，再装入新程序。
// lab5 功能模块二 2411438
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    if (name == NULL || len == 0 || len > PROC_NAME_LEN)
    {
        return -E_INVAL;
    }

    // 程序名可能来自即将被销毁的用户地址空间，先复制到内核栈。
    char local[PROC_NAME_LEN + 1];
    memset(local, 0, sizeof(local));
    memcpy(local, name, len);
    local[len] = '\0';

    struct mm_struct *mm = current->mm;
    if (mm != NULL)
    {
        lsatp(boot_pgdir_pa);
        if (mm_count_dec(mm) == 0)
        {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
        current->mm = NULL;
        current->pgdir = boot_pgdir_pa;
    }

    int ret = load_icode(binary, size);
    if (ret != 0)
    {
        do_exit(ret);
    }
    set_proc_name(current, local);
    return 0;
}

// kernel_execve - 内核态发起 exec。
// do_execve 只完成了地址空间替换，必须再进入 trap 返回路径，
// 由 sret 真正完成从内核态到用户态的切换。
// lab5 功能模块二 2411438
static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret == 0)
    {
        // 此后不再返回本函数，而是通过 __trapret/sret 进入用户态。
        forkrets(current->tf);
    }
    return ret;
}

// user_main - 过渡内核线程：装载并执行用户程序。
// lab5 功能模块二 2411438
static int
user_main(void *arg)
{
    (void)arg;
    int ret;
#ifdef TEST
    ret = KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    ret = KERNEL_EXECVE(exit);
#endif
    cprintf("kernel_execve failed: %d\n", ret);
    panic("user_main execve failed.\n");
}

// init_main - 第一个内核线程：创建 user_main，并等待所有用户进程退出。
// lab5 功能模块二 2411438
static int
init_main(void *arg)
{
    (void)arg;
    int pid;
    if ((pid = kernel_thread(user_main, NULL, 0)) <= 0)
    {
        panic("create user_main failed.\n");
    }

    // 回收所有子进程，直到没有孩子为止。
    while (do_wait(0, NULL) == 0)
    {
        ;
    }

    cprintf("all user-mode processes have quit.\n");
    assert(initproc->cptr == NULL && initproc->yptr == NULL && initproc->optr == NULL);
    assert(nr_process == 2);
    assert(list_next(&proc_list) == &(initproc->list_link));
    assert(list_prev(&proc_list) == &(initproc->list_link));
    cprintf("init check memory pass.\n");

    // initproc 不允许退出，转入睡眠让 idleproc 继续调度。
    while (1)
    {
        current->state = PROC_SLEEPING;
        schedule();
    }
    return 0;
}

// proc_init - 建立第 0 个内核线程 idleproc 和第 1 个内核线程 initproc。
void proc_init(void)
{
    int i;
    list_init(&proc_list);
    for (i = 0; i < HASH_LIST_SIZE; i++)
    {
        list_init(hash_list + i);
    }

    // 0 号进程：idleproc
    idleproc = alloc_proc();
    assert(idleproc != NULL);
    current = idleproc;

    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process++;

    // 1 号进程：initproc，执行 init_main
    int pid = kernel_thread(init_main, "Hello world!!", 0);
    assert(pid == 1);
    initproc = find_proc(1);
    assert(initproc != NULL);
    set_proc_name(initproc, "init");
}

// proc_run - 切换到指定进程运行。
void proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        struct proc_struct *prev = current, *next = proc;
        local_intr_save(intr_flag);
        {
            current = next;
            lsatp(next->pgdir); // 切换到目标进程的页表
            switch_to(&(prev->context), &(next->context));
        }
        local_intr_restore(intr_flag);
    }
}

// cpu_idle - idleproc 的主循环：没有可运行进程时反复调度。
void cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}



