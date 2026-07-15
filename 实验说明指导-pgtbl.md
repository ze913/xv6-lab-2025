# Lab: Page tables — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/pgtbl.html
> **实验目的**: 深入理解 RISC-V 三级页表机制，通过共享内核只读页面加速系统调用，以及递归遍历打印整个页表结构。

---

## 实验概述

本实验是 xv6 系列第三个实验，包含 **2 个必做练习**（+ 2 个可选挑战）：

| 序号 | 练习 | 难度 | 涉及的知识点 |
|------|------|------|-------------|
| 1 | Speed up system calls | easy | 内核页表映射、共享只读内存、mappages |
| 2 | Print a page table | easy | 三级页表递归遍历、PTE 标志位 |
| 3 | Use superpages（可选） | hard | 2MB 大页分配 |
| 4 | Detecting accessed pages（可选） | hard | PTE_A 访问位 |

---

## 实验准备

```bash
$ git checkout pgtbl
$ make qemu
$ ./grade-lab-pgtbl pgtbltest
$ make grade
```

---

## 前置知识速成（两个练习通用）

在动手之前，必须理解 RISC-V 的三级页表。这是操作系统中最核心的数据结构。

---

#### 📦 概念 1：页表是什么？—— 虚拟地址 → 物理地址的字典

每个进程都有自己独立的"地址空间"（虚拟地址），页表就是翻译这些虚拟地址到真实物理地址的"字典"：

```
用户程序看到：         页表翻译后：        真实的物理内存：
0x0000                     ↓               ┌──────────┐
0x1000  ─────────────→  0x87650000 ──────→  │  物理页    │
0x2000  ─────────────→  0x87651000 ──────→  │  物理页    │
...                                         └──────────┘
```

**为什么要这样？**
1. 隔离：进程 A 的地址 0x1000 和进程 B 的地址 0x1000 映射到不同物理页，互不干扰
2. 灵活：可以为不同页面设置不同权限（只读/可写/可执行）
3. 高效：配合硬件 MMU（内存管理单元）做高速翻译

---

#### 📦 概念 2：RISC-V Sv39 三级页表结构

在 xv6（RISC-V 64 位）上，虚拟地址用 39 位，页大小 4096 字节（4KB）。39 位虚拟地址被切成 4 段：

```
| 38 .. 30 | 29 .. 21 | 20 .. 12 | 11 .. 0 |
|   VPN[2] |   VPN[1] |   VPN[0] |  offset  |
|   9 位   |   9 位   |   9 位   |  12 位   |
|  L2 索引 |  L1 索引 |  L0 索引 | 页内偏移  |
```

- VPN = Virtual Page Number（虚拟页号），每段 9 位 = 512 个条目
- offset = 页内偏移，12 位 = 4096 字节

翻译过程（硬件自动完成）：

```
VPN[2] ─→ L2 页表[VPN[2]] ─→ 找到 L1 页表的物理地址
                                │
                  VPN[1] ──────→ L1 页表[VPN[1]] ─→ 找到 L0 页表的物理地址
                                                       │
                                         VPN[0] ──────→ L0 页表[VPN[0]] ─→ 数据页物理地址
                                                                              │
                                                     offset ─────────────────→ 页内具体位置
```

**看一眼 `kernel/vm.c` 中的 `walk()` 函数**（页表遍历的核心）：

```c
pte_t *
walk(pagetable_t pagetable, uint64 va, int alloc)
{
  for(int level = 2; level > 0; level--) {
    pte_t *pte = &pagetable[PX(level, va)];    // 取这一级的 PTE
    if(*pte & PTE_V) {
      pagetable = (pagetable_t)PTE2PA(*pte);    // 进入下一级
    } else {
      if(!alloc || (pagetable = (pde_t*)kalloc()) == 0)
        return 0;
      memset(pagetable, 0, PGSIZE);
      *pte = PA2PTE(pagetable) | PTE_V;         // 新建下级页表
    }
  }
  return &pagetable[PX(0, va)];  // 返回最后一级 PTE 的指针
}
```

`walk(pagetable, va, 0)` = 只读遍历，找不到返回 0
`walk(pagetable, va, 1)` = 找不到就分配新的下级页表

---

#### 📦 概念 3：PTE 长什么样？（Page Table Entry）

每个 PTE 是 64 位，结构如下：

```
| 53..10 |  9 |  8 |  7 |  6 |  5 | 4 | 3 | 2 | 1 | 0 |
|  PPN   | RSW| RSW|  D |  A |  G | U | X | W | R | V |
```

看一眼 `kernel/riscv.h` 中的标志位定义：

```c
#define PTE_V (1L << 0)  // Valid — 该 PTE 有效
#define PTE_R (1L << 1)  // Read  — 可读
#define PTE_W (1L << 2)  // Write — 可写
#define PTE_X (1L << 3)  // eXecute — 可执行
#define PTE_U (1L << 4)  // User   — 用户态可访问
// PTE_G (1L << 5)  // Global，xv6 不用
// PTE_A (1L << 6)  // Accessed，硬件自动设置
// PTE_D (1L << 7)  // Dirty，硬件自动设置

// 把物理地址 → PTE 格式：
#define PA2PTE(pa) ((((uint64)pa) >> 12) << 10)
// 从 PTE 提取物理地址：
#define PTE2PA(pte) (((pte) >> 10) << 12)
// 只取低 10 位（标志位）：
#define PTE_FLAGS(pte) ((pte) & 0x3FF)
```

**最重要的规则**：
- V=1 且 R=W=X=0 → 这不是叶子节点，是指向**下级页表**的指针
- V=1 且 R/W/X 至少一个为 1 → 这是**叶子节点**，指向真正的数据页

---

#### 📦 概念 4：`mappages()` — 建立虚拟→物理的映射

```c
// kernel/vm.c
int mappages(pagetable_t pagetable, uint64 va, uint64 size,
             uint64 pa, int perm);
```

| 参数 | 含义 | 示例 |
|------|------|------|
| `pagetable` | 目标页表 | `p->pagetable` |
| `va` | 起始虚拟地址 | `USYSCALL` |
| `size` | 映射大小 | `PGSIZE`（4096） |
| `pa` | 物理地址 | `(uint64)p->usyscall` |
| `perm` | 权限标志 | `PTE_R \| PTE_U`（只读、用户可访问） |

**它做的事情**：每次映射一页（4KB），如果 size > 4KB 就循环调用，直到整个范围映射完毕。

---

#### 📦 概念 5：`uvmunmap()` — 解除映射

```c
void uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free);
```

| 参数 | 含义 |
|------|------|
| `npages` | 解除几页的映射 |
| `do_free` | 1 = 同时释放物理页内存，0 = 只解除映射不释放 |

在 `proc_freepagetable()` 中解除 USYSCALL 映射时用 `do_free=0`（物理页已在 `freeproc()` 中单独释放）。

---

## 1. Speed up system calls（easy）— 🔰 入门详解

> 这个练习让你真正理解「页表映射」的实际应用——在内核和用户之间共享一个只读页面。

---

### 🏗️ 动手写代码

> **需求**：创建一个只读的共享页面，让用户态可以通过直接读内存来获取 PID，而不需要每次都进内核调用 `getpid()` 系统调用。

**为什么需要这个？** `getpid()` 是最频繁的系统调用之一，每次都 `ecall`（用户态→内核态来回切换）开销不小。如果能把 PID 放在一个用户态能读但不能写的内存页上，用户程序直接 `*(int*)USYSCALL` 就拿到了，省了一次陷入内核。

---

#### 步骤 1：定义 USYSCALL 虚拟地址和数据结构

编辑 `kernel/memlayout.h`，在 `TRAPFRAME` 下面添加：

```c
// kernel/memlayout.h
#define USYSCALL (TRAPFRAME - PGSIZE)  // USYSCALL 页紧挨着 TRAPFRAME

struct usyscall {
  int pid;  // 进程的 PID，用户态可直接读
};
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `TRAPFRAME - PGSIZE` | USYSCALL 页位于 trapframe 正下方一页。xv6 用户地址空间的顶部布局是：`TRAMPOLINE → TRAPFRAME → USYSCALL` |
| `struct usyscall { int pid; }` | 共享页的内容结构体。现在只有一个 pid，将来可以加更多字段。 |

用户态虚拟地址空间布局（高地址端）：
```
┌──────────────┐ MAXVA
│  TRAMPOLINE  │  (内核代码 trampoline，用户可执行)
├──────────────┤ TRAMPOLINE - PGSIZE
│  TRAPFRAME   │  (保存用户态寄存器的陷阱帧)
├──────────────┤ TRAPFRAME - PGSIZE
│  USYSCALL    │  (共享只读页——我们要创建的!)
├──────────────┤
│     ...      │
│  用户堆栈     │
│  用户数据     │
│  用户代码     │
└──────────────┘ 0x0
```

---

#### 步骤 2：给进程结构体添加 usyscall 指针

编辑 `kernel/proc.h`，在 `struct proc` 中添加：

```c
struct proc {
  // ... 原有字段 ...
  struct trapframe *trapframe;  // trapframe 的物理地址
  struct usyscall *usyscall;    // ← 添加这一行！USYSCALL 页的物理地址
  // ...
};
```

---

#### 步骤 3：在 `allocproc()` 中分配物理页

编辑 `kernel/proc.c`，在 `allocproc()` 函数中，找到 `trapframe` 分配的代码（作为参考），在它后面添加 USYSCALL 页的分配：

```c
static struct proc*
allocproc(void)
{
  // ... 前面的代码 ...

  // 分配 trapframe 页（已有代码，作为参考）
  if((p->trapframe = (struct trapframe *)kalloc()) == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // ← 在这里添加：分配 USYSCALL 页
  if((p->usyscall = (struct usyscall *)kalloc()) == 0){
    freeproc(p);
    release(&p->lock);
    return 0;
  }
  p->usyscall->pid = p->pid;   // 初始化 PID

  // ... 后面的代码 ...
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `kalloc()` | 分配一页（4096 字节）物理内存，返回 `void*` |
| `(struct usyscall *)` | 类型转换，告诉编译器这一页存的是 `struct usyscall` |
| `p->usyscall->pid = p->pid` | **关键！** 在 fork 返回子进程时、exec 之前，必须初始化 pid。这样即使用户程序不 exec，也能直接读到正确的 pid |
| `freeproc(p)` | 分配失败时的清理（你需要在 freeproc 中也添加 usyscall 的释放） |

---

#### 步骤 4：在 `proc_pagetable()` 中映射到用户页表

编辑 `kernel/proc.c`，在 `proc_pagetable()` 函数末尾（trapframe 映射之后）添加：

```c
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // 创建空页表
  pagetable = uvmcreate();
  if(pagetable == 0) return 0;

  // 映射 TRAMPOLINE（已有）
  if(mappages(pagetable, TRAMPOLINE, PGSIZE,
              (uint64)trampoline, PTE_R | PTE_X) < 0){
    uvmfree(pagetable, 0);
    return 0;
  }

  // 映射 TRAPFRAME（已有）
  if(mappages(pagetable, TRAPFRAME, PGSIZE,
              (uint64)(p->trapframe), PTE_R | PTE_W) < 0){
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  // ← 在这里添加：映射 USYSCALL 页
  //  用户只读、不可写、不可执行
  if(mappages(pagetable, USYSCALL, PGSIZE,
              (uint64)(p->usyscall), PTE_R | PTE_U) < 0){
    uvmunmap(pagetable, TRAPFRAME, 1, 0);
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `USYSCALL` | 虚拟地址（用户态程序通过这个地址读写该页） |
| `(uint64)(p->usyscall)` | 物理地址（`kalloc()` 返回的实际物理内存） |
| `PTE_R \| PTE_U` | 权限：可读（R）+ 用户态可访问（U）。**没有 W（写）**，所以用户程序不能修改 pid |
| 失败清理 | 出错了要 `uvmunmap` 前面已映射的页，保持页表干净 |

---

#### 步骤 5：在 `freeproc()` 和 `proc_freepagetable()` 中清理

编辑 `kernel/proc.c`：

**5a. 在 `freeproc()` 中释放物理页**：

```c
static void
freeproc(struct proc *p)
{
  // ... 原有代码 ...
  if(p->trapframe)
    kfree((void*)p->trapframe);
  p->trapframe = 0;

  // ← 添加这两行
  if(p->usyscall)
    kfree((void*)p->usyscall);
  p->usyscall = 0;

  // ... 后面的代码 ...
}
```

**5b. 在 `proc_freepagetable()` 中解除映射**：

```c
void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmunmap(pagetable, USYSCALL, 1, 0);  // ← 添加这一行！do_free=0，因为物理页已在 freeproc 中释放
  uvmfree(pagetable, sz);
}
```

**逐行解释**：

| 位置 | 操作 | 原因 |
|------|------|------|
| `freeproc()` | `kfree(p->usyscall)` | 释放物理页内存 |
| `proc_freepagetable()` | `uvmunmap(USYSCALL, 1, 0)` | 解除页表映射。`do_free=0` 因为物理页已在上一步释放 |

**顺序很重要**：先在 `freeproc` 中 `kfree` 物理页，再在 `proc_freepagetable` 中 `uvmunmap` 解除映射。反过来会导致 `uvmunmap` 尝试访问已释放的内存。

---

#### 步骤 6：编译运行

```bash
$ make qemu
```

在 xv6 shell 中，自动测试程序会验证 USYSCALL 页的加速效果：

```
$ pgtbltest
ugetpid_test starting
ugetpid_test: OK
```

---

#### 步骤 7：评分测试

```bash
$ ./grade-lab-pgtbl pgtbltest
```

| 测试 | 说明 |
|------|------|
| ugetpid_test | 检查通过 USYSCALL 页直接读 PID 是否和 getpid() 系统调用返回一致 |

---

## 2. Print a page table（easy）— 🔰 入门详解

> 这个练习让你写一个递归函数来可视化三级页表。核心技巧就是模仿 `freewalk()` 的递归结构。

---

### 🏗️ 动手写代码

> **需求**：实现 `vmprint(pagetable)` 函数，按缩进格式打印整个三级页表结构。
> 格式：`..` 表示一层深度，每个非空 PTE 打印索引、PTE 值和物理地址。

**预期输出示例**：
```
page table 0x0000000087f6b000
 ..0: pte 0x0000000021fd9c01 pa 0x0000000087f67000
 .. ..0: pte 0x0000000021fd9801 pa 0x0000000087f66000
 .. .. ..0: pte 0x0000000021fda01b pa 0x0000000087f68000
 .. .. ..1: pte 0x0000000021fd9417 pa 0x0000000087f65000
 ..255: pte 0x0000000021fda801 pa 0x0000000087f6a000
```

---

#### 步骤 1：实现递归辅助函数

编辑 `kernel/vm.c`，在 `freewalk()` 函数附近添加：

```c
// 递归打印页表内容
// level: 当前深度（2=L2顶层, 1=L1中层, 0=L0底层叶子）
static void
_vmprint(pagetable_t pagetable, int level)
{
  for(int i = 0; i < 512; i++){
    pte_t pte = pagetable[i];
    if((pte & PTE_V) == 0)      // 跳过无效 PTE
      continue;

    // 打印缩进：根据 level 决定前面几个 " .."
    // level=2 时不缩进，level=1 时一个 " .."，level=0 时两个 " .."
    for(int j = 0; j < 2 - level; j++)
      printf(" ..");

    uint64 pa = PTE2PA(pte);   // 从 PTE 提取物理地址
    printf("%d: pte %p pa %p\n", i, pte, pa);

    // 判断是否是下级页表（R=W=X=0 且 V=1）
    // 如果是，递归进入
    if((pte & (PTE_R | PTE_W | PTE_X)) == 0){
      uint64 child = PTE2PA(pte);
      _vmprint((pagetable_t)child, level - 1);  // 递归，深度 -1
    }
  }
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `for(int i = 0; i < 512; i++)` | 每级页表固定 512 个条目（2^9） |
| `if((pte & PTE_V) == 0) continue` | V=0 表示该条目无效，跳过 |
| `for(int j = 0; j < 2 - level; j++)` | level=2 时循环 0 次（顶层不缩进），level=1 时 1 次，level=0 时 2 次 |
| `PTE2PA(pte)` | 宏展开：`((pte) >> 10) << 12`，去掉低 10 位标志，恢复真实物理地址 |
| `(pte & (PTE_R\|PTE_W\|PTE_X)) == 0` | **这是判断叶子节点的关键**：R/W/X 全为 0 且 V=1 的 PTE 指向下级页表而非叶子数据页 |
| `_vmprint(child, level - 1)` | 递归进入下级页表 |

---

#### 步骤 2：实现公开接口函数

```c
void
vmprint(pagetable_t pagetable)
{
  printf("page table %p\n", pagetable);
  _vmprint(pagetable, 2);  // 从顶层（level=2）开始递归
}
```

---

#### 步骤 3：在 `defs.h` 中声明

编辑 `kernel/defs.h`，在 vm.c 相关声明区域添加：

```c
void            vmprint(pagetable_t);
```

---

#### 步骤 4：在 `exec.c` 中触发打印

编辑 `kernel/exec.c`，在 `exec()` 函数的 `return argc` 之前添加：

```c
// 只在第一个进程（init）执行时打印一次
if(p->pid == 1)
  vmprint(p->pagetable);
```

---

#### 步骤 5：编译运行

```bash
$ make qemu
```

xv6 启动时会自动打印第一个进程的页表：

```
page table 0x0000000087f6b000
 ..0: pte 0x0000000021fd9c01 pa 0x0000000087f67000
 .. ..0: pte 0x0000000021fd9801 pa 0x0000000087f66000
 .. .. ..0: pte 0x0000000021fda01b pa 0x0000000087f68000
...
```

观察一下前三行，可以看到三级页表的结构：
- 第一行（`..0`）：L2 顶层页表的第 0 项
- 第二行（`.. ..0`）：进入 L1 下级页表，它的第 0 项
- 第三行（`.. .. ..0`）：进入 L0 最底层页表，它的第 0 项是叶子（有 R/W/X 标志）

---

### 📋 方法论总结

**页表相关操作的通用模式**：

```
1. 分配物理页（kalloc）→ 初始化内容
2. 映射到用户页表（mappages）→ 设置合适的权限
3. 在进程生命周期中使用（allocproc → fork → exec → exit）
4. 先释放物理页（freeproc: kfree），再解除映射（proc_freepagetable: uvmunmap）
```

**递归遍历三级页表**：模仿 `freewalk()` 的结构——遍历 512 个 PTE，遇到下级页表就递归进去。

---

## 可选挑战题

### 3. Use superpages（hard）

利用 2MB 大页优化大块内存分配。在 `uvmalloc()` 中当分配空间 ≥ 2MB 且地址对齐时，使用超级页映射。需在 `kalloc.c` 中维护超级页空闲列表。

### 4. Detecting accessed pages（hard）

实现 `pgaccess()` 系统调用。利用 `PTE_A`（Accessed 位，bit 6）来检测页面是否被访问过。遍历页表 PTE 检查 A 位，返回位掩码给用户态。

参考步骤：
1. 在 `kernel/riscv.h` 定义 `#define PTE_A (1L << 6)`
2. 实现 `sys_pgaccess()`：walk 页表 → 检查 PTE_A → 清除 A 位 → 设置 bitmask → copyout 返回
3. 注册系统调用（5 文件修改法）

---

## 提交

```bash
$ make grade
$ make zipball
```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Page tables*
