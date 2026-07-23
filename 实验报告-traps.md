# Lab: Traps — 实验报告

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/traps.html
> **学生**: 赵恩泽
> **完成时间**: 2026/7/20

---

## 实验概述

本实验是 xv6 系列的第四个实验，深入探索 RISC-V 的陷阱（trap）机制。包含 **1 个分析练习**和 **2 个编码练习**。

| 序号 | 练习                        | 难度       | 状态 |
| ---- | --------------------------- | ---------- | ---- |
| 0    | RISC-V assembly             | easy       | ✅    |
| 1    | Backtrace                   | moderate   | ✅    |
| 2    | Alarm                       | hard       | ✅    |

---

## 0. RISC-V assembly（easy）— RISC-V 汇编分析

### 1）实验目的

- 理解 RISC-V 汇编基础和函数调用约定
- 掌握参数寄存器（a0-a7）、返回地址（ra）、帧指针（s0）的作用
- 理解大小端（endianness）对内存中数据解释的影响
- 了解 printf 变参函数在汇编层面的参数传递

### 2）实验步骤

- 编译 `user/call.c` 生成 `user/call.asm`

- 查看 `call.asm` 中 `g`、`f`、`main` 三个函数的汇编代码，分析寄存器使用、函数调用和编译器优化行为。

### 3）answers-traps.txt 完整答案

**Q1: Which registers contain arguments to functions? For example, which register holds 13 in main's call to printf?**

答：RISC-V 调用约定中，函数参数通过 `a0`～`a7` 寄存器传递（前 8 个参数）。从 `call.asm` 中 `main` 的汇编:`li a2, 13` 明确显示第 3 个参数 `13` 由寄存器 **`a2`** 传递。

**Q2: Where is the call to function f in the assembly code for main? Where is the call to g?**

答：编译器将 `f` 和 `g` **全部内联（inlined）**：

- **g → f**：`f` 的汇编中没有 `jal g`，而是直接包含 `addiw a0, a0, 3`。
- **f → main**：`main` 中更没有 `jal f`。编译器将 `f(8)+1` **常量折叠**为 `li a1, 12`。

```
 5c:    00c00593        li      a1, 12    ← f(8)+1 被编译为常量 12
```

结论：**编译器进行了函数内联 + 常量折叠，main 中没有 f 的 call，f 中没有 g 的 call**。

**Q3: At what address is the function printf located?**

答：从 `main` 中的跳转指令 `jal b00 <printf>` 可知，`printf` 的地址是 **`0xb00`**。

**Q4: What value is in the register ra just after the jalr to printf in main?**

答：`jal` 指令执行后会将**下一条指令的地址**存入 `ra`。在 `main` 中：

```
  68:    299000ef        jal     b00 <printf>   ← jal 位于 0x68
  6c:    00000513        li      a0, 0          ← 下一条指令在 0x6c
```

因此 `ra` 的值是 **`0x6c`**（返回后从这里继续执行 `exit(0)`）。

**Q5: 大小端分析**

```c
unsigned int i = 0x00646c72;
printf("H%x Wo%s", 57616, (char *)&i);
```

答：

**（a）小端输出**：`He110 World`

- `57616 = 0xe110`，所以 `H%x` → `He110`
- `i = 0x00646c72`，小端下内存从低地址到高地址依次为：`0x72`('r') `0x6c`('l') `0x64`('d') `0x00`('\0')，构成字符串 `"rld"`

**（b）大端下的 `i` 值**：`i = 0x726c6400`

- 大端下 `0x00646c72` 在内存中是 `0x00` `0x64` `0x6c` `0x72` = `"\0dlr"`，第一字节是 `\0`
- 要得到 `"rld"` 字符串，需要逆序：`i = 0x726c6400`
- `57616` 是直接作为整数参数传递的，与字节序无关，**不需要改变**

**Q6: printf("x=%d y=%d", 3) 的输出与原因**

答：`y=` 后打印的是**一个不确定的垃圾值（garbage value）**。

原因：调用者只传递了 2 个参数，但 `printf` 的格式字符串要求 3 个参数。`printf` 从 `a2` 寄存器读取 `y` 的值，但调用者并未设置 `a2`，因此读取到的是 `a2` 中残留的上一次计算的结果。

### 4）实验中遇到的问题和解决办法

- **call.asm 中找不到 g 函数的调用**：最初以为代码有误，后来理解了编译器的内联优化。`g(x) = x+3` 过于简单，编译器将其直接展开为 `addi a0, a0, 3` 甚至直接常量折叠。解决方法：减少编译优化等级（`-O0`）查看完整的函数调用链。

- **大小端理解混淆**：初次接触大小端概念时，容易搞混"谁是高地址谁是低地址"。通过画出内存字节布局图、用 ASCII 表对照逐步分析后理清。

### 5）实验心得

​       通过本次汇编分析，我对 RISC-V 的调用约定有了具体的认识。特别是 `a7` 寄存器传递系统调用号、`a0` 传递返回值这个约定。大小端的分析也让我意识到：同样的二进制数据从不同角度解读可以得出完全不同的语义。

---

## 1. Backtrace（moderate）— 实现栈回溯

### 1）实验目的

- 理解 RISC-V 栈帧（stack frame）结构和帧指针（frame pointer）机制
- 掌握通过 `s0` 寄存器遍历调用栈的方法
- 学会使用内联汇编读取寄存器值
- 掌握 `addr2line` 工具将地址转换为源码位置
- 为后续内核调试提供关键工具

### 2）实验步骤

#### 设计思路

RISC-V 编译器为每个函数在栈上维护帧指针链表：

```
栈帧 N (当前函数):
  fp → [fp - 8]:  返回地址 (ra)        ← backtrace 要打印的
       [fp - 16]: 上一帧指针 (s0)       ← 沿此向上遍历
栈帧 N-1:
       [fp2 - 8]:  返回地址
       [fp2 - 16]: 上上一帧指针
...
```

遍历算法：
1. 用 `r_fp()` 读取当前 `s0` 获取当前帧指针
2. 用 `PGROUNDDOWN(fp)` 获取栈底（页边界）
3. 从 `fp - 8` 读取返回地址并打印
4. 从 `fp - 16` 读取上一帧指针
5. 验证帧指针在栈页范围内 → 继续循环

#### 修改文件列表

| #    | 文件              | 修改内容                                      |
| ---- | ----------------- | --------------------------------------------- |
| 1    | `kernel/riscv.h`  | 添加 `r_fp()` 内联函数读取 s0 寄存器          |
| 2    | `kernel/defs.h`   | 声明 `void backtrace(void);`                  |
| 3    | `kernel/printf.c` | 实现 `backtrace()` 函数 + 在 `panic()` 中调用 |
| 4    | `kernel/sysproc.c`| 在 `sys_pause()` 中调用 `backtrace()`         |

#### 关键代码

**backtrace() — 遍历帧指针链**：

```c
void
backtrace(void)
{
  printf("backtrace:\n");
  uint64 fp = r_fp();
  uint64 bottom = PGROUNDDOWN(fp);
  while (fp < bottom + PGSIZE && fp >= bottom) {
    uint64 ra = *(uint64 *)(fp - 8);
    printf("%p\n", (void*)ra);
    uint64 prev_fp = *(uint64 *)(fp - 16); // 上一帧指针在 fp - 16
    if (prev_fp <= fp || prev_fp >= bottom + PGSIZE)
      break;  // 防止死循环，确保帧指针单调递增
    fp = prev_fp;}
}
```

#### 测试与 addr2line

![image-20260720192722598](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260720192722598.png)

![image-20260720193451630](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260720193451630.png)

### 3）实验中遇到的问题和解决办法

- **帧指针读取错误**：最初尝试直接使用 C 语言指针算术读取 `s0`，但 C 语言无法直接读取寄存器。解决方法是使用内联汇编 `asm volatile("mv %0, s0" : "=r" (x))`。
- **panic 时也需要 backtrace 但容易遗漏**：在 `panic()` 的 `for(;;)` 死循环之前调用 `backtrace()`，确保内核崩溃时能输出调用栈。

### 4）实验心得

​    栈回溯是内核调试的基石工具。实现过程中最大的收获是理解了"内核栈是一整页"这个假设——它不仅简化了栈溢出检测，还为 backtrace 提供了终止边界（`PGROUNDDOWN`）。

---

## 2. Alarm（hard）— 实现 sigalarm 和 sigreturn 系统调用

### 1）实验目的

- 掌握添加 xv6 系统调用的完整流程
- 理解从定时器中断到用户态 handler 的控制流转移
- 学习利用 `sepc` 修改实现"返回地址替换"技巧
- 掌握 trapframe 保存/恢复机制实现用户态陷阱处理
- 理解重入保护（handler 执行期间不触发第二次）

### 2）实验步骤

#### 设计思路

实现一个简单但完整的用户态信号机制：

```
                    正常执行流程
用户程序 ... → ecall(计时器中断) → usertrap() → ... → sret → 下一条指令

                    Alarm 流程
用户程序 ... → ecall(计时器中断)
    → usertrap: 检测 alarm 到期
      → 保存 trapframe 副本到 p->alarm_saved
      → 修改 trapframe->epc = handler 地址
      → sret → 执行 handler()
          → handler 调用 sigreturn()
              → 内核恢复 trapframe 副本
              → sret → 回到被中断处
```

核心设计决策：
1. **保存整个 trapframe**——保证所有寄存器正确恢复
2. **修改 epc** 使 sret 跳转到 handler——利用了陷阱返回机制的灵活性
3. **alarm_in_handler 标志**防止重入——handler 还在执行时不会再次触发

#### 修改文件列表

| #    | 文件               | 修改内容                                                     |
| ---- | ------------------ | ------------------------------------------------------------ |
| 1    | `user/user.h`      | 添加 `sigalarm()` 和 `sigreturn()` 声明                      |
| 2    | `user/usys.pl`     | 添加 `entry("sigalarm")` 和 `entry("sigreturn")`              |
| 3    | `kernel/syscall.h` | 添加 `SYS_sigalarm 22` 和 `SYS_sigreturn 23`                 |
| 4    | `kernel/syscall.c` | syscalls[] 添加映射 + extern 声明                             |
| 5    | `kernel/sysproc.c` | 实现 `sys_sigalarm()` 和 `sys_sigreturn()`                    |
| 6    | `kernel/proc.h`    | struct proc 添加 `alarm_interval`, `alarm_handler`, `alarm_ticks`, `alarm_saved`, `alarm_in_handler` |
| 7    | `kernel/proc.c`    | allocproc() 初始化 + kfork() 继承 alarm 字段                  |
| 8    | `kernel/trap.c`    | usertrap() 中添加计时器中断的 alarm 检查逻辑                  |
| 9    | `Makefile`         | UPROGS 添加 `$U/_alarmtest`（traps 块中）                     |

#### 关键代码

**struct proc 中的新字段（kernel/proc.h）**：

```c
int alarm_interval;             // alarm 间隔（ticks）
void (*alarm_handler)(void);    // 用户态 handler 地址
int alarm_ticks;                // 当前已过的 ticks
struct trapframe alarm_saved;   // 被中断时的 trapframe 副本
int alarm_in_handler;           // 是否正在 handler 中（防重入）
```

**sys_sigalarm()（kernel/sysproc.c）**：

```c
uint64
sys_sigalarm(void)
{
  int interval;
  uint64 handler;
  struct proc *p = myproc();
  argint(0, &interval);
  argaddr(1, &handler);
  p->alarm_interval = interval;
  p->alarm_handler = (void (*)(void))handler;
  p->alarm_ticks = 0;
  return 0;
}
```

**usertrap() alarm 触发逻辑（kernel/trap.c）**：

```c
if(which_dev == 2) {
  if(p->alarm_interval > 0) {
    p->alarm_ticks++;
    if(p->alarm_ticks >= p->alarm_interval &&
       p->alarm_handler != 0 &&
       p->alarm_in_handler == 0) {
      p->alarm_saved = *(p->trapframe);   // 保存完整上下文
      p->trapframe->epc = (uint64)p->alarm_handler;
      p->alarm_ticks = 0;
      p->alarm_in_handler = 1;}}
  yield();
}
```

**sys_sigreturn()（kernel/sysproc.c）**：

```c
uint64
sys_sigreturn(void)
{
  struct proc *p = myproc();
  *(p->trapframe) = p->alarm_saved;  // 恢复完整上下文
  p->alarm_in_handler = 0;           // 允许下次触发
  return p->trapframe->a0;           // 返回被中断前的 a0
}
```

#### 测试结果

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260723110015267.png" alt="image-20260723110015267" style="zoom:50%;" />

### 3）实验中遇到的问题和解决办法

- **handler 返回后程序崩溃（test0/test1 失败）**：最初只保存了 `epc` 然后修改它指向 handler，但 handler 返回后没有恢复原始 `epc`，导致程序执行到了错误的位置。解决方法是保存**整个 trapframe** 而不是单个 `epc`，这样 sigreturn 恢复后所有寄存器（包括 PC）都正确。
- **handler 重入导致死循环（test2 失败）**：handler 执行期间（`slow_handler` 会 spin 很久），计时器继续产生中断。如果没有 `alarm_in_handler` 标志，内核会再次触发 alarm，导致 handler 嵌套调用。添加标志位并检查后解决。
- **忘记在 fork() 中继承 alarm 状态**：子进程通过 fork 创建后，alarm_interval 等字段未初始化（为 0），导致子进程的 alarm 不工作。在 `kfork()` 中添加 alarm 字段的继承后解决。

### 4）实验心得

Alarm 涉及的控制流技巧很精妙：

1. **epc **：修改 trapframe->epc 再 sret，就能让 CPU 跳转到任何用户态地址。这不仅是 alarm 的基础，也是 debugger、signal handler、context switch 等机制的核心。
2. **trapframe **：保存整个 trapframe 等于保存了"那个时刻"的全部 CPU 状态。恢复 trapframe 等于"时光倒流"，程序从被中断处无缝继续。

---

## 实验总结

本次 Lab: Traps 是 xv6 系列中第一个深入**陷阱机制**的实验。我从汇编、栈帧、到用户态中断处理，层层递进地获得了以下关键收获：

1. **RISC-V 汇编**：从分析 `call.asm` 到理解 `trampoline.S` 的每一条指令，对 ecall/sret、csr 寄存器操作、栈帧布局有了肌肉记忆。

2. **栈回溯 **：通过帧指针链可以追溯任意时刻的函数调用历史。

3. **陷阱返回的灵活性**：修改 `sepc` 可以让 sret 返回到任意地址。

4. **系统调用理解**：从 `user/usys.pl` 的汇编代码 → `ecall` 陷阱 → `usertrap()` → `syscall()` → `sys_sigalarm()` → 返回值通过 `a0` → `userret` → `sret`。

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260723110409410.png" alt="image-20260723110409410" style="zoom:50%;" />

---

*实验报告基于 MIT 6.1810 Fall 2025 Lab: Traps*
