# Lab: System calls — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/syscall.html
> **实验目的**: 深入理解 xv6 系统调用的完整实现链路，掌握内核态编程，学会在内核中收集系统信息并返回给用户态。

---

## 实验概述

本实验是 xv6 系列的第二个实验，包含 **2 个需要实现的系统调用**：

| 序号 | 练习 | 难度 | 涉及的知识点 |
|------|------|------|-------------|
| 1 | `trace` | moderate | 系统调用拦截、进程属性、fork 继承、syscall 分发机制 |
| 2 | `sysinfo` | moderate | 内核数据收集、物理内存遍历、copyout 内核→用户拷贝 |

---

## 实验准备

```bash
$ git checkout syscall    # 切换到 syscall 分支
$ make qemu               # 编译运行
$ ./grade-lab-syscall trace      # 单独测 trace
$ ./grade-lab-syscall sysinfotest  # 单独测 sysinfo
$ make grade               # 全部测试
```

---

## 1. trace（moderate）— 🔰 入门详解

> 这是你第一次修改 xv6 内核代码。下面会用「手把手」的方式带你了解添加一个系统调用的完整流程。
> 把 trace 做出来之后，sysinfo 的套路完全一样，只是业务逻辑不同。

---

### 前置知识速成

在动手之前，先花 10 分钟理解下面几个概念，不然看内核代码会一头雾水。

---

#### 📦 概念 1：添加一个系统调用要改哪些文件？

一个系统调用从用户程序到内核执行，需要经过 **5 个文件**。这个清单要记住，后面每个实验都会用到：

```
用户态                          │  内核态
                                │
user/user.h        ← 声明函数原型  │
user/usys.pl       ← 生成汇编胶水  │
                                │
────── ecall 指令（CPU 切换特权级）──────
                                │
kernel/syscall.h   ← 分配系统调用号 │
kernel/syscall.c   ← 分发中心 + 函数表 │
kernel/sysproc.c   ← 真正实现（进程类）│
kernel/sysfile.c   ← 真正实现（文件类）│
```

**看一眼 `user/usys.pl`（自动生成的胶水代码）**：

```perl
# user/usys.pl — 每个 entry 生成一段汇编
sub entry {
    my $name = shift;
    print ".global $name\n";
    print "${name}:\n";
    print " li a7, SYS_${name}\n";   # 把系统调用号放进 a7 寄存器
    print " ecall\n";                 # 触发陷阱，切换进内核
    print " ret\n";
}
```

**看一眼 `kernel/syscall.c` 中的分发中心**：

```c
// syscalls 数组：系统调用号 → 函数指针的映射表
static uint64 (*syscalls[])(void) = {
[SYS_fork]    sys_fork,
[SYS_exit]    sys_exit,
[SYS_wait]    sys_wait,
[SYS_read]    sys_read,
// ... 你的新调用加在这里
};

void
syscall(void)
{
  int num;
  struct proc *p = myproc();
  num = p->trapframe->a7;          // 从 a7 取出调用号
  if(num > 0 && num < NELEM(syscalls) && syscalls[num]) {
    p->trapframe->a0 = syscalls[num]();  // 调用对应函数，返回值放 a0
  } else {
    printf("%d %s: unknown sys call %d\n", p->pid, p->name, num);
    p->trapframe->a0 = -1;
  }
}
```

看到没？内核就像一个「电话总机」：用户拨号（`a7`=系统调用号），总机查表（`syscalls[]`），转接到对应部门（`sys_xxx()`），返回值放回 `a0`。

---

#### 📦 概念 2：`struct proc` — 进程的"身份证"

每个进程在内核中都有一个 `struct proc` 结构体，记录了这个进程的所有信息。它定义在 `kernel/proc.h` 中：

```c
struct proc {
  struct spinlock lock;
  enum procstate state;        // 进程状态：RUNNING, SLEEPING, ...
  struct proc *parent;         // 父进程
  uint64 kstack;               // 内核栈
  uint64 sz;                   // 进程内存大小
  pagetable_t pagetable;       // 用户页表
  struct trapframe *trapframe; // 陷阱帧（保存用户态寄存器）
  int pid;                     // 进程 ID
  char name[16];               // 进程名
  // ... 还有很多字段
};
```

**trace 的核心思路**：给 `struct proc` 加一个新字段 `trace_mask`，记录这个进程要跟踪哪些系统调用。当进程调用 `fork()` 时，子进程继承这个字段。

---

#### 📦 概念 3：`argint()` / `argaddr()` — 内核怎么拿到用户传来的参数？

系统调用的参数是用户程序通过寄存器传进来的，内核通过专用函数从 trapframe 中提取：

```c
argint(0, &n);       // 获取第 0 个参数，int 类型
argaddr(1, &addr);   // 获取第 1 个参数，指针类型
argstr(0, buf, max); // 获取第 0 个参数，字符串类型
```

这些函数定义在 `kernel/syscall.c` 中，你直接用就行。参数编号从 0 开始，按顺序对应 C 函数的参数。

看一眼 `argint` 的实现（不需要深究）：
```c
// 从 trapframe 中取第 n 个 int 参数
static int
argint(int n, int *ip)
{
  *ip = argraw(n);   // argraw 直接从 trapframe->a0~a7 读取
  return 0;
}
```

---

#### 📦 概念 4：trace 的工作原理 — 位掩码

trace 使用**位掩码**来决定跟踪哪些系统调用，每个系统调用占用一个 bit：

```
系统调用号：     0     1     2     3     4     5    ...
                fork  exit  wait  pipe  read  write ...

trace_mask:
  bit 0 = 1  →  跟踪 fork
  bit 1 = 0  →  不跟踪 exit
  bit 4 = 1  →  跟踪 read
  ...

判断是否跟踪：if (trace_mask & (1 << syscall_number))
```

例如：`trace 32 grep hello README`
- `32` = `1 << 5` = 只跟踪 5 号系统调用（read）
- 当 `syscall()` 分发时，检查 `p->trace_mask & (1 << 5)` 是否为真

---

### 🏗️ 动手写代码

好了，概念讲完了。我们需要做的事：

> **需求**：`trace <mask> <command>` → 执行 command，打印出该进程及其子进程调用的所有被 mask 匹配的系统调用。
> 格式：`<pid>: syscall <name> -> <return_value>`

---

#### 步骤 1：给进程结构体添加 `trace_mask` 字段

编辑 `kernel/proc.h`，在 `struct proc` 中添加一行：

```c
struct proc {
  // ... 原有字段 ...
  char name[16];               // 进程名
  int trace_mask;              // ← 添加这一行！trace 系统调用的掩码
};
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `int trace_mask;` | 新增字段，记录要跟踪的系统调用掩码。初始值 0 表示不跟踪任何调用 |

---

#### 步骤 2：实现 `sys_trace()` — 设置掩码

编辑 `kernel/sysproc.c`（进程相关的系统调用都在这里实现），添加：

```c
uint64
sys_trace(void)
{
  int mask;
  argint(0, &mask);              // 获取第一个参数（trace 的 mask）
  myproc()->trace_mask = mask;   // 把掩码存到当前进程的 trace_mask 中
  return 0;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `argint(0, &mask)` | 从用户态获取 trace 的第一个参数（掩码值），存到 `mask` |
| `myproc()` | 返回指向当前正在运行的进程结构体的指针 |
| `myproc()->trace_mask = mask` | 把掩码写入当前进程的 `trace_mask` 字段 |
| `return 0` | 系统调用返回值，0 表示成功 |

核心代码就 **2 行**：取参数 → 存到进程。

---

#### 步骤 3：在 `fork()` 中继承 `trace_mask`

编辑 `kernel/proc.c`，在 `fork()` 函数中找到子进程复制父进程属性的位置，添加：

```c
int
fork(void)
{
  // ... 前面的代码 ...
  np->state = RUNNABLE;

  // 子进程继承父进程的 trace_mask
  np->trace_mask = p->trace_mask;  // ← 添加这一行！

  release(&np->lock);
  return pid;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `np->trace_mask = p->trace_mask` | 子进程 `np` 继承父进程 `p` 的 trace_mask。这样 trace 命令启动的子进程（通过 exec）也会被跟踪 |

> **为什么需要继承？** `trace 32 grep hello README` 的实际执行流程是：shell fork → 子进程设置 trace_mask → 子进程 exec(grep)。如果没有 fork 继承，exec 之后 trace_mask 仍然保留，所以这一步其实是兜底——确保即使不 exec 的 fork 子进程也能继承。

---

#### 步骤 4：修改 `syscall()` 分发函数 — 打印跟踪信息

编辑 `kernel/syscall.c`。

**4a. 先添加系统调用名称数组**（放在 `syscalls[]` 数组旁边）：

```c
// 系统调用名称数组，索引必须和 syscalls[] 一致
static char *syscall_names[] = {
[SYS_fork]    "fork",
[SYS_exit]    "exit",
[SYS_wait]    "wait",
[SYS_pipe]    "pipe",
[SYS_read]    "read",
[SYS_kill]    "kill",
[SYS_exec]    "exec",
[SYS_fstat]   "fstat",
[SYS_chdir]   "chdir",
[SYS_dup]     "dup",
[SYS_getpid]  "getpid",
[SYS_sbrk]    "sbrk",
[SYS_sleep]   "sleep",
[SYS_uptime]  "uptime",
[SYS_open]    "open",
[SYS_write]   "write",
[SYS_mknod]   "mknod",
[SYS_unlink]  "unlink",
[SYS_link]    "link",
[SYS_mkdir]   "mkdir",
[SYS_close]   "close",
[SYS_trace]   "trace",     // ← 你自己的!
[SYS_sysinfo] "sysinfo",   // ← 下一个练习的
};
```

**4b. 然后在 `syscall()` 函数末尾添加 trace 逻辑**：

```c
void
syscall(void)
{
  int num;
  struct proc *p = myproc();

  num = p->trapframe->a7;
  if(num > 0 && num < NELEM(syscalls) && syscalls[num]) {
    // 调用系统调用，返回值存入 a0
    p->trapframe->a0 = syscalls[num]();

    // ← 在下面添加 trace 逻辑
    if(p->trace_mask & (1 << num)){
      printf("%d: syscall %s -> %d\n",
             p->pid, syscall_names[num], p->trapframe->a0);
    }
  } else {
    printf("%d %s: unknown sys call %d\n",
            p->pid, p->name, num);
    p->trapframe->a0 = -1;
  }
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `if(p->trace_mask & (1 << num))` | 位运算检查：该调用号对应的 bit 是否在掩码中置位 |
| `printf("%d: syscall %s -> %d\n", ...)` | 按格式打印：`PID: syscall 名字 -> 返回值` |
| `p->pid` | 当前进程 ID |
| `syscall_names[num]` | 根据调用号从名称数组中取出名字 |
| `p->trapframe->a0` | 系统调用的返回值 |

> **注意**：trace 逻辑放在 `syscalls[num]()` 执行**之后**，这样才能拿到返回值。放在之前的话返回值永远是未定义值。

---

#### 步骤 5：注册系统调用 — 改 5 个文件

这是添加系统调用的标准流程，以后每个实验都会用到：

| # | 文件 | 修改内容 |
|---|------|----------|
| 1 | `user/user.h` | 添加 `int trace(int);` |
| 2 | `user/usys.pl` | 添加 `entry("trace");` |
| 3 | `kernel/syscall.h` | 添加 `#define SYS_trace 22` |
| 4 | `kernel/syscall.c` | 在 `syscalls[]` 中添加 `[SYS_trace] sys_trace,` |
| 5 | `kernel/syscall.c` | 声明 `extern uint64 sys_trace(void);`（或在文件开头已有声明区域） |

**逐个操作**：

编辑 `user/user.h`，在系统调用声明区域添加：
```c
int trace(int);    // ← 声明 trace 系统调用
```

编辑 `user/usys.pl`，在 entry 列表中添加：
```perl
entry("trace");    # ← 生成 trace 的汇编胶水代码
```

编辑 `kernel/syscall.h`，添加系统调用号：
```c
#define SYS_trace 22    // ← 分配 22 号给 trace
```

编辑 `kernel/syscall.c`，在 `syscalls[]` 数组中添加映射：
```c
static uint64 (*syscalls[])(void) = {
// ... 前面已有 ...
[SYS_close]   sys_close,
[SYS_trace]   sys_trace,     // ← 添加这一行！
};
```

---

#### 步骤 6：编译运行

```bash
$ make qemu
```

在 xv6 shell 中测试：

```
$ trace 32 grep hello README
3: syscall read -> 1023
3: syscall read -> 966
3: syscall read -> 70
3: syscall read -> 0
$
```

- `32` = `1 << 5`，只跟踪 read（5 号系统调用）
- 输出显示进程 3 调用了 4 次 read

测试跟踪所有系统调用：

```
$ trace 2147483647 echo hi
4: syscall trace -> 0
4: syscall exec -> 0
4: syscall write -> 3
$
```

- `2147483647` = `0x7FFFFFFF`，几乎覆盖所有 31 位以内的调用号
- 可以看到 exec 和 write 都被跟踪了

---

#### 步骤 7：评分测试

```bash
$ ./grade-lab-syscall trace
```

| 测试 | 说明 |
|------|------|
| trace children | 检查子进程是否继承了 trace_mask |
| trace exec | 检查 exec 后 trace 是否继续生效 |
| trace usertests | 在 usertests 中验证 trace 不影响正常功能 |

---

### 📋 方法论总结

**添加系统调用的通用 7 步法**：

```
1. 在 user/user.h 中声明系统调用
2. 在 user/usys.pl 中添加 entry
3. 在 kernel/syscall.h 中定义系统调用号
4. 在 kernel/syscall.c 的 syscalls[] 表中添加映射
5. 在 kernel/sysproc.c（或 sysfile.c）中实现函数
6. 如果需要记录信息，在 kernel/proc.h 的 struct proc 中加字段
7. make qemu → 手动测试 → ./grade-lab-xxx → 通过
```

**sysinfo 的套路完全一样**，只是步骤 5 的实现逻辑不同。你现在已经掌握了方法，可以直接去做了。

---

## 2. sysinfo（moderate）— 🔰 入门详解

> 这个练习的方法论和 trace 一样：注册系统调用 → 实现内核逻辑 → 用 copyout 返回数据给用户。
> 新知识点只有一个：**copyout**，内核态怎么安全地把数据传给用户态。

---

### 前置知识速成

---

#### 📦 概念 1：`copyout()` — 内核→用户的桥梁

内核不能直接往用户空间地址写数据（两个地址空间不同，直接写要么 crash 要么安全漏洞），必须通过 `copyout()` 中转：

```c
// 原型（kernel/vm.c）
int copyout(pagetable_t pagetable, uint64 dstva, char *src, uint64 len);
```

**参数解释**：

| 参数 | 含义 |
|------|------|
| `pagetable` | 用户进程的页表（内核用它在用户虚拟地址空间中找到正确的物理页） |
| `dstva` | 目标地址（用户态传进来的指针，如 `struct sysinfo *info`） |
| `src` | 源地址（内核中的数据结构） |
| `len` | 要复制的字节数 |

**一个生活中的比喻**：
- 你（内核）要把一本书（数据）给朋友（用户进程）
- 你不能直接把书放他家书架上（不能直接写用户态地址）
- 你得先问他家的地址（`dstva`），然后通过邮局（`copyout` + `pagetable`）寄过去
- 邮局知道怎么把"虚拟地址"（书架位置）翻译成"物理地址"（实际放哪）

看一眼 `copyout` 的实现（不用深究，知道它做什么就行）：
```c
int
copyout(pagetable_t pagetable, uint64 dstva, char *src, uint64 len)
{
  uint64 n, va0, pa0;
  while(len > 0){
    va0 = PGROUNDDOWN(dstva);
    pa0 = walkaddr(pagetable, va0);  // 走页表找到物理地址
    if(pa0 == 0) return -1;
    n = PGSIZE - (dstva - va0);
    if(n > len) n = len;
    memmove((void *)(pa0 + (dstva - va0)), src, n);  // 真正复制
    len -= n;
    src += n;
    dstva = va0 + PGSIZE;
  }
  return 0;
}
```

核心逻辑：走页表找到用户虚拟地址对应的物理地址 → memmove 复制 → 跨页时分段处理。

---

#### 📦 概念 2：遍历内核空闲内存链表

xv6 的空闲物理页用链表管理。你能看到 `kernel/kalloc.c` 中有：

```c
struct run {
  struct run *next;
};
struct {
  struct spinlock lock;
  struct run *freelist;   // ← 空闲页链表头
} kmem;
```

要统计空闲内存，就是遍历 `freelist`，每经过一个节点 +4096 字节：

```
freelist → [page1] → [page2] → [page3] → NULL
           4096B      4096B      4096B  = 共 12288 字节空闲
```

**看一眼 `kalloc()` 是怎么从链表取页的**：
```c
void *kalloc(void)
{
  struct run *r;
  acquire(&kmem.lock);
  r = kmem.freelist;
  if(r) kmem.freelist = r->next;  // 从链表头取走一页
  release(&kmem.lock);
  if(r) memset((char*)r, 5, PGSIZE);
  return (void*)r;
}
```

我们不需要修改 `kalloc`，只需要写一个类似的函数**遍历链表但不动它**，只统计节点数量。

---

#### 📦 概念 3：遍历内核进程表

xv6 的进程表是一个固定大小的数组：

```c
// kernel/proc.c
struct proc proc[NPROC];   // NPROC = 64
```

每个槽位的 `state` 字段标记是否在用：

```c
enum procstate { UNUSED, USED, SLEEPING, RUNNABLE, RUNNING, ZOMBIE };
```

遍历进程表 = 从 `proc[0]` 到 `proc[63]`，数 `state != UNUSED` 的个数。

---

### 🏗️ 动手写代码

> **需求**：实现 `sysinfo(struct sysinfo *info)`，填充 `info->freemem`（空闲内存字节数）和 `info->nproc`（活跃进程数）。

---

#### 步骤 1：定义 `struct sysinfo`

编辑 `kernel/sysinfo.h`（如果文件不存在就创建）：

```c
// kernel/sysinfo.h
struct sysinfo {
  uint64 freemem;   // 空闲内存，单位：字节
  uint64 nproc;     // 状态不是 UNUSED 的进程数量
};
```

---

#### 步骤 2：实现 `count_free_mem()` — 遍历空闲链表

编辑 `kernel/kalloc.c`，添加函数：

```c
uint64
count_free_mem(void)
{
  uint64 bytes = 0;
  struct run *r;

  acquire(&kmem.lock);        // 遍历链表要加锁
  r = kmem.freelist;
  while(r){
    bytes += PGSIZE;          // 每个节点 = 一页 = 4096 字节
    r = r->next;
  }
  release(&kmem.lock);

  return bytes;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `acquire(&kmem.lock)` | 获取空闲链表锁，防止遍历时其他 CPU 在修改链表 |
| `while(r)` | 遍历链表每个节点 |
| `bytes += PGSIZE` | `PGSIZE = 4096`，每页 4096 字节 |
| `r = r->next` | 移到下一个空闲页 |
| `release(&kmem.lock)` | 释放锁 |

---

#### 步骤 3：实现 `count_processes()` — 遍历进程表

编辑 `kernel/proc.c`，添加函数：

```c
uint64
count_processes(void)
{
  uint64 count = 0;
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);           // 读取 state 需要持有进程锁
    if(p->state != UNUSED)
      count++;
    release(&p->lock);
  }
  return count;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `for(p = proc; p < &proc[NPROC]; p++)` | 遍历进程表中的 64 个槽位 |
| `acquire(&p->lock)` | 获取进程的锁再读 state（避免读到中间状态） |
| `if(p->state != UNUSED)` | `UNUSED` 表示这个槽位没有被使用 |
| `release(&p->lock)` | 读完立即释放锁 |

---

#### 步骤 4：在 `defs.h` 中声明新函数

编辑 `kernel/defs.h`，让其他文件可以调用这两个函数：

```c
// 在 kalloc.c 相关声明区域添加：
uint64          count_free_mem(void);

// 在 proc.c 相关声明区域添加：
uint64          count_processes(void);
```

---

#### 步骤 5：实现 `sys_sysinfo()` — 收集信息并返回

编辑 `kernel/sysproc.c`（放在 `sys_trace()` 旁边）：

```c
uint64
sys_sysinfo(void)
{
  uint64 addr;                   // 用户传进来的结构体指针
  struct sysinfo info;           // 内核中的临时结构体
  struct proc *p = myproc();

  argaddr(0, &addr);             // 获取第一个参数（指针地址）

  info.freemem = count_free_mem();   // 统计空闲内存
  info.nproc = count_processes();    // 统计进程数

  // 把内核中的 info 复制到用户空间 addr
  if(copyout(p->pagetable, addr, (char *)&info, sizeof(info)) < 0)
    return -1;
  return 0;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `argaddr(0, &addr)` | 获取用户态传来的 `struct sysinfo *` 指针 |
| `struct sysinfo info` | 在内核栈上创建临时结构体 |
| `info.freemem = count_free_mem()` | 调用我们刚写的函数，统计空闲内存 |
| `info.nproc = count_processes()` | 调用刚写的函数，统计活跃进程数 |
| `copyout(..., addr, ..., sizeof(info))` | **关键步骤**：把内核中的数据安全地复制到用户空间地址 |
| `p->pagetable` | 当前进程的页表，copyout 用它来做虚拟地址→物理地址翻译 |
| `return -1` | copyout 返回负值表示失败（如地址非法），返回 -1 告知用户 |

---

#### 步骤 6：注册系统调用（和 trace 一样的 5 步）

| # | 文件 | 修改 |
|---|------|------|
| 1 | `user/user.h` | 添加结构体声明 `struct sysinfo;` 和 `int sysinfo(struct sysinfo *);` |
| 2 | `user/usys.pl` | 添加 `entry("sysinfo");` |
| 3 | `kernel/syscall.h` | 添加 `#define SYS_sysinfo 23` |
| 4 | `kernel/syscall.c` | `syscalls[]` 中添加 `[SYS_sysinfo] sys_sysinfo,` |
| 5 | `kernel/syscall.c` | 声明 `extern uint64 sys_sysinfo(void);` |

---

#### 步骤 7：编译运行

```bash
$ make qemu
```

在 xv6 shell 中运行测试程序：

```
$ sysinfotest
sysinfotest: start
sysinfotest: OK
$
```

如果看到 `OK`，说明实现正确！

---

#### 步骤 8：评分测试

```bash
$ ./grade-lab-syscall sysinfotest
```

| 测试 | 说明 |
|------|------|
| sysinfotest | 检查 freemem 和 nproc 是否正确，以及 copyout 是否正常工作 |

---

### 📋 方法论总结

**内核数据收集类系统调用的通用套路**：

```
1. 用户传入一个指针（argaddr 获取）
2. 内核收集数据（遍历数据结构，注意加锁）
3. 用 copyout 把数据安全传给用户空间
4. 注意：永远不要直接 *(用户指针) = 值，必须用 copyout/copyin
```

这个套路在后面的实验（pgaccess、sysinfo 等）中会反复出现。

---

## 提交

```bash
$ make grade      # 确保所有测试通过
$ make zipball    # 生成 lab.zip 提交文件
```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: System calls*
