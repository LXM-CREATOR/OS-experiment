# riscv64-ucore Lab5 实验报告：用户程序

> 实验：Lab5 用户程序（系统调用、第一个用户进程、进程复制、进程退出）
>
> 组员：2411438 李熙铭、2411513 杨珺童、2413101 谢沛霖
>
> 代码位置：本仓库 `lab5` 分支根目录；评分日志见 [logs/grade.log](logs/grade.log)，COW 测试日志见 [logs/cowtest.log](logs/cowtest.log)。

---

## 0. 基本信息与代码标注

| 项目 | 内容 |
| --- | --- |
| 实验名称 | Lab5：用户程序 |
| 实验环境 | Windows 11 + WSL2 Ubuntu，riscv64-unknown-elf-gcc 14.2，QEMU 8.x（`qemu-system-riscv64`），GNU Make |
| 参考手册 | <http://oslab.mobisys.top/lab2026/_book/lab5/lab5_2_labs.html> |
| 小组仓库 | <https://github.com/LXM-CREATOR/OS-experiment.git>，分支 `lab5` |
| 评分结果 | `make grade`：**130/130**（13 个用户程序全部通过） |
| 扩展 | Challenge 1：Copy-on-Write（COW）；Challenge 2：用户程序加载时机分析 |

代码中所有原本标注 `lab5` / `YOUR CODE` 的位置都已保留注释，并把 `YOUR CODE` 替换为本人学号 **2411438**。例如：

```c
//lab5 function1 2411438
//lab5 function2 2411438（alloc_proc / kernel_thread / load_icode）
//lab5 功能模块三 2411438（copy_mm / copy_thread / do_fork）
```

> 说明：为了在只有 `gdb-multiarch` 的环境下复现 `make grade`，本地用了一个只做 `set architecture riscv:rv64` 的 gdb 包装器；仓库代码本身不依赖该包装器。

---

## 1. 实验目的与环境

### 1.1 实验目的

lab4 结束时系统里只有内核线程，所有代码都运行在 S 态。lab5 要完成从“内核线程”到“用户进程”的跨越：

1. 建立用户态与内核态之间的双向通道：用户程序通过 `ecall` 进入内核，内核通过 `sret` 返回用户态；
2. 实现一组最小但完整的系统调用：`exit`、`fork`、`wait`、`exec`、`yield`、`kill`、`getpid`、`putc`、`pgdir`；
3. 创建并加载第一个用户进程，理解 ELF 解析、地址空间切换、用户栈建立和 trapframe 构造；
4. 实现 `fork` 的地址空间复制，理解进程树、引用计数与页表复制；
5. 实现进程退出、让出、终止与父进程回收，闭合进程生命周期；
6. 通过 `make grade` 的 13 个用户程序验证实现正确性；
7. 完成 COW 扩展，并分析用户程序的加载时机。

### 1.2 实验环境与复现命令

```bash
# 编译
make

# 默认运行 exit 用户程序（无 DEBUG_GRADE）
make qemu

# 构建并运行指定用户程序（例如 hello）
make build-hello
make qemu

# 自动评分（需要 riscv64-unknown-elf-gdb）
make grade
```

本机 WSL 的 `make grade` 结果：

```text
Total Score: 130/130
```

完整日志见 [logs/grade.log](logs/grade.log)。

---

## 2. 本章整体逻辑线（报告要求 2）

### 2.1 四条主线

lab5 可以理解成四条互相咬合的链路：

1. **用户态 → 内核态：系统调用链**
   `user/libs/syscall.c` 把调用号和参数放进 `a0~a5` → `ecall` → `__alltraps` 保存 trapframe → `trap()` → `exception_handler()` 识别 `CAUSE_USER_ECALL` → `epc += 4` → `syscall()` 分发 → `sys_*()` → `do_*()`。

2. **内核态 → 用户态：第一次进入用户态**
   `proc_init()` 建立 `idleproc`、`initproc` → `init_main` 创建 `user_main` 内核线程 → `user_main` 调 `kernel_execve` → `do_execve` → `load_icode` 解析 ELF、建新 mm、装页、建栈、改写 `current->tf` → `forkrets(current->tf)` → `__trapret` → `sret` 进入 U 态。

3. **父进程 → 子进程：fork 链**
   `sys_fork` → `do_fork` → `alloc_proc` / `setup_kstack` / `copy_mm` / `copy_thread` → `dup_mmap` → `copy_range` 或 `cow_copy_range` → 子进程进入进程树并被 `wakeup_proc`。

4. **子进程 → 父进程：退出与回收链**
   用户 `exit()` → `sys_exit` → `do_exit`：释放用户 mm、置 `PROC_ZOMBIE`、把孤儿过继给 `initproc`、唤醒父进程 → `schedule()`；父进程 `do_wait` 找到僵尸子进程，`unhash_proc` + `remove_links` + `put_kstack` + `kfree` 完成最终回收。

### 2.2 从开机到用户程序的时间线

```text
kern_entry
  └─ pmm_init()                 lab2：页分配器、pages[]、boot_pgdir
      └─ vmm_init()             mm/vma 检查
          └─ proc_init()        idleproc(pid=0)、initproc(pid=1)
              └─ cpu_idle() → schedule() → proc_run(initproc)
                  └─ init_main()
                      ├─ kernel_thread(user_main)
                      │   └─ user_main()
                      │       └─ kernel_execve("exit" / TEST)
                      │           └─ do_execve → load_icode
                      │               └─ forkrets(current->tf) → sret → U 态
                      └─ do_wait(0, NULL) 循环回收子进程
```

### 2.3 关键数据结构关系

```text
proc_struct
 ├─ mm ─────────────► mm_struct ──► mmap_list ──► vma_struct（按 vm_start 排序）
 │                        └─ pgdir（内核虚拟地址）
 ├─ pgdir（物理地址，写入 satp）
 ├─ tf ─────────────► 位于 kstack + KSTACKSIZE - sizeof(trapframe)
 ├─ context ────────► switch_to 保存的 ra/sp/s0~s11
 └─ parent/cptr/yptr/optr：进程树
```

`trapframe` 是用户态与内核态之间唯一可靠的寄存器快照：系统调用读参数、写返回值、`load_icode` 改返回现场，都通过它完成。

---

## 3. 各功能模块的实现与理解（报告要求 3）

### 3.1 依赖回填：lab2 / lab3 / lab4

lab5 的骨架里同时抽掉了 lab2~lab4 的实现，因此先把底层补齐。

#### 3.1.1 物理页分配器（`kern/mm/default_pmm.c`）

采用**首次适应（First Fit）**：

- `default_init_memmap`：把 `[base, base+n)` 标记为空闲块，清 `PG_reserved`，置 `PG_property`，按物理地址升序插入 `free_list`；
- `default_alloc_pages`：从链表头找第一个 `property >= n` 的块；若块更大，把剩余部分拆成新块插回原位置；
- `default_free_pages`：释放后先与物理地址相邻的前驱块合并，再与后继块合并，减少外部碎片；
- `default_check`：通过 `alloc_page/free_page` 的地址、引用计数和合并断言验证实现。

关键点：`free_list` 必须按地址有序，否则相邻块合并不成立；`property` 只对空闲块首地址有意义。

#### 3.1.2 物理内存初始化与页表（`kern/mm/pmm.c`）

- `page_init`：从 DTB 取物理内存范围；`pages[]` 放在内核镜像 `end` 之后；先把所有页标为 `PG_reserved`，再把描述符数组之后的区域交给 `init_memmap`；
- `get_pte`：Sv39 两级页表（`pgdir[PDX1] → pd0[PDX0] → pt[PTX]`），按需分配页表页；
- `page_insert`：同一页重复映射只更新权限，不同页先 `page_remove` 再 `ref++`；
- `page_remove`：清 PTE、`ref--`，引用为 0 时释放物理页，并 `sfence.vma`；
- `copy_range`：按页复制父进程内容到子进程；
- `print_pgdir`：打印一级页表项，供 `sys_pgdir` 调试。

#### 3.1.3 trap 入口与返回（`kern/trap/trapentry.S`）

`SAVE_ALL` 负责“用户栈 ↔ 内核栈”的交换：

- 从用户态陷入时，`sscratch` 保存内核栈顶，`sp` 是用户栈；交换后在内核栈上建立 36 个寄存器的 trapframe；
- 从内核态陷入时 `sscratch == 0`，交换后要取回原 `sp`，避免把内核栈弄丢；
- `RESTORE_ALL` 先读 `sstatus.SPP`：若返回用户态，把 `sp + 36*8`（本次 trapframe 之上的内核栈顶）写回 `sscratch`，保证下一次陷入还能找到内核栈；最后才恢复 `sp`，然后 `sret`。

这是 lab3 `RESTORE_ALL` 只支持“纯内核”版本的关键修改点，也是 lab5 用户态能反复进出内核的基础。

#### 3.1.4 调度与上下文切换（`kern/schedule/sched.c`、`kern/process/switch.S`）

- `schedule`：从当前进程的下一个位置沿 `proc_list` 扫描，找第一个 `PROC_RUNNABLE`；找不到就切回 `idleproc`；`next->runs++` 后 `proc_run`；
- `switch_to`：保存 `ra/sp/s0~s11` 到 `from->context`，从 `to->context` 恢复；首次运行的新进程 `ra = forkret`，于是“返回”到 `forkret`，再由 `forkrets` 恢复 trapframe。

### 3.2 功能模块一：系统调用

涉及函数：

```text
kern/trap/trap.c          exception_handler()
kern/syscall/syscall.c    syscall()、sys_exit/fork/wait/exec/yield/kill/getpid/putc/pgdir
kern/trap/trapentry.S     SAVE_ALL / RESTORE_ALL / __alltraps / __trapret
```

#### 3.2.1 处理流程

1. 用户库把调用号放入 `a0`、参数放入 `a1~a5`，执行 `ecall`；
2. `__alltraps` 保存现场，`trap()` 调用 `exception_handler`；
3. `CAUSE_USER_ECALL` 分支先 `tf->epc += 4`，再调 `syscall()`；
4. `syscall()` 从 `current->tf` 读 `a0` 作为编号，取 `a1~a5` 作为参数；
5. 编号在 `[0, NUM_SYSCALLS)` 且表项非空才分发，否则返回 `-E_INVAL`；
6. `sys_*` 调 `do_*`，结果写回 `tf->gpr.a0`；
7. `__trapret` 恢复现场并 `sret`，用户程序从 `ecall` 下一条指令继续。

#### 3.2.2 各系统调用的语义

| 调用 | 实现要点 |
| --- | --- |
| `sys_exit` | 直接 `do_exit(arg[0])`，不返回 |
| `sys_fork` | `do_fork(0, current->tf->gpr.sp, current->tf)`；必须传用户 `sp`，否则子进程会走内核线程路径 |
| `sys_wait` | 先 `user_mem_check(mm, store, sizeof(int), 1)` 校验写出指针，再 `do_wait` |
| `sys_exec` | 校验 `name`/`binary` 用户指针；把名字和 ELF 复制到内核内存后再 `do_execve`（旧 mm 会被销毁） |
| `sys_yield` | `do_yield()`：置 `need_resched` |
| `sys_kill` | `do_kill(pid)`：置 `PF_EXITING`，睡眠目标则唤醒 |
| `sys_getpid` | 返回 `current->pid` |
| `sys_putc` | `cputchar` |
| `sys_pgdir` | `print_pgdir(KADDR(current->pgdir))` |

#### 3.2.3 安全与边界

- 系统调用号越界、表项为空一律 `-E_INVAL`，不能把任意编号当有效请求；
- 所有来自用户态的指针都必须经过 `user_mem_check`，并且区分“读”与“写”；
- `sys_wait` 的 `code_store` 必须是可写用户地址；`badarg` 用 `0xC0000000` 验证会被拒绝；
- `sys_exec` 不能直接信任用户指针，因为 `do_execve` 会先销毁当前 mm。

### 3.3 功能模块二：创建并加载第一个用户进程

涉及函数：

```text
proc.c: alloc_proc、kernel_thread、init_main、user_main、
        kernel_execve、do_execve、load_icode、proc_init、do_wait
```

#### 3.3.1 启动链

```text
proc_init
 ├─ alloc_proc() → idleproc（pid=0，kstack=bootstack，need_resched=1）
 └─ kernel_thread(init_main) → initproc（pid=1）
      └─ init_main
          ├─ kernel_thread(user_main) → pid=2 的内核线程
          └─ while (do_wait(0, NULL) == 0) 回收
                └─ user_main
                    ├─ KERNEL_EXECVE2(TEST, ...) 或 KERNEL_EXECVE(exit)
                    └─ kernel_execve → do_execve → load_icode
```

#### 3.3.2 `kernel_thread`

构造一个“内核态返回”的 trapframe：

```c
tf.gpr.s0 = (uintptr_t)fn;      // kernel_thread_entry 取函数地址
tf.gpr.s1 = (uintptr_t)arg;     // 以及参数
tf.status = read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE;
tf.status &= ~SSTATUS_SIE;
tf.epc = (uintptr_t)kernel_thread_entry;
return do_fork(clone_flags, 0, &tf);
```

子进程第一次被调度时，`forkret → forkrets → __trapret → sret`，由于 `SPP=1`，返回到 S 态执行 `kernel_thread_entry`，后者 `jalr s0` 调用 `fn`，函数返回后 `do_exit`。

#### 3.3.3 `load_icode` 的关键步骤

1. 校验 ELF 魔数、`e_phnum`、`e_phoff` 和文件长度；
2. `mm_create` + `setup_pgdir` 建立新地址空间；
3. 遍历 `PT_LOAD` 段：校验 `p_filesz <= p_memsz`、范围在 `USER_ACCESS` 内；`mm_map` 建立 VMA；按页 `alloc_page`，整页清零后只复制文件真正提供的部分（`.bss` 尾部保持 0）；按 ELF 段权限设置 `PTE_R/W/X/U`；
4. 建立用户栈 VMA：`[USTACKTOP - USTACKSIZE, USTACKTOP)`，带 `VM_STACK`，先映射栈顶 4 页；
5. `mm_count_inc`、`current->mm`、`current->pgdir`、`lsatp`；
6. 改写 `current->tf`：`sp = USTACKTOP`、`epc = e_entry`、清 `SPP`、置 `SPIE`、清 `SIE`，由 `sret` 完成特权级切换。

#### 3.3.4 为什么 `kernel_execve` 必须 `forkrets`

`do_execve` 只完成了“地址空间替换 + trapframe 改写”，函数仍在内核态。如果直接 `return`，CPU 会继续在 S 态执行 `user_main` 的下一条指令。`kernel_execve` 在成功后调用 `forkrets(current->tf)`，把栈切到 trapframe 并走 `__trapret → sret`，才真正进入 U 态。

#### 3.3.5 `do_wait` 的语义

- `pid == 0`：等待任意子进程；
- `pid > 0`：只等待该子进程；若不是自己的孩子或不存在，返回 `-E_BAD_PROC`；
- `pid < 0`：非法，返回 `-E_BAD_PROC`（`badarg` 与注入测试都检查这一点）；
- 找到僵尸子进程：写 `exit_code`、`unhash_proc`、`remove_links`、`put_kstack`、`kfree`；
- 有孩子但都没退出：`state = PROC_SLEEPING`、`wait_state = WT_CHILD`、`schedule()`；被 kill 唤醒后返回 `-E_KILLED`。

### 3.4 功能模块三：复制用户进程

涉及函数：

```text
proc.c: do_fork、copy_mm、copy_thread
vmm.c:  dup_mmap
pmm.c:  copy_range / cow_copy_range
```

#### 3.4.1 `do_fork` 的五步

1. `alloc_proc`，设置 `parent = current`；
2. `setup_kstack`：`alloc_pages(KSTACKPAGE)`；
3. `copy_mm`：普通 fork 复制地址空间，`CLONE_VM` 只增加 `mm_count`；
4. `copy_thread`：在子进程内核栈顶复制 trapframe，`a0 = 0`（子进程 fork 返回 0），`esp == 0` 时用 trapframe 地址作为内核线程栈，否则沿用父进程用户 `sp`；`context.ra = forkret`，`context.sp = tf`；
5. 临界区内 `get_pid`、`hash_proc`、`set_links`，最后 `wakeup_proc`。

#### 3.4.2 `copy_mm` 与 `dup_mmap`

- 父进程 `mm == NULL`：内核线程，直接返回；
- `CLONE_VM`：共享 mm，`mm_count_inc`；
- 普通 fork：`mm_create` + `setup_pgdir`，加锁后 `dup_mmap`；
- `dup_mmap`：按 vma 粒度创建新 vma，保持 `vm_start/vm_end/vm_flags` 一致，再调用 `copy_range`（本实验最终使用 COW 版本）复制页；
- 失败路径：`exit_mmap`、`put_pgdir`、`mm_destroy`，避免泄漏。

#### 3.4.3 `copy_range`

按页扫描父进程页表：无页表就跳过整个 2MB；有映射则给子进程分配新页、`memcpy` 整页、按原 PTE 的用户权限 `page_insert`。这是最直观的“深拷贝”实现。

### 3.5 功能模块四：退出、让出与终止

#### 3.5.1 `do_exit`

1. 禁止 `idleproc` / `initproc` 退出；
2. 若 `current->mm != NULL`：先 `lsatp(boot_pgdir_pa)` 切回内核页表，`mm_count_dec`，引用为 0 时 `exit_mmap + put_pgdir + mm_destroy`，然后 `current->mm = NULL`；
3. `state = PROC_ZOMBIE`，记录 `exit_code`；
4. 临界区内把 `current->cptr` 的所有孤儿过继给 `initproc`，维护 `cptr/optr/yptr`；
5. 若父进程睡眠且 `wait_state & WT_CHILD`，`wakeup_proc(parent)`；
6. `schedule()`，不再返回。

关键点：当前进程的内核栈和 `proc_struct` 还在使用，不能在这里释放；它们由父进程 `do_wait` 回收。

#### 3.5.2 `do_yield` 与 `do_kill`

- `do_yield`：`current->need_resched = 1`，返回 0；真正的切换在 trap 出口的 `schedule()`；
- `do_kill`：`find_proc(pid)` 找不到返回 `-E_INVAL`（测试要求 `do_kill(-1) == -E_INVAL`）；已 `PF_EXITING` 返回 `-E_KILLED`；否则置位，睡眠进程 `wakeup_proc`。

#### 3.5.3 生命周期闭环

```text
RUNNABLE --schedule/proc_run--> RUNNING
RUNNING  --do_exit------------> ZOMBIE --do_wait--> 释放 PCB/内核栈
RUNNING  --do_wait(no child)---> SLEEPING --child exit--> RUNNABLE
RUNNING  --do_kill-------------> PF_EXITING --trap 出口--> do_exit
```

---

## 4. Challenge 1：Copy-on-Write（COW）

### 4.1 设计思路

普通 `fork` 会把父进程所有用户页复制一遍；COW 改为：

- 父子进程共享同一物理页，引用计数加一；
- 对**可写页**，父子两侧的 PTE 都清 `PTE_W`，并置软件位 `PTE_COW`；
- 只读页（如代码段）直接共享，不置 COW；
- 任一方写 COW 页触发 store page fault，由 `do_pgfault` 判断：
  - 引用计数为 1：说明只剩自己，清 COW、恢复 `PTE_W` 即可；
  - 引用计数大于 1：分配新页、复制内容，`page_insert` 替换自己的映射，旧页引用计数减一。

### 4.2 页状态机

| 状态 | PTE 特征 | 含义 |
| --- | --- | --- |
| `Private` | `W=1, COW=0, ref=1` | 私有可写页 |
| `Shared-COW` | `W=0, COW=1, ref>=2` | 多进程共享的写时复制页 |
| `Shared-RO` | `W=0, COW=0, ref>=1` | 只读共享页（代码/常量） |
| `Free` | 无映射，ref=0 | 空闲物理页 |

状态转换：

```text
fork:
  Private      --fork--> Shared-COW（父、子都清 W 置 COW，ref++）
  Shared-COW   --fork--> Shared-COW（保留 COW 位，ref++）
  Shared-RO    --fork--> Shared-RO （ref++）

write fault on Shared-COW:
  ref > 1  --do_pgfault--> 新页 Private（写者），旧页 ref-- 仍为 Shared-COW
  ref == 1 --do_pgfault--> Private（清 COW，置 W，无需复制）

exit / exec:
  任意状态 --unmap--> ref--；ref==0 --> Free
```

### 4.3 关键实现

`cow_copy_range`（`kern/mm/pmm.c`）：

```c
uint32_t perm = (*ptep & (PTE_R | PTE_X | PTE_U | PTE_V | PTE_COW));
if (*ptep & PTE_W) {
    perm = (perm & ~PTE_W) | PTE_COW | PTE_R;
    *ptep = pte_create(page2ppn(page), perm);   // 父进程也要改
    tlb_invalidate(from, start);
}
page_insert(to, page, start, perm);             // 子进程共享，ref++
```

`do_pgfault`（`kern/mm/vmm.c`）的 COW 分支：

```c
if ((*ptep & PTE_COW) && (error_code & 0x1)) {
    struct Page *page = pte2page(*ptep);
    uint32_t perm = (*ptep & (PTE_R | PTE_X | PTE_U)) | PTE_V | PTE_W;
    if (page_ref(page) == 1) {
        *ptep = pte_create(page2ppn(page), perm);
        tlb_invalidate(mm->pgdir, addr);
        return 0;
    }
    struct Page *npage = alloc_page();
    memcpy(page2kva(npage), page2kva(page), PGSIZE);
    page_insert(mm->pgdir, npage, ROUNDDOWN(addr, PGSIZE), perm);
    return 0;
}
```

注意点：

1. **父子两侧都要清 `PTE_W`**。只清子进程而保留父进程可写，父进程会直接写共享页，子进程能看到父进程的修改，COW 语义就被破坏。
2. **再次 fork 要保留 `PTE_COW`**。一个已经 COW 的页再次被 fork 时，如果丢掉 COW 位，新子进程会得到只读页，写时无法识别为 COW，只能被杀死。
3. **引用计数与 `page_insert` 的顺序**：`page_insert` 内部会先 `page_remove` 旧映射再 `ref_inc` 新页，因此复制页后旧共享页的引用计数会正确减一。
4. **`ref == 1` 的快路径**：这是 COW 的优化，也避免无意义复制。

### 4.4 Dirty COW 讨论

Linux 的 Dirty COW（CVE-2016-5195）利用的是：`get_user_pages(FOLL_WRITE)` 拿到只读私有映射的页后，另一个线程用 `madvise(MADV_DONTNEED)` 丢弃该页，导致后续写操作绕过 COW 检查，直接写入只读文件页。根因是“检查 COW 状态”和“真正写入”之间存在竞态窗口，且写路径没有重新确认 COW。

在 ucore-lab5 中不存在该窗口：

- 单 hart，`do_pgfault` 不会睡眠或主动调度，处理过程对用户线程是原子的；
- 没有 `mmap/madvise`、没有多线程共享同一 mm 的写场景（`CLONE_VM` 只用于内核线程）；
- 每次写缺页都重新读 PTE 并检查 `PTE_COW`，复制和 `page_insert` 在同一临界路径内完成。

如果将来支持多核或 `mmap`，需要：用 `mm_lock` 保护 `dup_mmap/do_pgfault`、把“判断 COW + 分配 + 替换 PTE”做成原子步骤、必要时对 `Page.ref` 使用原子操作，避免两个 CPU 同时对同一 COW 页做复制或重复减引用。

### 4.5 COW 测试

新增 `user/cowtest.c`：父进程初始化全局数组，fork 后子进程修改全局变量和数组，父进程 `waitpid` 后检查自己的数据未被改变。

```text
cowtest: start
cowtest: child done
cowtest pass.
all user-mode processes have quit.
```

完整日志：[logs/cowtest.log](logs/cowtest.log)。COW 打开后，`make grade` 仍为 **130/130**，说明普通 fork 路径（`forktest` 的 32 次 fork、`exit`、`spin`、`badarg`）未被破坏。

---

## 5. Challenge 2：用户程序何时被预先加载到内存？

### 5.1 本实验的加载时机

本实验的用户程序**在编译/链接阶段**就被放进了内核镜像：

1. `Makefile` 先用 `tools/user.ld` 把每个 `user/*.c` 链接成 `obj/__user_<name>.out`（ELF，入口 `_start`，代码起始 `0x800020`）；
2. 链接内核时执行：

   ```make
   $(LD) ... -o kernel $(KOBJS) --format=binary $(USER_BINS) --format=default
   ```

   `--format=binary` 把每个用户 ELF 原样嵌入内核映像，并生成
   `_binary_obj___user_<name>_out_start` / `_size` 符号；
3. 内核启动后，`user_main` 通过 `KERNEL_EXECVE` 宏直接引用这些符号，`kernel_execve → do_execve → load_icode` 解析的“文件”就是内核镜像里的这段内存。

因此：**用户程序在内核启动前就已经随内核镜像一起被加载到物理内存**；`load_icode` 不是“从磁盘读”，而是“从内核镜像中的只读数据复制到新用户地址空间”。

### 5.2 与常用操作系统的区别

| 维度 | 本实验 | 常用 OS |
| --- | --- | --- |
| 程序来源 | 内核镜像内嵌的 ELF | 磁盘文件系统（如 ext4） |
| 加载触发 | 内核线程主动 `execve` | 用户 shell `execve` 系统调用 |
| 读取方式 | 直接内存复制 | VFS → 页缓存 → 块设备 I/O |
| 是否按需 | 一次性复制所有 `PT_LOAD` 段 | 通常按需分页，仅缺页时读入 |
| 共享库 | 无 | 动态链接器 + 共享库 |
| 地址随机化 | 无，固定链接地址 | ASLR |

### 5.3 为什么这样设计

- lab5 的重点是进程管理、系统调用和特权级切换，不是文件系统；lab8 才引入 SFS 和真正的 `execve`；
- 内嵌二进制可以让测试完全可复现：`make build-<prog>` 只改 `TEST` 宏，不依赖磁盘镜像；
- 简化 `load_icode` 的输入：`binary` 是内核可直接访问的指针，不需要处理块设备、页缓存和 I/O 等待；
- 代价是内核镜像变大、程序集合固定、不能运行任意可执行文件——这些正是后续 lab8 要解决的问题。

---

## 6. 每个练习的 spec 与 prompt（报告要求 4）

按照 lab0.5 的标准提示词结构，每个模块都按“目标 → 上下文 → 涉及文件/函数 → 接口契约 → 约束 → 验收标准”来写。下面给出实际使用的 spec 与 prompt 摘要。

### 6.1 功能模块一：系统调用

**Spec（形式化要求）**

```text
S1. 用户态通过 ecall 进入内核，a0=调用号，a1~a5=参数，返回值写回 a0。
S2. exception_handler 只处理 CAUSE_USER_ECALL 的系统调用转发，
    进入 syscall 前必须把 sepc 前移 4 字节。
S3. syscall 的编号必须在 [0, NR_SYSCALLS) 内且表项非空，否则返回 -E_INVAL。
S4. 实现 exit/fork/wait/exec/yield/kill/getpid/putc/pgdir 九个系统调用。
S5. 所有用户指针参数必须用 user_mem_check 校验读/写权限。
S6. 返回值必须写回 current->tf->gpr.a0。
```

**Prompt**

```text
你是 ucore-lab5 的内核开发者。请在 riscv64-ucore 中实现系统调用链路。
上下文：用户库在 user/libs/syscall.c 中把调用号放入 a0、参数放入 a1~a5，
执行 ecall；trap 入口在 kern/trap/trapentry.S，异常分发在 kern/trap/trap.c。
任务：
1. 在 exception_handler 中识别 CAUSE_USER_ECALL，tf->epc += 4 后调用 syscall()；
2. 在 syscall.c 中实现 syscall() 分发和 9 个 sys_* 函数；
3. sys_wait 的 code_store、sys_exec 的 name/binary 必须用 user_mem_check 校验；
4. sys_fork 必须传 current->tf->gpr.sp，不能传 0；
5. sys_exec 要先把用户态 name/binary 复制到内核内存，再销毁旧 mm。
约束：不要修改用户库的寄存器约定；不要信任任何用户指针；编号越界返回 -E_INVAL。
验收：make grade 的 Process Create / Syscall / Process Control 注入测试 PASS；
badarg 的非法 waitpid 返回非 0；9 个系统调用在 13 个用户程序中工作正常。
```

### 6.2 功能模块二：第一个用户进程

**Spec**

```text
S1. alloc_proc 初始化 proc_struct 所有字段，state=PROC_UNINIT，pid=-1。
S2. kernel_thread 构造 SPP=1 的 trapframe，epc=kernel_thread_entry，
    s0=fn，s1=arg，通过 do_fork 创建内核线程。
S3. proc_init 建立 idleproc(pid=0) 和 initproc(pid=1)，后者执行 init_main。
S4. init_main 创建 user_main，并循环 do_wait(0,NULL) 回收所有用户进程。
S5. user_main 通过 KERNEL_EXECVE(exit) 或 KERNEL_EXECVE2(TEST,...) 装载程序。
S6. kernel_execve 在 do_execve 成功后必须 forkrets(current->tf)，不能普通返回。
S7. load_icode 解析 ELF、建立 mm/vma、复制 PT_LOAD 段、清零 bss、
    建立用户栈、设置 trapframe 的 sp/epc/sstatus。
```

**Prompt**

```text
请为 riscv64-ucore 实现“第一个用户进程”的启动链。
需要修改 kern/process/proc.c 中的 alloc_proc、kernel_thread、init_main、
user_main、kernel_execve、do_execve、load_icode、do_wait、proc_init。
要求：
- idleproc 的 kstack=bootstack、pid=0、state=PROC_RUNNABLE；
- initproc 的 pid=1，parent=idleproc，context.ra/sp 非 0；
- load_icode 必须校验 ELF 的 e_phoff/e_phnum/filesz/memsz 边界；
- 用户栈范围为 [USTACKTOP-USTACKSIZE, USTACKTOP)，至少预映射 4 页；
- trapframe 的 sstatus 清 SPP、置 SPIE、清 SIE，使 sret 进入 U 态；
- do_wait 的 pid==0 表示任意子进程，pid>0 表示指定子进程，pid<0 返回 -E_BAD_PROC。
禁止：kernel_execve 直接 return；load_icode 不切换页表；用户栈不设 guard page。
验收：hello 输出 Hello world!! / I am process 2. / hello pass.；
badsegment/divzero/softint 能正常退出；注入测试 Process Create PASS。
```

### 6.3 功能模块三：复制用户进程

**Spec**

```text
S1. do_fork 完成 PCB、内核栈、地址空间、trapframe、进程树五步。
S2. copy_mm：mm==NULL 直接返回；CLONE_VM 只增加 mm_count；
    普通 fork 新建 mm 并 dup_mmap。
S3. copy_thread：子进程 tf 在 kstack 顶；a0=0；esp==0 用 tf 地址，否则用 esp；
    context.ra=forkret，context.sp=tf。
S4. dup_mmap：按 vma 复制区间和权限，逐页复制或 COW。
S5. copy_range：按页复制，保持原 PTE 的用户权限。
S6. fork 失败路径必须回收 kstack/mm/PCB。
```

**Prompt**

```text
请实现 riscv64-ucore 的 fork 链：do_fork、copy_mm、copy_thread、dup_mmap、copy_range。
要求：
1. 子进程 fork() 返回 0，父进程返回子进程 pid；
2. 子进程 trapframe 必须复制父进程现场，但 a0 清零；
3. 普通 fork 复制地址空间，CLONE_VM 共享 mm；
4. 页复制时保留 PTE_U/R/W/X 权限语义；
5. 任何失败路径都要 put_kstack/kfree/mm_destroy，避免内存泄漏；
6. 如果实现 COW，父子两侧都要清 PTE_W 并置 PTE_COW，再次 fork 保留 COW 位。
验收：forktest 的 32 个子进程全部创建并回收；exit 的 waitpid 返回正确退出码；
spin 的 kill+wait 正常；注入测试不破坏进程树。
```

### 6.4 功能模块四：退出、让出、终止

**Spec**

```text
S1. do_exit 禁止 idleproc/initproc 退出；释放用户 mm；置 ZOMBIE 并记录 exit_code。
S2. do_exit 把孤儿子进程过继给 initproc；唤醒 wait_state & WT_CHILD 的父进程。
S3. do_exit 最后 schedule()，不返回。
S4. do_yield 置 need_resched 并返回 0。
S5. do_kill 找不到进程返回 -E_INVAL；已退出返回 -E_KILLED；否则置 PF_EXITING，
    睡眠进程要 wakeup_proc。
```

**Prompt**

```text
请实现进程生命周期的收尾：do_exit、do_yield、do_kill、do_wait。
要求：
- do_exit 先 lsatp(boot_pgdir_pa) 再释放旧 mm，避免释放正在使用的页表；
- 孤儿必须过继给 initproc，保证每个进程都有父进程可 wait；
- do_yield 只置标志，不直接 schedule；
- do_kill(-1) 必须返回 -E_INVAL；
- do_wait 回收僵尸后要 unhash_proc + remove_links + put_kstack + kfree；
- 被 kill 的睡眠父进程要能被唤醒并在 trap 出口退出。
验收：exit 的 waitpid ok；spin 的 kill returns 0 / wait returns 0；
注入测试 Process Control PASS。
```

### 6.5 Challenge 1：COW

**Spec**

```text
S1. fork 时父子共享可写页，双方清 W、置 COW，ref++。
S2. 写 COW 页触发 page fault；ref>1 复制，ref==1 恢复 W。
S3. 只读页直接共享，不置 COW。
S4. 再次 fork 保留 COW 位。
S5. COW 不能破坏 exit/exec 的页回收和引用计数。
```

**Prompt**

```text
请在 riscv64-ucore 中实现 COW fork，修改 copy_range/dup_mmap/do_pgfault，
新增 PTE_COW 软件位和 cowtest 用户程序。
约束：父子 PTE 必须同时写保护；page_insert 负责引用计数；
do_pgfault 只在 store fault 且 PTE_COW 时复制；ref==1 走快路径。
验收：cowtest 子进程修改数据后父进程数据不变；make grade 仍 130/130。
```

---

## 7. AI 生成代码过程中出现的 bug 与解决（报告要求 5）

| # | 现象 | 根因 | 修复 |
| --- | --- | --- | --- |
| 1 | `kmalloc.c` 编译报错：`kva2page` 参数 `long unsigned int` 不能转 `void *` | GCC 14 把 `-Wint-conversion` 当错误；`__slob_free_pages` 的参数是 `unsigned long` | `free_pages(kva2page((void *)kva), ...)` |
| 2 | `print_pgdir` 与 `pmm.h` 声明冲突 | 头文件声明 `void print_pgdir(void)`，实现用了 `pde_t *` | 统一为 `void print_pgdir(pde_t *pgdir)`，`sys_pgdir` 传 `KADDR(current->pgdir)` |
| 3 | `make grade` 每项卡 90 秒、`no $qemu_out`，总分为 0 | ① `TOUCH_FILES` 用 `foreach` 生成 `touch -c a touch -c b`，第二个 `-c` 被当成文件名；② 只 touch `proc.c`，`trap.c` 复用未定义 `DEBUG_GRADE` 的旧 `.o`，100 tick 时不 panic，QEMU 不退出 | ① 改为 `touch $(TOUCH_FILES)`；② 把 `kern/trap/trap.c` 加入 `TOUCH_FILES`，保证每次 `build-<prog>` 重编 |
| 4 | `divzero` 输出 `value is 0.`，评分缺 `value is -1.` | GCC -O2 把 `1/zero`（除零 UB）折叠为 0，未生成 `div` 指令 | 用 `__attribute__((noinline, noipa))` + 空 `asm volatile` 屏障强制运行时 `div`；RISC-V 除零返回 -1 |
| 5 | 用户态返回后下一次 trap 栈错乱 | `RESTORE_ALL` 未在返回用户态时把内核栈顶写回 `sscratch` | `SPP==0` 时 `sscratch = sp + 36*8`，再恢复 `sstatus/sepc` 和通用寄存器，最后恢复 `sp` |
| 6 | `badarg` 的 `waitpid(-1, NULL)` 意外成功 | `do_wait` 把 `pid <= 0` 都当成“任意子进程” | 改为 `pid == 0` 任意、`pid > 0` 指定、`pid < 0` 返回 `-E_BAD_PROC` |
| 7 | COW 第二次 fork 后子进程写页被杀死 | 再次 fork 时丢掉 `PTE_COW`，只读页无法识别为 COW | `cow_copy_range` 用 `*ptep & (PTE_R|PTE_X|PTE_U|PTE_V|PTE_COW)` 保留 COW 位 |
| 8 | `sys_exec` 可能读到已销毁的用户地址空间 | `do_execve` 先销毁旧 mm，再让 `load_icode` 读 `binary` | `sys_exec` 先把 `name`/`binary` 复制到 `kmalloc` 缓冲区，再调用 `do_execve` |

其中第 3 条是最耗时的问题：从表面看是“QEMU 没输出”，实际是构建系统复用了旧目标文件，`DEBUG_GRADE` 没有生效，内核在 100 tick 时只打印 `100 ticks` 而不 panic；grade.sh 的 `ulimit -t 90` 等到 90 秒才杀掉 QEMU。通过 `strings obj/kern/trap/trap.o` 发现 `End of Test` 缺失，再检查 `TOUCH_FILES` 才定位到根因。

第 4 条也很有代表性：这不是内核 bug，而是“编译器按 UB 优化”导致的测试失真。解决方式不是改内核，而是让测试表达式对编译器不透明，保证真正执行 `div`。

---

## 8. 测试与运行结果

### 8.1 `make grade`：130/130

评分程序覆盖 13 个用户程序：

| 程序 | 分值 | 验证点 |
| --- | --- | --- |
| badsegment | 5 | 非法指令/异常退出，内核不 panic |
| divzero | 5 | RISC-V 除零返回 -1 |
| softint | 5 | 用户态异常路径 |
| faultread | 10 | 用户非法读被杀死 |
| faultreadkernel | 10 | 用户读内核地址被拒绝 |
| hello | 10 | 第一个用户进程、getpid、putc |
| testbss | 10 | .bss 清零、越界写被处理 |
| pgdir | 10 | sys_pgdir 打印页表 |
| yield | 10 | yield 后继续运行 |
| badarg | 10 | 非法 waitpid 参数被拒绝 |
| exit | 10 | fork + waitpid + 退出码 |
| spin | 10 | kill 自旋子进程 + wait |
| forktest | 15 | 32 次 fork 与回收 |

最终输出：

```text
badsegment:  OK
divzero:     OK
softint:     OK
faultread:   OK
faultreadkernel: OK
hello:       OK
testbss:     OK
pgdir:       OK
yield:       OK
badarg:      OK
exit:        OK
spin:        OK
forktest:    OK
Total Score: 130/130
```

（完整输出见 [logs/grade.log](logs/grade.log)。）

### 8.2 注入测试

`tools/inject.py` 会在评分副本中插入三个测试：

- `test_lab5_process_create`：检查 idleproc/initproc 的 pid、状态、父进程、`context.ra/sp`；
- `test_lab5_syscall`：直接构造 `CAUSE_USER_ECALL` 的 trapframe，检查 `epc += 4`、`getpid` 返回值和非法编号返回 `-E_INVAL`；
- `test_lab5_process_control`：检查 `do_yield` 置 `need_resched`、`do_kill(-1) == -E_INVAL`、`do_wait(-1) == -E_BAD_PROC`。

三个测试均 PASS，输出见评分日志中的 `[Test ...] PASS`。

### 8.3 构建

```text
make: riscv64-unknown-elf-gcc -mcmodel=medany -O2 ...
ld bin/kernel
objcopy bin/kernel --strip-all -O binary bin/ucore.img
```

最终普通构建（不带 `TEST` / `DEBUG_GRADE`）也通过，日志见 [logs/build.log](logs/build.log)。

---

## 9. 重要知识点与 OS 原理对照（报告要求 6）

| 本实验知识点 | OS 原理中的概念 | 含义与关系 | 差异 |
| --- | --- | --- | --- |
| `trapframe` 保存 32 个通用寄存器 + sstatus/sepc/stval/scause | 中断/异常上下文 | 进入内核时保存用户现场，返回时恢复；是用户态/内核态切换的载体 | 本实验只做单核、单线程；真实 OS 还要保存 FPU/向量寄存器、处理嵌套中断 |
| `sstatus.SPP/SPIE/SIE` + `sret` | 特权级切换 | SPP 记录 trap 前特权级，SPIE 控制 sret 后的中断使能 | 真实 CPU 有更多特权级和扩展状态（VS、FS） |
| Sv39 三级页表、`satp`、`sfence.vma` | 分页/虚拟内存 | 每个进程一套页表，实现地址空间隔离 | 本实验没有按需分页、页替换、mmap；lab9 才做 |
| First Fit + 空闲块合并 | 连续内存分配/外部碎片 | 按地址有序空闲链表，分配拆分、释放合并 | 真实内核多用 buddy/slab；本实验只做单页/连续页 |
| ELF `PT_LOAD`、`p_filesz/p_memsz` | 程序加载 | 代码/数据段映射，bss 补零，入口 `e_entry` | 真实 OS 从文件系统读、按需调页、支持动态链接 |
| `ecall` + 系统调用号 + `a0~a5` | 系统调用/ABI | 用户态通过约定寄存器请求内核服务，内核校验参数 | 真实 OS 有更复杂的参数传递（指针、结构体）、审计和 seccomp |
| `user_mem_check` | 内核指针安全 | 防止用户传入内核地址/非法地址，避免内核崩溃或提权 | 真实 OS 用 `copy_from_user/copy_to_user`、SMAP/SMEP 等 |
| `fork` + `dup_mmap/copy_range` | 进程复制 | 复制 PCB、地址空间、trapframe，子进程从 fork 返回 0 | 真实 OS 用 COW、共享文件描述符、写时复制页表 |
| COW + `PTE_COW` + 引用计数 | 写时复制 | 共享只读页，写时复制，降低 fork 开销 | 本实验单核无锁；真实 OS 需原子引用计数、页锁、反向映射 |
| `PROC_ZOMBIE` + `do_wait` | 进程生命周期 | 退出进程保留 PCB 供父进程读取退出码，父进程回收 | 真实 OS 还有孤儿回收、subreaper、信号通知 |
| `sleep/wakeup` + `WT_CHILD` | 同步/等待队列 | 父进程睡眠等待子进程退出，子进程退出时唤醒 | 本实验用简单状态位；lab7 才系统讲信号量/管程 |
| Round-Robin `schedule` | 调度 | 就绪队列轮转，时钟中断置 `need_resched` | lab6 才实现 stride 等调度算法；本实验只要求基本轮转 |

---

## 10. OS 原理中重要但本实验未覆盖的知识点（报告要求 7）

1. **多核与 SMP**：本实验单 hart，`current`、`proc_list`、`free_list` 都没有真正的多核并发保护；真实 OS 需要 per-CPU 数据、自旋锁、IPI、内存屏障。
2. **线程与共享地址空间**：`CLONE_VM` 只用于内核线程，没有实现用户线程、TLS、线程组和 `clone` 的完整语义。
3. **信号机制**：`kill` 只是置 `PF_EXITING`，没有信号排队、信号处理函数、`sigreturn`、阻塞/未决信号集。
4. **文件系统与真正的 `execve`**：lab5 的用户程序内嵌在内核镜像中，没有 VFS、inode、dentry、页缓存、块设备驱动；lab8 才补。
5. **按需分页与页替换**：`load_icode` 一次性装入所有段，用户栈只预映射 4 页；没有 swap、LRU/FIFO、缺页统计和反向映射；lab9 才做。
6. **内存映射 `mmap/munmap/mprotect`**：没有文件映射、匿名映射、共享内存。
7. **调度算法与优先级**：只有简单轮转，没有 stride/CFS、优先级、实时调度、负载均衡；lab6 才做。
8. **同步互斥**：没有信号量、管程、条件变量、死锁检测；lab7 才做。
9. **设备驱动与中断控制器**：只有时钟和串口，未涉及 PCI、virtio、DMA、中断亲和性。
10. **安全机制**：没有 ASLR、栈保护、SMAP/SMEP、权限检查、审计、seccomp、用户身份。
11. **进程间通信**：没有 pipe、共享内存、消息队列、socket。
12. **性能与可观测性**：没有性能计数器、ftrace、`/proc`、core dump。

---

## 11. 总结与分工

### 11.1 总结

本实验从“只有内核线程”出发，补齐了 lab2~lab4 的内存管理、trap 返回、调度与进程框架，然后完成了 lab5 的四条主线：

- 系统调用：`ecall → exception_handler → syscall → do_* → trapframe 返回`；
- 第一个用户进程：`init_main → user_main → kernel_execve → load_icode → sret`；
- 进程复制：`do_fork → copy_mm → dup_mmap → COW/copy_range`；
- 生命周期：`do_exit → ZOMBIE → do_wait`，以及 `do_yield`、`do_kill`。

最终 `make grade` 通过全部 13 个用户程序，得分 **130/130**；COW 扩展与 `cowtest` 也通过。过程中最有价值的不是“写出函数”，而是理解每条链路的上下文：trapframe 何时被改写、页表何时切换、引用计数何时增减、父进程何时被唤醒。任何一个环节不同步，都会表现为“用户程序跑飞”或“内核静默卡死”。

### 11.2 分工

| 成员 | 主要工作 |
| --- | --- |
| 2411438 李熙铭 | 总体架构与联调；proc.c（alloc_proc/kernel_thread/do_fork/copy_mm/do_exit/do_wait/do_execve/load_icode）；COW 设计与实现；Makefile/评分链路修复 |
| 2411513 杨珺童 | 系统调用与 trap 链路（syscall.c、trap.c、trapentry.S）；用户库接口核对；badarg/exit/spin 测试分析 |
| 2413101 谢沛霖 | 物理内存与页表（default_pmm.c、pmm.c、vmm.c）；测试用例运行与日志整理；实验报告校对 |

### 11.3 复现实验

```bash
git clone -b lab5 https://github.com/LXM-CREATOR/OS-experiment.git
cd OS-experiment
make            # 构建内核与用户程序
make qemu       # 运行默认用户程序
make grade      # 自动评分（需要 riscv64-unknown-elf-gdb）
```

如果环境只有 `gdb-multiarch`，需要让 `make grade` 使用的 gdb 先选择 RISC-V 架构，否则会出现 `Truncated register 37 in remote 'g' packet`，QEMU 停在 `-S` 状态：

```bash
mkdir -p /tmp/gdbbin
cat >/tmp/gdbbin/riscv64-unknown-elf-gdb <<'EOF'
#!/bin/sh
exec gdb-multiarch -ex "set architecture riscv:rv64" "$@"
EOF
chmod +x /tmp/gdbbin/riscv64-unknown-elf-gdb
PATH=/tmp/gdbbin:$PATH make grade
```
