# riscv64-ucore Lab5：用户程序

南开大学 2026 操作系统实验 Lab5 实现，包含系统调用、第一个用户进程、`fork`、进程退出/等待/终止，以及 COW 扩展。

- 实验报告：[lab5_report.md](lab5_report.md)
- 评分日志：[logs/grade.log](logs/grade.log)（`Total Score: 130/130`）
- COW 测试日志：[logs/cowtest.log](logs/cowtest.log)

## 成员

| 学号 | 姓名 |
| --- | --- |
| 2411438 | 李熙铭 |
| 2411513 | 杨珺童 |
| 2413101 | 谢沛霖 |

## 目录

```text
kern/            内核（mm、process、schedule、syscall、trap、driver）
user/            用户程序与用户库（含 cowtest.c）
libs/            内核/用户共用基础库
tools/           链接脚本、评分与测试注入脚本
logs/            构建、评分和 COW 测试日志
lab5_report.md   实验报告
```

## 构建与运行

```bash
make                 # 构建 bin/kernel 与 bin/ucore.img
make qemu            # 默认运行 exit 用户程序
make build-hello     # 以 hello 为用户程序重新构建
make qemu            # 运行
make grade           # 自动评分（需要 riscv64-unknown-elf-gdb）
```

## 实现要点

- **lab2 回填**：First-Fit 物理页分配器、`page_init`、`page_insert/page_remove`、`copy_range`。
- **lab3 回填**：`RESTORE_ALL` 支持内核/用户双向返回，返回用户态时正确设置 `sscratch`。
- **lab4 回填**：`switch_to`、`schedule`、`alloc_proc/kernel_thread/proc_init/proc_run`。
- **lab5 功能模块一**：`ecall` → `exception_handler` → `syscall` → 9 个 `sys_*`。
- **lab5 功能模块二**：`init_main → user_main → kernel_execve → do_execve → load_icode → sret`。
- **lab5 功能模块三**：`do_fork → copy_mm → dup_mmap → cow_copy_range/copy_range`。
- **lab5 功能模块四**：`do_exit`、`do_yield`、`do_kill`、`do_wait`。
- **Challenge 1**：COW 页表位 `PTE_COW`、引用计数、写缺页复制，用户态测试 `user/cowtest.c`。
- **Challenge 2**：报告第 5 节分析用户程序内嵌加载的时机与原因。

## 本机评分说明

如果系统只有 `gdb-multiarch` 而没有 `riscv64-unknown-elf-gdb`，`make grade` 会因 gdb 未选择 RISC-V 架构而无法恢复 `-S` 暂停的 QEMU。可临时包装：

```bash
mkdir -p /tmp/gdbbin
cat >/tmp/gdbbin/riscv64-unknown-elf-gdb <<'EOF'
#!/bin/sh
exec gdb-multiarch -ex "set architecture riscv:rv64" "$@"
EOF
chmod +x /tmp/gdbbin/riscv64-unknown-elf-gdb
PATH=/tmp/gdbbin:$PATH make grade
```
