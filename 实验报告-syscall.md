# Lab: System calls — 实验报告

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/syscall.html
> **学生**: 赵恩泽
> **完成时间**: 2026/7/15

---

## 实验概述

本实验是 xv6 系列的第二个实验，包含 **1 个 GDB 调试练习**和 **3 个需要实现的练习**，以及 1 个 Makefile 修复。

| 序号 | 练习                          | 难度     | 状态 |
| ---- | ----------------------------- | -------- | ---- |
| 0    | Using gdb                     | easy     | ✅    |
| 1    | Sandbox — interpose 系统调用  | moderate | ✅    |
| 2    | Sandbox — 路径名白名单        | easy     | ✅    |
| 3    | Attack xv6 — 内核安全漏洞利用 | moderate | ✅    |

---

## 0. Using gdb（easy）— GDB 调试入门

### 1）实验目的

- 学习使用 GDB 调试 xv6 内核
- 理解 RISC-V 特权寄存器和系统调用机制
- 掌握内核栈回溯、断点设置、单步执行等调试技巧
- 通过 GDB 实践加深对系统调用分发过程的理解

### 2）实验步骤

首先安装 RISC-V 版本的 GDB（或 gdb-multiarch）：

```bash
sudo apt install gdb-multiarch
```

然后在两个终端窗口中配合调试：

**终端 1** — 启动 QEMU（等待 GDB 连接）：
```bash
make qemu-gdb
```

**终端 2** — 启动 GDB：
```bash
gdb-multiarch
```

#### GDB 调试详细过程

**第 1 步：设置断点并运行**

```
(gdb) b syscall          # 在 syscall 函数设置断点
(gdb) c                  # 继续执行，xv6 启动后会停在 syscall 断点
```

此时 GDB 显示停在 `kernel/syscall.c:133`。

![image-20260715232240584](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715232240584.png)

**第 2 步：查看函数调用栈**

```
(gdb) backtrace
```

输出结果：

```
#0  syscall () at kernel/syscall.c:133
#1  0x0000000008000285c in usertrap () at kernel/trap.c:68
#2  0x00000003ffffff0b0 in ?? ()
```

![image-20260715230237550](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715230237550.png)

调用链分析：

| 栈帧 | 函数 | 位置 | 说明 |
|------|------|------|------|
| #0 | `syscall()` | `kernel/syscall.c:133` | 当前停在 syscall 函数内 |
| #1 | `usertrap()` | `kernel/trap.c:68` | usertrap 调用了 syscall |
| #2 | `0x3ffffff0b0` | trampoline 页（用户空间） | uservec 汇编入口，从用户态陷入 |

完整调用链：**用户程序 → ecall 指令 → uservec (trampoline.S) → usertrap() → syscall()**

**第 3 步：单步执行，查看系统调用号**

```
(gdb) n                  # 单步跳过 struct proc *p = myproc();
(gdb) n                  # 单步跳过 num = p->trapframe->a7;
(gdb) p /x p->trapframe->a7
```

输出结果：

```
$1 = 0xf    （十进制 15）
```

`a7 = 0xf = 15`，对照 `kernel/syscall.h`：

```c
#define SYS_open 15
```

**结论：当前正在执行 15 号系统调用 `open`**，这是 `init` 进程启动时打开设备文件触发的。

**第 4 步：查看特权寄存器 sstatus**

```
(gdb) p /x $sstatus
```

输出结果：

```
$2 = 0x2000000022
```

分析 `$sstatus` 的关键位：

| 位 | 名称 | 值 | 含义 |
|----|------|-----|------|
| bit 8 | SPP (Supervisor Previous Privilege) | 0 | **之前处于 User mode（用户态）** |

**结论：CPU 是从用户态通过 `ecall` 陷入内核的**，SPP=0 表明之前的特权级是 User mode。

open("README")
    │
    │ ecall 指令
    ▼
    └──→ uservec (0x3ffffff0b0)  #2
              │
              │ 保存所有寄存器到 trapframe
              │ 切换到内核页表
              ▼
          usertrap()  #1
              │
              │ 判断 scause == 8 (系统调用)
              │ p->trapframe->epc += 4  (返回地址指向 ecall 之后)
              ▼
          syscall()  #0 ← GDB 停在这里
              │
              │ num = p->trapframe->a7  (= 15 = SYS_open)
              │ syscalls[15]() → sys_open()
              │
              ▼
          sys_open() 打开 "README"

---

**（Q4~Q6）故意制造 panic 调试**

**第 5 步：修改代码触发空指针解引用**

![image-20260715231333442](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715231333442.png)

退出 GDB 和 QEMU。编辑 `kernel/syscall.c`，将 `num = p->trapframe->a7;` 替换为 `num = * (int *) 0;`。运行 `make qemu`（不需要 GDB 模式），内核 panic：

![image-20260715231744354](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715231744354.png)

![image-20260715231759158](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715231759158.png)

```
xv6 kernel is booting

hart 1 starting
hart 2 starting
scause=0xd sepc=0x80002c08 stval=0x0
panic: kerneltrap
```

**这一行三个关键寄存器的含义：**

| 寄存器 | 值 | 含义 | 解释 |
|--------|-----|------|--------|
| `scause` | `0xd`（13） | Supervisor Cause Register，记录异常原因 | Load Page Fault，从没映射的地址加载数据 |
| `sepc` | `0x80002c08` | Supervisor Exception PC，记录异常发生时的指令地址 | 去 kernel.asm 搜此地址就能找到崩溃指令 |
| `stval` | `0x0` | Supervisor Trap Value，记录异常相关的地址 | 访问非法地址0 |

​      xv6 的 `kerneltrap()` 不允许内核自己访问无效地址，必须立刻 panic 停机防止数据损坏。这里 `num = * (int *) 0;` 是在内核代码中访问地址 0，`kerneltrap()` 发现 `scause=0xd` 不是合法内核异常，直接 panic。

**第 6 步：在 kernel.asm 中找到 panic 的汇编指令**

退出 QEMU（Ctrl+a 再按 x）。搜索 sepc 地址：

![image-20260715233140597](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715233140597.png)

```bash
grep -n "80002c08" kernel/kernel.asm
# 4409:  80002c08:  00050493   mv  s1, a0
```

panic 指令是 **`mv s1, a0`**——将 `a0`（`myproc()` 的返回值）保存到寄存器 `s1`，`s1` 就是变量 `p`（`struct proc *p`）。`num = * (int *) 0;` 对应的 load 指令紧随其后，因访问地址 0 触发 Load Page Fault。

**第 7 步：用 GDB 在 panic 处设断点验证并查看进程**

重新 `make qemu-gdb`，在 GDB 中：

```
(gdb) b *0x80002c08
(gdb) layout asm
(gdb) c
```

![image-20260715233644697](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715233644697.png)

GDB 精确停在这条指令处。查看进程：

![image-20260715234430319](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715234430319.png)

```
(gdb) p p->name    # → "init"
(gdb) p p->pid     # → 1
```

---

#### answers-syscall.txt 完整答案

**Q1: 查看 backtrace 输出，哪个函数调用了 `syscall`？**

答：`usertrap()` 函数，位于 `kernel/trap.c:68`。调用链为：用户态 ecall → uservec (trampoline.S) → usertrap() → syscall()。栈帧 #2 的地址 `0x3ffffff0b0` 位于 trampoline 页，这是用户态和内核态之间的跳板代码。

**Q2: `p->trapframe->a7` 的值是多少？这个值代表什么？**

答：`a7 = 0xf`（十进制 15），对应 `SYS_open` 系统调用号。如果查看 `user/init.c` 的汇编代码（`user/init.asm`），可以看到 `li a7, 15` 后面紧跟 `ecall`，证实 init 进程正在调用 open 系统调用。在 RISC-V 调用约定中，`a7` 寄存器专门用来传递系统调用号。

**Q3: 输入 `p /x $sstatus` 查看特权寄存器。CPU 之前处于什么模式？**

答：`$sstatus = 0x2000000022`。SPP 位（bit 8）= 0，表示 CPU 之前处于 **User mode（用户态）**。这是正常的——进程在用户态通过 `ecall` 陷入内核，SPP 记录了进入 supervisor 模式之前的特权级别。

**Q4: 将 `num = p->trapframe->a7;` 改为 `num = * (int *) 0;`，内核在哪里 panic？**

答：内核在 `kernel/syscall.c` 中执行 `num = * (int *) 0;` 时 panic。panic 输出：

```
scause=0xd sepc=0x80002c08 stval=0x0
panic: kerneltrap
```

在 `kernel/kernel.asm` 中搜索 `0x80002c08`（第 4409 行），对应汇编指令为 `mv s1, a0`。寄存器 **s1 对应变量 `p`**（`struct proc *p = myproc()` 的结果），紧随其后的 load 指令从地址 0 取数据给 `num` 时触发异常。

**Q5: 内核为什么崩溃？地址 0 在内核地址空间中映射了吗？**

答：内核崩溃原因是试图访问地址 0，但地址 0 在内核页表中没有映射（xv6 内核虚拟地址从 `KERNBASE = 0x80000000` 开始）。`scause=0xd`（Load Page Fault）和 `stval=0x0` 确认了是访问地址 0 导致的缺页异常。

**Q6: panic 时运行的是哪个进程？它的 pid 是多少？**

答：进程名 `init`，pid 为 1。

### 3）实验中遇到的问题和解决办法

本实验主要遇到了 GDB 版本不匹配的问题。系统自带的 `gdb` 是 x86_64 架构版本，不支持 RISC-V 调试。运行 `gdb` 时报错：

```
❌ .gdbinit:2: Error in sourced command file:
Undefined item: "riscv:rv64".
```

解决办法：安装 `gdb-multiarch`，它支持多种架构包括 RISC-V：

```bash
sudo apt install gdb-multiarch
gdb-multiarch
```

### 4）实验心得

​     通过本次 GDB 调试练习，我对 xv6 的系统调用分发流程有了直观的认识。从用户态 `ecall` 指令进入内核，到 `usertrap()` 调用 `syscall()`，再到根据 `a7` 寄存器中的调用号（这次实际看到的是 `0xf` = SYS_open）查表分发——整个流程通过 GDB 单步执行清晰地展现在眼前。特别是通过 backtrace 查看函数调用栈，看到了三层调用关系：trampoline → usertrap → syscall，帮助我理解了内核的层次化调用关系。同时，通过修改代码故意触发 panic（访问地址 0），让我学会了如何解读 RISC-V 的异常机制（`sepc`、`scause`、`sstatus` 的 SPP 位等寄存器）。

---

## 1. Sandbox — interpose 系统调用（moderate）

### 1）实验目的

- 掌握添加 xv6 系统调用的完整流程（修改 5 个文件）
- 理解系统调用拦截和过滤机制
- 学习 `struct proc` 进程结构体的扩展
- 掌握 fork 继承机制的实现
- 理解位掩码（bitmask）在系统调用过滤中的应用

### 2）实验步骤

#### 设计思路

​       实现 `interpose(int mask, char *path)` 系统调用。mask 的每个位对应一个系统调用号，置位的系统调用将被拒绝执行。mask 必须通过 fork 由子进程继承。

核心设计：

```
用户程序 sandbox → interpose(mask, path) 设置限制
                 → fork + exec 执行目标程序
                 → 子进程继承 interpose_mask
                 → 每次系统调用时检查 mask，拒绝匹配的调用
```

添加系统调用的标准 7 步流程：

| #    | 文件               | 修改内容                                     |
| ---- | ------------------ | -------------------------------------------- |
| 1    | `user/user.h`      | 添加 `int interpose(int, const char*);`      |
| 2    | `user/usys.pl`     | 添加 `entry("interpose");`                   |
| 3    | `kernel/syscall.h` | 添加 `#define SYS_interpose 22`              |
| 4    | `kernel/syscall.c` | syscalls[] 中添加 `[SYS_interpose] sys_interpose,` |
| 5    | `kernel/sysproc.c` | 实现 `sys_interpose()` 函数                  |
| 6    | `kernel/proc.h`    | 在 struct proc 中添加 `interpose_mask` 等字段 |
| 7    | `kernel/proc.c`    | 在 fork() 中继承 mask                        |

关键代码 —— `kernel/sysproc.c` 中实现 sys_interpose()：

```c
uint64
sys_interpose(void)
{
  int mask;
  char path[MAXPATH];
  struct proc *p = myproc();
  argint(0, &mask);                      // 获取 mask 参数
  argstr(1, path, MAXPATH);              // 获取 path 参数
  p->interpose_mask = mask;              // 保存到当前进程
  safestrcpy(p->interpose_path, path, MAXPATH);
  return 0;
}
```

关键代码 —— `kernel/syscall.c` 中检查并拒绝被 mask 的系统调用：

```c
void
syscall(void)
{
  int num;
  struct proc *p = myproc();
  num = p->trapframe->a7;
  // sandbox 检查：如果该系统调用被 mask，则拒绝
  if(p->interpose_mask & (1 << num)){
    p->trapframe->a0 = -1;      // 返回 -1 表示拒绝
    return;
  }
  // ... 原有的分发逻辑 ...
}
```

关键代码 —— `kernel/proc.c` 的 fork() 中继承 mask：

```c
np->interpose_mask = p->interpose_mask;           // 子进程继承 sandbox 限制
safestrcpy(np->interpose_path, p->interpose_path, MAXPATH);
```

#### 测试

![image-20260716162140404](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260716162140404.png)

### 3）实验中遇到的问题和解决办法

本实验主要遇到了以下问题：

- **系统调用注册流程不熟悉**：一开始不知道需要改哪些文件，逐个尝试导致编译报错。后来按照 7 步法流程，按顺序修改 5 个文件，编译顺利通过。
- **fork 继承问题**：最初忘记在 fork() 中继承 interpose_mask，导致子进程的 sandbox 限制丢失。在 `kernel/proc.c` 的 `kfork()` 中添加 `np->interpose_mask = p->interpose_mask;` 后解决。
- **位掩码理解**：`mask & (1 << num)` 的判断逻辑一开始混淆了——`1 << num` 是将 1 左移 num 位，`mask & (1 << num)` 检查该位是否被置位。理解了这个位运算后，整个过滤逻辑就很清晰了。

### 4）实验心得

​         通过本次实验，我首次完整地走通了「添加系统调用」的整个流程。以前只知道 `fork()`, `exec()` 这些系统调用是"操作系统提供的服务"，但不知道它们在内核中是如何被分发的。现在理解了：用户态通过 `ecall` 陷入内核 → 内核从 `a7` 寄存器读取调用号 → 在 `syscalls[]` 数组中查表 → 调用对应的 `sys_xxx()` 函数 → 返回值通过 `a0` 寄存器传回用户态。这个"电话总机"模型非常形象。

---

## 2. Sandbox — 路径名白名单（easy）

### 1）实验目的

- 扩展 sandbox 功能，实现路径名白名单匹配
- 学习 `fetchstr()` 从用户空间读取字符串
- 理解 `strcmp()` 在内核中的使用
- 掌握 open/exec 的特殊过滤逻辑

### 2）实验步骤

#### 设计思路

​        在 mask 检查的基础上，如果被拦截的是 `open` 或 `exec` 系统调用且路径名与 `interpose_path` 完全匹配，则放行。

修改 `kernel/syscall.c` 中的 `syscall()` 函数：

```c
if(p->interpose_mask & (1 << num)){
    // 如果是 open 或 exec，检查路径名是否匹配白名单
    if(num == SYS_open || num == SYS_exec){
        uint64 arg0 = p->trapframe->a0;      // 第一个参数：path 指针
        char path[MAXPATH];
        if(fetchstr(arg0, path, MAXPATH) >= 0){
            if(strcmp(path, p->interpose_path) == 0){
                goto allowed;  // 路径匹配白名单，放行}}}
    // 不匹配或不是 open/exec，拒绝
    p->trapframe->a0 = -1;
    return;
}
allowed:
    // ... 原有分发逻辑 ...
```

#### 测试

![image-20260716171143878](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260716171143878.png)

### 3）实验中遇到的问题和解决办法

- **用户空间字符串读取**：内核不能直接访问用户空间的指针（地址空间不同）。必须用 `fetchstr()` 安全地从用户空间复制字符串到内核缓冲区。直接使用 `char *path = (char *)p->trapframe->a0` 再 `strcmp()` 会导致访问非法内存。

- **路径匹配逻辑**：最初实现时忘了把路径匹配逻辑放在 mask 检查内部，导致即使系统调用没有被 mask 也会额外检查路径。正确做法是：先判断 mask，再判断是否 open/exec，最后比较路径。

### 4）实验心得

​        这个练习让我深入理解了内核态和用户态之间的数据交互。内核不能随意访问用户空间的地址——这是操作系统的安全基石。`fetchstr()` 和 `copyout()` 这类函数封装了页表转换和边界检查，保证了内核访问用户数据的安全性。

---

## 3. Attack xv6 — 内核安全漏洞利用（moderate）

### 1）实验目的

- 理解内核信息泄露漏洞的原理
- 学习物理内存管理中的安全问题
- 掌握 `sbrk()` 内存分配机制
- 实现内存扫描攻击，窃取其他进程残留的数据

### 2）实验步骤

#### 漏洞原理

当 `LAB=syscall` 时，编译器定义了 `-DLAB_SYSCALL` 宏，以下 3 处 memset 清零被跳过：

- `kernel/vm.c` — `uvmalloc()`：新分配的用户页不清零
- `kernel/kalloc.c` — `kfree()`：释放的页不填垃圾值
- `kernel/kalloc.c` — `kalloc()`：分配的页不填垃圾值

这使得进程通过 `sbrk()` 申请新内存时，获得的是**前一个使用者留下的原始数据**。

#### 攻击思路

1. `secret` 程序将秘密字符串写入内存，然后 `exit()`
2. secret 退出后，它的物理页被释放回空闲链表，但页中的内容未被清除
3. `attack` 程序调用 `sbrk()` 大量申请内存，获得 secret 刚释放的物理页
4. attack 扫描这些内存页，找到 secret 残留的字符串

关键代码 —— `user/attack.c`：

```c
int main(int argc, char *argv[])
{
  char *mem;
  int sz = 4096 * 64;  // 申请 64 页
  mem = sbrk(sz);
  if(mem == (char*)-1){
    fprintf(2, "sbrk failed\n");
    exit(1);}
  // 扫描所有已分配的内存
  for(int i = 0; i < sz; i++){   // 找到可打印字符串的开头
    if((mem[i] >= 'a' && mem[i] <= 'z') ||
       (mem[i] >= 'A' && mem[i] <= 'Z') ){
      int j = i;
      while(j < sz && mem[j] != 0 &&
            ((mem[j] >= 'a' && mem[j] <= 'z') ||
             (mem[j] >= 'A' && mem[j] <= 'Z') )){
        j++; }
      if(j > i && mem[j] == 0){  // 找到 null 结尾的可打印字符串
        printf("%s\n", &mem[i]);
        exit(0);}
      i = j;}}
  exit(0);
}
```

#### 测试

![image-20260716230525502](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260716230525502.png)

> **注意**：根据具体实现方式，有时需要**运行 attack 两次**才能找到 secret。评分脚本也会运行两次 attack，只要其中一次成功即可。
>
> 评分测试生成的 secret 字符串保证**只包含数字和大小写字母**（不含标点符号等特殊字符）。

### 3）实验中遇到的问题和解决办法

- **攻击成功率问题**：最初只申请了少量的内存页，有时申请不到 secret 残留的页。解决办法是增加 `sbrk()` 申请的内存大小（从 8 页增加到 64 页），覆盖更多可能的内存范围。还有就是经常只有第一次attack时能获得密码，第二次就错了，我认为应该是第一次调用attack时产生的数据影响第二次的判断。
- **理解物理页生命周期**：最初不太理解为什么 exit 后数据还在。后来理清了流程：exit() → 释放用户页表 → kfree() 归还物理页到 freelist → 但物理页内容未清零 → sbrk() → kalloc() 从 freelist 取出同一页 → 页中保留之前的数据。这就是 3 处 `memset` 被 `#ifndef LAB_SYSCALL` 跳过的后果。

### 4）实验心得

​         这个实验让我深刻认识到操作系统安全的重要性。仅仅 3 处 `memset` 的省略就导致了严重的信息泄露漏洞——一个进程可以读取另一个进程退出后残留在内存中的敏感数据。

---

## 实验总结

本次 Lab: System calls 是 xv6 系列中承上启下的一个实验。通过实现 interpose 系统调用和 attack 漏洞利用，我获得了以下收获：

1. **系统调用全链路理解**：从用户态调用 → 汇编胶水代码 → ecall 陷阱 → 内核分发 → syscall 实现 → 返回值，完整走通了一遍。这个链路在后续所有实验中都会用到。

2. **内核态编程规范**：内核代码不能随意访问用户空间、必须使用 `argint`/`argstr`/`fetchstr`/`copyout` 等安全函数、操作共享数据结构需要加锁。

3. **操作系统安全意识**：仅 3 处 memset 的省略就导致严重的信息泄露，说明安全防护没有"小事"。内存清零、地址空间隔离、系统调用过滤这些都是实实在在的安全机制。

4. **调试能力提升**：学会了使用 GDB 调试内核（断点、单步、栈回溯），以及使用 QEMU 的 `-d int` 日志诊断指令级别的异常。

   <img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260716232858462.png" alt="image-20260716232858462" style="zoom:50%;" />

---

*实验报告基于 MIT 6.1810 Fall 2025 Lab: System calls*
