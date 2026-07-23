# Lab: Traps — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/traps.html
> **实验目的**: 深入理解 RISC-V 陷阱机制，掌握栈回溯技术，实现用户级陷阱处理（定时器中断驱动的周期性回调）。

---

## 实验概述

本实验是 xv6 系列的第四个实验，包含 **3 个练习**：

| 序号 | 练习                        | 难度       | 涉及的知识点                                         |
| ---- | --------------------------- | ---------- | ---------------------------------------------------- |
| 0    | RISC-V assembly             | easy       | RISC-V 汇编、函数调用约定、大小端、printf 格式化      |
| 1    | Backtrace                   | moderate   | 栈帧结构、帧指针遍历、PGROUNDDOWN、内联汇编           |
| 2    | Alarm                       | hard       | 系统调用注册、定时器中断、用户态陷阱处理、寄存器保存恢复 |

---

## 实验准备

```bash
$ git fetch
$ git checkout traps
$ make clean
```

启动并测试：

```bash
$ make qemu
$ ./grade-lab-traps       # 评分所有项
```

在开始编码之前，阅读 xv6 书的第 4 章，以及相关源文件：
- `kernel/trampoline.S` — 用户态与内核态之间的汇编跳板代码
- `kernel/trap.c` — 处理所有中断和异常的代码
- `kernel/riscv.h` — RISC-V 特权寄存器和内联汇编宏
- `kernel/proc.h` — 进程结构体和 trapframe 定义
- `kernel/syscall.c` / `kernel/syscall.h` — 系统调用分发中心

---

## 0. RISC-V assembly（easy）— 分析 call.asm

> 本练习帮助你理解 RISC-V 汇编语言，需要分析 `user/call.asm` 的内容，回答问题并写入 `answers-traps.txt`。

---

### 前置知识

#### RISC-V 函数调用约定

RISC-V 调用约定定义了函数参数如何传递：

| 寄存器      | 用途                     | 说明                  |
| ----------- | ------------------------ | --------------------- |
| `a0` ~ `a7` | 函数参数                 | 前 8 个参数           |
| `a0` ~ `a1` | 返回值                   | 函数返回的值          |
| `ra`        | 返回地址                 | jal/jalr 自动设置     |
| `s0`        | 帧指针（frame pointer）  | 指向当前栈帧          |
| `sp`        | 栈指针（stack pointer）  | 指向栈顶              |

#### 大小端（Endianness）

- **小端（Little-endian）**：低字节存储在低地址。RISC-V 默认使用小端。
- **大端（Big-endian）**：高字节存储在低地址。

例如 `0x00646c72` 在小端下内存布局为：

```
地址:  低 → 高
字节:  72  6c  64  00
```

#### call.c 源文件

```c
int g(int x) {
  return x+3;
}

int f(int x) {
  return g(x);
}

void main(void) {
  printf("%d %d\n", f(8)+1, 13);
  exit(0);
}
```

运行 `make fs.img` 编译后会生成 `user/call.asm`，包含编译器生成的汇编代码。

---

### 操作步骤

**第 1 步**：编译并查看汇编

```bash
$ make fs.img
$ cat user/call.asm
```

**第 2 步**：分析 `call.asm` 中 `g`、`f`、`main` 三个函数的汇编代码，回答以下问题。

---

### 问题列表（含答案）

**Q1: Which registers contain arguments to functions? For example, which register holds 13 in main's call to printf?**

答：RISC-V 调用约定中，函数参数通过 `a0` ~ `a7` 寄存器传递。从 `call.asm` 中 `main` 的汇编可以看到：

```
main:
  48:    ff010113        addi    sp,sp,-16
  ...
  58:    00d00613        li      a2,13      ← 第3参数 13 → a2
  5c:    00c00593        li      a1,12      ← 第2参数 f(8)+1=12 → a1
  60:    00001517        auipc   a0,0x1     ← 第1参数 格式字符串地址 → a0
  64:    d2050513        addi    a0,a0,-736
  68:    299000ef        jal     b00 <printf>
```

`li a2, 13` 这条指令清楚表明第 3 个参数 `13` 存放在寄存器 **`a2`** 中。

**Q2: Where is the call to function f in the assembly code for main? Where is the call to g?**

答：从实际汇编来看，编译器对 `f` 和 `g` 都做了**内联优化**：

- **g 被内联进 f**：`f` 的汇编中没有 `jal g` 指令，而是直接包含 `addiw a0, a0, 3`（即 `g(x) = x+3` 的体）。注意虽然 `g` 在 `call.asm` 中有独立的函数体（地址 `0x0`），但 `f` 并不调用它。

- **f 被内联进 main**：`main` 中没有 `jal f` 指令。编译器直接将 `f(8)+1` **常量折叠**为 `li a1, 12`（`8+3+1=12`）。`main` 地址 `0x5c` 处直接给 `a1` 赋值 `12`，没有任何函数调用。

```
main 汇编（地址 0x48）:
  58:    00d00613        li      a2, 13
  5c:    00c00593        li      a1, 12    ← f(8)+1 直接被计算为常量 12
```

所以结论：**f 的调用被内联消除了（常量折叠为 12），g 的调用被内联进 f（f 中直接执行 `addiw a0,a0,3`）**。

**Q3: At what address is the function printf located?**

答：从 `main` 中的 `jal b00 <printf>` 指令可知，`printf` 位于地址 **`0xb00`**。

**Q4: What value is in the register ra just after the jalr to printf in main?**

答：`jal` 指令会将**下一条指令的地址**写入 `ra` 寄存器。在 `main` 中：

```
  68:    299000ef        jal     b00 <printf>
  6c:    00000513        li      a0, 0      ← 返回地址
```

`jal` 位于 `0x68`，下一条指令位于 `0x6c`。因此 `ra` 的值是 **`0x6c`**。

**Q5: 运行以下代码，输出是什么？如果 RISC-V 换成大端，`i` 应设为什么值才能输出相同结果？**

```c
unsigned int i = 0x00646c72;
printf("H%x Wo%s", 57616, (char *)&i);
```

答：

**（a）小端输出**：

- `57616` 的十六进制 = `0xe110`，所以 `H%x` 输出 `He110`
- `i = 0x00646c72`，小端下内存布局为：

```
地址:  0      1      2      3
字节:  0x72   0x6c   0x64   0x00
字符:  'r'    'l'    'd'    '\0'
```

因此 `(char *)&i` 指向的是字符串 `"rld"`。

最终输出：**`He110 World`**

**（b）大端下的 `i` 值**：

大端下 `0x00646c72` 的内存布局为：

```
地址:  0      1      2      3
字节:  0x00   0x64   0x6c   0x72
字符:  '\0'   'd'    'l'    'r'
```

`(char *)&i` 指向空字符 `\0`，输出空字符串。要获得相同的字符串 `"rld"`，需要 `i = 0x726c6400`（将字节顺序反转）。

`57616` 是整数参数，与内存布局无关，**不需要改变**。

**Q6: 以下代码执行后，`y=` 后面会打印什么？为什么？**

```c
printf("x=%d y=%d", 3);
```

答：`y=` 后面会打印一个**不确定的值（垃圾值/garbage value）**。原因：

- `printf` 从 `a2` 寄存器（第三个参数位置）读取 `y` 对应的 `%d` 值
- 但调用者只传了 2 个参数（格式字符串 `a0` 和 `3` → `a1`），没有给 `a2` 赋值
- `a2` 寄存器中保存的是**调用 printf 之前该寄存器的残留值**

这是 C 语言中经典的**未定义行为（undefined behavior）**——格式字符串的参数数量与实际参数不匹配。

---

## 1. Backtrace（moderate）— 实现栈回溯

> **需求**：实现 `backtrace()` 函数，打印当前调用栈中所有函数的**返回地址**。在 `sys_pause` 中调用 `backtrace`，然后运行 `bttest` 验证。
>
> 使用 `riscv64-unknown-elf-addr2line -e kernel/kernel` 将地址转换为源码位置。

---

### 前置知识

#### xv6 内核栈帧布局

RISC-V 的 GCC 编译器为每个函数维护栈帧，其中包含：

```
                  +-----------------+  ← 高地址（栈底）
                  |  返回地址 (ra)   |  fp - 8
                  +-----------------+
                  | 上一帧指针 (s0)  |  fp - 16  ← fp (当前 s0 指向这里+8)
                  +-----------------+
                  |  局部变量        |
                  |  ...           |
                  +-----------------+  ← sp (栈顶，低地址)
```

关键事实：
- 寄存器 **`s0`** 包含当前栈帧指针（frame pointer），实际指向「保存的返回地址的地址 + 8」
- **返回地址** 位于帧指针偏移 **-8** 的位置：`*(fp - 8)`
- **上一帧指针** 位于帧指针偏移 **-16** 的位置：`*(fp - 16)`
- 每个内核栈恰好占用一个页面对齐的 4KB 内存，所有栈帧都在同一页内

#### 终止条件

内核栈由 `kalloc()` 分配，是页面对齐的。可以使用 **`PGROUNDDOWN(fp)`**（见 `kernel/riscv.h`）获取当前栈帧所在页的基地址。当帧指针走到栈底（下一页边界）时停止。

---

### 实现步骤

#### 步骤 1：在 kernel/riscv.h 中添加 r_fp()

编辑 `kernel/riscv.h`，在 `#ifndef __ASSEMBLER__` … `#endif` 之间添加：

```c
static inline uint64
r_fp()
{
  uint64 x;
  asm volatile("mv %0, s0" : "=r" (x) );
  return x;
}
```

#### 步骤 2：在 kernel/defs.h 中声明 backtrace()

编辑 `kernel/defs.h`，在 `printf.c` 部分添加：

```c
// printf.c
int             printf(char*, ...) __attribute__ ((format (printf, 1, 2)));
void            panic(char*) __attribute__((noreturn));
void            printfinit(void);
void            backtrace(void);    // ← 新增
```

#### 步骤 3：在 kernel/printf.c 中实现 backtrace()

编辑 `kernel/printf.c`，添加 `backtrace()` 函数：

```c
void
backtrace(void)
{
  printf("backtrace:\n");
  uint64 fp = r_fp();
  uint64 bottom = PGROUNDDOWN(fp);

  while (fp < bottom + PGSIZE && fp >= bottom) {
    // 返回地址位于 fp - 8
    uint64 ra = *(uint64 *)(fp - 8);
    printf("%p\n", ra);

    // 上一帧指针位于 fp - 16
    uint64 prev_fp = *(uint64 *)(fp - 16);

    // 检查是否还在同一页内（防止无限循环）
    if (prev_fp <= fp || prev_fp < bottom || prev_fp >= bottom + PGSIZE)
      break;

    fp = prev_fp;
  }
}
```

**关键点说明**：
- `r_fp()` 读取当前 `s0` 的值作为起始 `fp`
- `PGROUNDDOWN(fp)` 获取内核栈底（页对齐地址）
- 循环条件 `fp < bottom + PGSIZE` 确保不超出当前栈页
- 终止条件 `prev_fp <= fp` 防止帧指针不单调递增的死循环

#### 步骤 4：在 sys_pause 中调用 backtrace

编辑 `kernel/sysproc.c`，在 `sys_pause()` 中添加调用：

```c
uint64
sys_pause(void)
{
  backtrace();
  // ... 原有逻辑
  int n;
  argint(0, &n);
  sleep(n, &tickslock);
  return 0;
}
```

#### 步骤 5：在 panic 中调用 backtrace

编辑 `kernel/printf.c`，在 `panic()` 函数开头添加：

```c
void
panic(char *s)
{
  panicking = 1;
  printf("panic: ");
  printf("%s\n", s);
  backtrace();     // ← 新增：打印栈回溯
  panicked = 1;
  for(;;)
    ;
}
```

#### 步骤 6：编译测试

```bash
$ make qemu
$ bttest
backtrace:
0x0000000080002cda
0x0000000080002bb6
0x0000000080002898
```

退出 qemu 后，用 addr2line 将地址转为源码位置：

```bash
$ riscv64-unknown-elf-addr2line -e kernel/kernel
0x0000000080002cda
0x0000000080002bb6
0x0000000080002898
Ctrl-D
```

期望输出类似：

```
kernel/sysproc.c:74
kernel/syscall.c:224
kernel/trap.c:85
```

---

## 2. Alarm（hard）— 实现 sigalarm 和 sigreturn 系统调用

> **需求**：实现 `sigalarm(interval, handler)` 和 `sigreturn(void)` 系统调用。进程调用 `sigalarm(n, fn)` 后，每消耗 `n` 个 CPU 时钟周期（ticks），内核就调用用户态函数 `fn`。当 `fn` 返回（调用 `sigreturn`）后，进程从被中断处恢复执行。
>
> 添加 `user/alarmtest.c` 到 Makefile，使其编译为 xv6 用户程序。完成后 `alarmtest` 和 `usertests -q` 都应通过。

---

### 前置知识

#### 时钟中断和 tick

xv6 的硬件定时器定期产生中断，在 `kernel/trap.c` 的 `clockintr()` 中递增全局变量 `ticks`：

```c
void clockintr() {
  if(cpuid() == 0){
    acquire(&tickslock);
    ticks++;
    wakeup(&ticks);
    release(&tickslock);
  }
  w_stimecmp(r_time() + 1000000);  // 约 0.1 秒后再次中断
}
```

在 `usertrap()` 中，`devintr()` 返回 `2` 表示是定时器中断。

#### 陷阱返回机制

当 RISC-V 从陷阱返回到用户空间时（通过 `sret` 指令），CPU 从以下寄存器恢复执行：

- **`sepc`**（Supervisor Exception Program Counter）：决定返回到用户态的哪个指令地址
- **`sstatus`** 的 SPP 位：决定返回的特权级（User mode）

在 `usertrap()` 中，`p->trapframe->epc = r_sepc()` 保存了中断时的用户 PC。`prepare_return()` 将 `p->trapframe->epc` 写入 `sepc` 再执行 `sret`，从而返回到被中断的用户代码。

#### 用户态中断处理的设计

xv6 使用一个巧妙的两阶段设计：

1. **usertrap()** 检测到定时器中断且 alarm 到期 → 将当前 `trapframe->epc`**设置为用户的 handler 地址** → `sret` 时会跳转到 handler
2. **handler** 执行完毕后调用 `sys_sigreturn()` → 内核恢复之前保存的 `trapframe` 状态 ⇒ `sret` 回到被中断处

---

### 实现步骤

#### 步骤 1：添加系统调用（注册流程）

按照标准 7 步法添加两个系统调用：

| #    | 文件               | 修改内容                                                     |
| ---- | ------------------ | ------------------------------------------------------------ |
| 1    | `user/user.h`      | 添加 `int sigalarm(int ticks, void (*handler)());` 和 `int sigreturn(void);` |
| 2    | `user/usys.pl`     | 添加 `entry("sigalarm");` 和 `entry("sigreturn");`           |
| 3    | `kernel/syscall.h` | 添加 `#define SYS_sigalarm 22` 和 `#define SYS_sigreturn 23` |
| 4    | `kernel/syscall.c` | 在 `syscalls[]` 中添加映射 + `extern` 声明                    |
| 5    | `kernel/sysproc.c` | 实现 `sys_sigalarm()` 和 `sys_sigreturn()`                   |
| 6    | `kernel/proc.h`    | 在 `struct proc` 中添加 alarm 相关字段                       |
| 7    | `Makefile`         | 在 `UPROGS` 中添加 `$U/_alarmtest`（在 `ifeq ($(LAB),traps)` 块中） |

#### 步骤 2：在 struct proc 中添加 alarm 字段

编辑 `kernel/proc.h`，在 `struct proc` 中添加：

```c
int alarm_interval;             // 闹钟间隔（ticks），0 = 关闭
void (*alarm_handler)(void);    // 用户态 handler 函数地址
int alarm_ticks;                // 距离上次调用已过的 ticks 数

// 保存被中断时的 trapframe（用于 sigreturn 恢复）
struct trapframe alarm_saved;   // 保存的 trapframe 副本
int alarm_in_handler;           // 是否正在 handler 中（防止重入）
```

#### 步骤 3：初始化 alarm 字段

编辑 `kernel/proc.c`，在 `allocproc()` 中添加初始化：

```c
p->alarm_interval = 0;
p->alarm_handler = 0;
p->alarm_ticks = 0;
p->alarm_in_handler = 0;
```

在 `freeproc()` 中也应重置（虽然 `freeproc` 已经清零大部分字段）。

在 `kfork()` 中确保子进程继承 alarm 状态：

```c
np->alarm_interval = p->alarm_interval;
np->alarm_handler = p->alarm_handler;
np->alarm_ticks = p->alarm_ticks;
np->alarm_in_handler = p->alarm_in_handler;
```

#### 步骤 4：实现 sys_sigalarm()

编辑 `kernel/sysproc.c`：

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

#### 步骤 5：在 usertrap() 中触发 alarm

编辑 `kernel/trap.c`，在 `usertrap()` 的定时器中断分支中添加 alarm 逻辑：

```c
// 在 usertrap() 中：
if(which_dev == 2) {
  if(p->alarm_interval > 0) {
    p->alarm_ticks++;
    if(p->alarm_ticks >= p->alarm_interval &&
       p->alarm_handler != 0 &&
       p->alarm_in_handler == 0) {
      // 保存当前 trapframe
      p->alarm_saved = *(p->trapframe);
      // 修改 epc 使其返回到 handler
      p->trapframe->epc = (uint64)p->alarm_handler;
      // 重置 tick 计数
      p->alarm_ticks = 0;
      // 标记正在 handler 中，防止重入
      p->alarm_in_handler = 1;
    }
  }
  yield();
}
```

**关键设计决策**：
- 只在**定时器中断**（`which_dev == 2`）时检查 alarm
- 只有 `alarm_handler != 0` 时才触发（避免访问空指针）
- `alarm_in_handler` 防止 handler 未返回前再次触发（test2 的要求）

#### 步骤 6：实现 sys_sigreturn()

编辑 `kernel/sysproc.c`：

```c
uint64
sys_sigreturn(void)
{
  struct proc *p = myproc();

  // 恢复被中断前的 trapframe
  *(p->trapframe) = p->alarm_saved;
  // 清除 handler 中标记
  p->alarm_in_handler = 0;

  // 返回被中断前的 a0（重要！test3 要求 a0 不被修改）
  return p->trapframe->a0;
}
```

> **注意**：`sys_sigreturn()` 的**返回值将被写入 `a0`**（这是系统调用机制的约定——`syscall()` 将 `syscalls[num]()` 的返回值存入 `p->trapframe->a0`）。但是恢复后的 `trapframe` 包含了被中断前的 `a0` 值。因此需要先恢复 trapframe，再 return `p->trapframe->a0`，这样内核的 `syscall()` 写入的 `a0` 恰好是恢复后的正确值。

#### 步骤 7：编译测试

#### 四个测试的通过要点

| 测试  | 验证内容               | 实现要点                                                     |
| ----- | ---------------------- | ------------------------------------------------------------ |
| test0 | handler 至少被调用一次 | `trapframe->epc = handler` 使 sret 跳转到 handler            |
| test1 | 多次调用 + 寄存器恢复  | 保存/恢复**完整 trapframe**（32 个寄存器），不只是 PC        |
| test2 | handler 不可重入       | `alarm_in_handler` 标志位：为 1 时即使 tick 到期也不触发     |
| test3 | sigreturn 不破坏 a0    | `return p->trapframe->a0`（注意：`syscall()` 会将返回值写入 `a0`，所以恢复后 return 原 a0 值恰好覆盖） |

```bash
$ make qemu
$ alarmtest
test0 start
........alarm!
test0 passed
test1 start
...alarm!
..alarm!
...alarm!
..alarm!
...alarm!
..alarm!
...alarm!
..alarm!
...alarm!
..alarm!
test1 passed
test2 start
................alarm!
test2 passed
test3 start
test3 passed
$ usertests -q
...
ALL TESTS PASSED
```

---

### 四个测试的含义

| 测试    | 验证内容                                                 | 关键点                                      |
| ------- | -------------------------------------------------------- | ------------------------------------------- |
| test0   | handler 是否被至少调用一次                               | `epc = handler` 使 sret 跳转到 handler       |
| test1   | handler 被多次调用 + 寄存器恢复正确 + 返回地址正确       | `sigreturn` 必须恢复所有寄存器                |
| test2   | handler 不能被重入（handler 还在执行时不触发第二次）     | `alarm_in_handler` 标志位                    |
| test3   | `sigreturn` 返回后 `a0` 寄存器值不被修改                 | 返回值处理的时序                             |

---

## 架构总结：从 ecall 到 sret 的完整路径

### 用户态 → 内核态（陷阱进入）

```
用户程序 (ecall 指令)
    │
    ▼
uservec (trampoline.S)
    │ 保存所有寄存器到 trapframe
    │ 切换到内核页表
    │ 加载内核栈指针
    ▼
usertrap() (kernel/trap.c)
    │ 保存 sepc → trapframe->epc
    │ 判断 scause：8=syscall / 中断
    │ 计时器中断 → alarm 逻辑
    ▼
syscall() / devintr() / 处理
```

### 内核态 → 用户态（陷阱返回）

```
prepare_return()
    │ 设置 sstatus：SPP=User, SPIE=enable
    │ 设置 sepc = trapframe->epc
    │ 设置 stvec = uservec（准备下次陷阱）
    ▼
userret (trampoline.S)
    │ 切换到用户页表
    │ 从 trapframe 恢复所有寄存器
    │ sret 指令
    ▼
用户程序继续执行（sepc 指定的地址）
```

### Alarm 的巧妙之处

alarm 利用了 **epc 的可重写性**：正常返回时 `epc = (被中断指令的地址)`，但 alarm 将其改为 `epc = handler`。handler 执行完后通过 `sigreturn` 让内核恢复原来的 epc，再 sret 回到被中断处。

```
正常: ecall → ... → sret → 下一条指令

Alarm:
  ecall(定时器中断)
    → usertrap 检测 alarm 到期
    → 保存 trapframe 副本
    → 修改 epc = handler 地址
    → sret
    → 执行 handler()
      → handler 调用 sigreturn
        → 恢复 trapframe 副本
        → sret
    → 回到被中断处（原始 epc）
```

---

## 提交

```bash
$ make grade      # 确保所有测试通过
$ make zipball    # 生成 lab.zip 提交文件
```

提交清单：
1. `time.txt` — 写入实验花费的小时数（一个整数），`git add && git commit`
2. `answers-traps.txt` — RISC-V 汇编分析问题的答案，`git add && git commit`
3. 所有修改过的源文件（`kernel/printf.c`, `kernel/proc.c`, `kernel/proc.h`, `kernel/sysproc.c`, `kernel/syscall.c`, `kernel/syscall.h`, `kernel/defs.h`, `kernel/riscv.h`, `kernel/trap.c`, `user/user.h`, `user/usys.pl`, `Makefile` 等）
4. `make zipball` 生成 `lab.zip`，上传到 Gradescope

运行 `make zipball` 前请确保：
- 所有修改已 `git commit`
- `make grade` 全部测试通过
- `git status` 中没有以 `??` 开头的未跟踪文件

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Traps*
