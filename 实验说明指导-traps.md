# Lab: Traps — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/traps.html
> **实验目的**: 深入理解 RISC-V 陷阱处理机制（中断/异常/系统调用），掌握栈帧回溯技术，实现用户态定时中断处理。

---

## 实验概述

本实验包含 **3 个练习**，从阅读到实现，逐步深入：

| 序号 | 练习 | 难度 | 涉及的知识点 |
|------|------|------|-------------|
| 1 | RISC-V Assembly | easy | 汇编代码阅读、函数调用约定、大小端、寄存器用途 |
| 2 | Backtrace | moderate | 栈帧布局、帧指针遍历、返回地址提取 |
| 3 | Alarm（sigalarm/sigreturn） | hard | 陷阱处理、定时中断、用户态回调、上下文保存/恢复 |

---

## 实验准备

```bash
$ git checkout traps
$ make qemu
$ ./grade-lab-traps backtrace
$ ./grade-lab-traps alarm
$ make grade
```

---

## 前置知识速成

---

#### 📦 概念 1：RISC-V 的栈帧布局

每个函数调用都会在栈上创建一个"栈帧"，保存返回地址和上一层帧指针：

```
高地址（栈底）
┌─────────────────────┐
│  return address     │  ← fp - 8    （这个函数执行完后跳回哪里）
├─────────────────────┤
│  previous fp        │  ← fp - 16   （上一层函数的帧指针，形成链表）
├─────────────────────┤
│  saved registers    │  ← callee-saved 寄存器
│  local variables    │
│       ...           │
│       ...           │
├─────────────────────┤
│  return address     │  ← 上一层函数的栈帧
├─────────────────────┤
│  previous fp        │
└─────────────────────┘
低地址（栈顶）
```

**关键**：所有栈帧通过 `previous fp` 串成一条链！从当前 fp 出发，可以一路回溯到最外层函数——这就是 backtrace 的原理。

---

#### 📦 概念 2：RISC-V 关键寄存器

| 寄存器 | ABI 名称 | 用途 | backtrace/alarm 中的角色 |
|--------|----------|------|-------------------------|
| `ra` (x1) | ra | 返回地址 | backtrace 就是打印这个值！ |
| `sp` (x2) | sp | 栈指针 | 指向当前栈顶 |
| `s0/fp` (x8) | s0/fp | 帧指针 | backtrace 遍历的起点 |
| `a0` (x10) | a0 | 函数返回值 | sigreturn 需要恢复 a0 |
| `a7` (x17) | a7 | 系统调用号 | ecall 时使用 |

---

#### 📦 概念 3：xv6 的陷阱处理流程

```
用户态程序
  │
  ├─ 系统调用 ecall ─────────────→ uservec (trampoline.S)
  ├─ 设备中断 ─────────────────→        │
  ├─ 异常（page fault等）──────→        ↓
  │                              usertrap() (trap.c)
  │                                   │
  │                                   ├─ scause=8  → syscall() 分发
  │                                   ├─ 设备中断   → devintr()
  │                                   └─ 其他       → kill 进程
  │                                   │
  │                              usertrapret() → userret
  │         ←────────────────────────┘
  │
  ↓ 继续执行
```

**alarm 的核心思路**：在 `usertrap()` 的时钟中断分支中，不直接返回用户程序，而是把 `sepc`（返回地址）改成用户注册的 handler 地址。这样 CPU 返回用户态时不会继续原来的代码，而是跳去执行 handler。

---

## 1. RISC-V Assembly（easy）— 概念问答

### 任务说明

**不需要写代码**。阅读 `user/call.c` 和 `user/call.asm`，理解 RISC-V 汇编。

### 关键知识点

#### 函数参数传递

前 8 个参数通过 `a0`–`a7` 传递，多余的通过栈传递。例如 `printf` 的三个参数分别在 `a0`（格式串地址）、`a1`（f(8)+1 结果）、`a2`（13）。

#### 编译器内联优化

简单函数（如下面这种）编译器可能直接内联到调用处，不生成 `call` 指令：

```c
int g(int x) { return x + 3; }
int f(int x) { return g(x); }
```

所以你在 `call.asm` 中可能找不到 `call f` 或 `call g`。

#### 大小端

RISC-V 默认小端。`printf("H%x Wo%s", 57616, &i)` 输出 `HE110, World`。
因为 `57616` = `0xE110`，`%x` 输出 `e110`，拼起来就是 `He110` → `Hello` 的 leet 写法。
如果 RISC-V 是大端，需将 `i` 改为 `0x726c6400` 才输出 `World`。

---

## 2. Backtrace（moderate）— 🔰 入门详解

> 这是你第一次直接操作栈内存。用 `r_fp()` 内联汇编拿到帧指针，然后沿着链表一路往回走。

---

### 🏗️ 动手写代码

> **需求**：实现 `backtrace()` 函数，打印当前调用栈中所有函数的返回地址。在 `sys_sleep()` 中调用它来测试。

---

#### 步骤 1：添加 `r_fp()` — 读取帧指针寄存器

编辑 `kernel/riscv.h`，在其他 `r_xxx()` 函数旁边添加：

```c
// 读取当前栈帧指针（s0 寄存器）
static inline uint64
r_fp()
{
  uint64 x;
  asm volatile("mv %0, s0" : "=r" (x));  // 把 s0 寄存器的值读到 x
  return x;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `asm volatile(...)` | 内联汇编，告诉编译器这段代码不能省略 |
| `"mv %0, s0"` | RISC-V 的 mv 指令：`mv 目标, 源`，把 s0 的值复制到 x |
| `"=r" (x)` | 输出约束：把结果存到 C 变量 x 中 |

> **为什么用内联汇编？** `s0` 寄存器不能用普通 C 代码读取，只能用汇编。`r_fp()` 就是把你当前函数的帧指针读出来。

---

#### 步骤 2：实现 `backtrace()`

编辑 `kernel/printf.c`，在文件末尾添加：

```c
void
backtrace(void)
{
  uint64 fp = r_fp();                       // 当前栈帧指针
  uint64 top = PGROUNDUP(fp);              // 内核栈的顶部边界
  uint64 bottom = PGROUNDDOWN(fp);         // 内核栈的底部边界

  printf("backtrace:\n");
  while(fp >= bottom && fp < top){         // 限制在栈页范围内
    uint64 ra = *(uint64 *)(fp - 8);       // 返回地址在 fp-8 处
    printf("%p\n", ra);                    // 打印返回地址

    fp = *(uint64 *)(fp - 16);             // 上一层帧指针在 fp-16 处

    // 检查新 fp 是否仍在栈页内
    if(fp < bottom || fp >= top)
      break;
  }
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `r_fp()` | 获取 s0 寄存器的值，即当前函数的帧指针 |
| `PGROUNDUP(fp)` | 栈所在页的上界（向上对齐到 4KB） |
| `PGROUNDDOWN(fp)` | 栈所在页的下界（向下对齐到 4KB） |
| `*(uint64 *)(fp - 8)` | 将 `fp-8` 这个地址解释为 `uint64*` 指针，然后解引用读值。这就是返回地址 `ra` |
| `*(uint64 *)(fp - 16)` | 同理，读取上一层函数的帧指针 |
| `fp >= bottom && fp < top` | 限制在栈页内，防止跑飞 |

**为什么循环会终止？** 最外层的函数（通常是 `allocproc` 中设置的 forkret 之类的入口）的 fp 指向栈页的边界外，当 fp 超出 `[bottom, top)` 范围时循环结束。

---

#### 步骤 3：在 `defs.h` 中声明

编辑 `kernel/defs.h`，添加：

```c
void            backtrace(void);
```

---

#### 步骤 4：在 `sys_sleep()` 中调用测试

编辑 `kernel/sysproc.c`，在 `sys_sleep()` 函数开头加入一行：

```c
uint64
sys_sleep(void)
{
  // ...
  backtrace();   // ← 添加这一行来测试
  // ...
}
```

---

#### 步骤 5：编译运行

```bash
$ make qemu
```

在 xv6 shell 中输入 `sleep 1`（或其他调用 sleep 系统调用的方式）。`backtrace()` 会在内核日志中打印：

```
backtrace:
0x0000000080002152
0x0000000080001f5e
0x0000000080001f1c
0x0000000080001e14
```

然后用 `addr2line` 工具可以把地址翻译成函数名：

```bash
$ addr2line -e kernel/kernel 0x0000000080002152
kernel/sysproc.c:67    # sys_sleep 中调用 backtrace 的位置
$ addr2line -e kernel/kernel 0x0000000080001f5e
kernel/syscall.c:133   # syscall 分发函数
```

---

#### 步骤 6：评分测试

```bash
$ ./grade-lab-traps backtrace
```

| 测试 | 说明 |
|------|------|
| backtrace test | 检查 backtrace 是否打印了正确的调用链 |

---

### 📋 方法论总结

**栈回溯的通用模式**：

```
1. 用内联汇编读当前 fp
2. fp - 8 → 返回地址（打印/记录）
3. fp - 16 → 上一层 fp（沿着链表走）
4. 用栈边界（PGROUNDUP/PGROUNDDOWN）控制终止
```

这个技术也叫"栈展开"（stack unwinding），是调试器（如 GDB）实现 `bt` 命令的基础。

---

## 3. Alarm（hard）— 🔰 入门详解

> 这个练习实现了一个「用户态定时器」——进程可以注册一个回调函数，每隔 N 个 tick 被内核自动调用。
> 核心思路：在时钟中断处理中"劫持"返回地址，让 CPU 先跳去执行 handler，handler 再调用 sigreturn 回到正轨。

---

### 前置知识速成

---

#### 📦 概念 1：`sepc` 和 `trapframe->epc` — CPU 的"返回地址"

当 CPU 从用户态陷入内核（通过 ecall 或中断）时，硬件会把**用户态下一条要执行的指令地址**保存在 `sepc`（Supervisor Exception Program Counter）寄存器中。

在内核中，这个值被保存在 `p->trapframe->epc` 中。内核处理完后，`usertrapret()` 把它写回 `sepc`，然后 `sret` 指令返回用户态时，CPU 就会从 `sepc` 指向的地址继续执行。

```
正常流程：
  用户程序(地址A) → ecall → 内核处理 → sret → 用户程序(地址A)

Alarm 流程：
  用户程序(地址A) → 时钟中断 → 内核: epc 改为 handler 地址
    → sret → 执行 handler()
      → handler 最后调用 sigreturn()
        → ecall → 内核: 恢复原来的 epc
          → sret → 用户程序(地址A)  ← 回到被中断的地方！
```

---

#### 📦 概念 2：`trapframe` — 用户态的"快照"

`struct trapframe`（定义在 `kernel/proc.h`）保存了从用户态陷入内核时的所有 32 个通用寄存器 + `epc`。看一眼结构：

```c
struct trapframe {
  /*   0 */ uint64 kernel_satp;
  /*   8 */ uint64 kernel_sp;
  /*  16 */ uint64 kernel_trap;
  /*  24 */ uint64 epc;           // ← 返回用户态后执行的地址！
  /*  32 */ uint64 kernel_hartid;
  /*  40 */ uint64 ra;            // ← 用户态的 ra 寄存器
  /*  48 */ uint64 sp;
  /*  56 */ uint64 gp;
  /*  64 */ uint64 tp;
  /*  72 */ uint64 t0;
  // ... 后面是所有通用寄存器 ...
  /* 280 */ uint64 t6;
};
```

**alarm 为什么要保存整个 trapframe？** handler 函数可能会修改任意寄存器。如果不保存全部，handler 返回后原程序的寄存器值就丢了（程序会崩溃或行为异常）。

---

### 🏗️ 动手写代码

> **需求**：
> - `sigalarm(interval, handler)`：注册定时回调，每 `interval` 个 tick 调用 `handler()`
> - `sigreturn()`：handler 调用它来恢复被中断时的现场，回到正常执行

---

#### 步骤 1：扩展进程结构体

编辑 `kernel/proc.h`，在 `struct proc` 中添加 alarm 相关字段：

```c
struct proc {
  // ... 原有字段 ...

  int alarminterval;               // ← 定时间隔（tick 数，0 = 禁用）
  uint64 alarmhandler;             // ← 回调函数地址
  int alarmtickscount;             // ← 从上次触发以来经过的 tick 数
  int inhandler;                   // ← 是否正在执行 handler（防重入）
  struct trapframe alarm_tf;       // ← 保存被中断时的用户态快照
};
```

---

#### 步骤 2：在 `allocproc()` 中初始化

编辑 `kernel/proc.c`，在 `allocproc()` 中初始化新字段：

```c
  p->alarminterval = 0;
  p->alarmhandler = 0;
  p->alarmtickscount = 0;
  p->inhandler = 0;
  memset(&p->alarm_tf, 0, sizeof(struct trapframe));
```

---

#### 步骤 3：实现 `sys_sigalarm()` — 注册定时器

编辑 `kernel/sysproc.c`：

```c
uint64
sys_sigalarm(void)
{
  int interval;
  uint64 handler;
  struct proc *p = myproc();

  argint(0, &interval);       // 获取第一个参数：tick 间隔
  argaddr(1, &handler);       // 获取第二个参数：回调函数地址

  p->alarminterval = interval;
  p->alarmhandler = handler;
  p->alarmtickscount = 0;      // 开始计数

  return 0;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `argint(0, &interval)` | 取第 0 个 int 参数（tick 间隔数） |
| `argaddr(1, &handler)` | 取第 1 个指针参数（handler 函数地址） |
| `p->alarmtickscount = 0` | 重置计数器，从注册时刻开始计时 |

---

#### 步骤 4：实现 `sys_sigreturn()` — 恢复现场

编辑 `kernel/sysproc.c`：

```c
uint64
sys_sigreturn(void)
{
  struct proc *p = myproc();

  // 把保存的用户态快照完整复制回 trapframe
  memmove(p->trapframe, &p->alarm_tf, sizeof(struct trapframe));

  p->inhandler = 0;            // 标记 handler 执行完毕

  return p->trapframe->a0;     // 返回原程序 a0 的值
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `memmove(...)` | 把之前保存的所有用户寄存器恢复回去 |
| `p->inhandler = 0` | 清除标志，允许下次触发 |
| `return p->trapframe->a0` | **关键！** 必须返回原来的 a0，否则 test0 会失败。用户程序被中断时 a0 中的值依赖这个返回值 |

---

#### 步骤 5：修改 `usertrap()` — 在时钟中断中触发 alarm

编辑 `kernel/trap.c`，找到 `usertrap()` 中处理时钟中断的地方（`if(which_dev == 2)`），添加：

```c
void
usertrap(void)
{
  // ... 前面的代码 ...

  if(r_scause() == 8){
    // ecall — 系统调用
    // ... 原有代码 ...
  } else if((which_dev = devintr()) != 0){
    // 设备中断
    if(which_dev == 2){   // 时钟中断
      // ← 在这里添加 alarm 逻辑
      if(p->alarminterval > 0){
        p->alarmtickscount++;
        if(p->alarmtickscount >= p->alarminterval && p->inhandler == 0){
          // 保存当前用户态现场
          memmove(&p->alarm_tf, p->trapframe, sizeof(struct trapframe));
          // 修改返回地址为 handler
          p->trapframe->epc = p->alarmhandler;
          p->inhandler = 1;
          p->alarmtickscount = 0;
        }
      }
      yield();
    }
  } else {
    // ... 非法异常 ...
  }
  // ...
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `p->alarmtickscount++` | 每次时钟中断计数 +1 |
| `p->alarmtickscount >= p->alarminterval` | 达到预设的间隔 |
| `p->inhandler == 0` | **防重入**！handler 还在执行中就不触发新的 |
| `memmove(&p->alarm_tf, p->trapframe, ...)` | **保存完整快照**，包括所有寄存器和 epc |
| `p->trapframe->epc = p->alarmhandler` | **核心技巧**：修改返回地址，CPU 返回用户态时会跳到 handler |
| `p->inhandler = 1` | 设置重入标志 |
| `p->alarmtickscount = 0` | 重置计数器 |

---

#### 步骤 6：注册两个系统调用

和 syscall 实验中一样，改 5 个文件：

| # | 文件 | 修改 |
|---|------|------|
| 1 | `user/user.h` | `int sigalarm(int ticks, void (*handler)());`<br>`int sigreturn(void);` |
| 2 | `user/usys.pl` | `entry("sigalarm");`<br>`entry("sigreturn");` |
| 3 | `kernel/syscall.h` | `#define SYS_sigalarm 22`<br>`#define SYS_sigreturn 23` |
| 4 | `kernel/syscall.c` | `syscalls[]` 添加两个映射 |
| 5 | `kernel/sysproc.c` | 实现两个函数（步骤 3 和 4） |

---

#### 步骤 7：编译运行

```bash
$ make qemu
```

在 xv6 shell 中：

```
$ alarmtest
test0 start:
.........alarm!
test0 passed

test1 start:
...alarm!
..alarm!
...alarm!
test1 passed

test2 start:
............
test2 passed
```

每个 `.` 表示一个 tick 的等待，`alarm!` 表示 handler 被调用了。

---

#### 步骤 8：评分测试

```bash
$ ./grade-lab-traps alarm
```

| 测试 | 说明 |
|------|------|
| test0 | 最基本的 alarm：注册 → 等待触发 → sigreturn 恢复 |
| test1 | 多次 alarm 触发 |
| test2 | 快速连续的 alarm，检查防重入 |
| test3 | 压力测试 |

---

### 📋 方法论总结

**用户态回调（upcall）的通用模式**：

```
1. 用户注册回调（sys_sigalarm）：内核记录 interval + handler 地址
2. 事件发生时"劫持"返回路径（usertrap 中修改 epc）
3. 保存完整现场（trapframe 快照到 alarm_tf）
4. 回调函数执行完后主动归还控制权（sigreturn）
5. 内核恢复现场（memmove alarm_tf → trapframe）
```

这个机制又叫 **signal 机制的雏形**——Unix/Linux 的 `SIGALRM` 信号就是这么工作的：内核在定时器到期时"打断"用户程序，跳去执行注册的 signal handler。

---

## 提交

```bash
$ make grade
$ make zipball
```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Traps*
