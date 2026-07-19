# Lab: Page Tables — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/pgtbl.html
> **实验目的**: 深入理解 RISC-V 页表机制，掌握页表遍历、共享内存映射、超级页等虚拟内存管理核心技术。

---

## 实验概述

本实验是 xv6 系列的第三个实验，包含 **4 个练习**：

| 序号 | 练习                              | 难度       | 涉及的知识点                                         |
| ---- | --------------------------------- | ---------- | ---------------------------------------------------- |
| 0    | Inspect a user-process page table | easy       | PTE 权限位分析、用户进程地址空间布局                  |
| 1    | Speed up system calls             | easy       | 共享内存映射、USYSCALL 页、进程生命周期               |
| 2    | Print a page table                | easy       | 递归遍历三级页表、vmprint 实现                        |
| 3    | Use superpages                    | moderate/hard | 2MB 大页分配/释放、superalloc/superfree、demote 降级 |

---

## 实验准备

```bash
$ git fetch
$ git checkout pgtbl
$ make clean
```

启动并测试：

```bash
$ make qemu
$ pgtbltest          # 运行所有测试
$ ./grade-lab-pgtbl   # 评分
```

在开始编码之前，阅读 xv6 书的第 3 章，以及相关源文件：
- `kernel/memlayout.h` — 内存布局
- `kernel/vm.c` — 虚拟内存核心代码
- `kernel/kalloc.c` — 物理内存分配/释放
- `kernel/riscv.h` — PTE 宏定义与 Sv39 地址格式

---

## 0. Inspect a user-process page table（easy）— 分析页表

> 本练习帮助你理解 RISC-V 页表结构，需要分析 `pgtbltest` 中 `print_pgtbl` 的输出，回答问题并写入 `answers-pgtbl.txt`。

---

### 前置知识

#### RISC-V Sv39 页表结构

xv6 使用 Sv39 三级页表方案：

```
63      39 38      30 29      21 20      12 11       0
+----------+----------+----------+----------+----------+
|  signext |   L2     |   L1     |   L0     |  offset  |
|  25 bits |  9 bits  |  9 bits  |  9 bits  | 12 bits  |
+----------+----------+----------+----------+----------+
```

- **L2**（VPN[2]）：顶级索引，每项覆盖 1GB（512 × 2MB）
- **L1**（VPN[1]）：二级索引，每项覆盖 2MB（512 × 4KB）
- **L0**（VPN[0]）：末级索引，每项覆盖 4KB
- **offset**：页内偏移，12 位 = 4KB

#### PTE 权限位（kernel/riscv.h）

| 位   | 宏      | 值     | 含义                          |
| ---- | ------- | ------ | ----------------------------- |
| 0    | PTE_V   | 0x001  | 有效位                        |
| 1    | PTE_R   | 0x002  | 可读                          |
| 2    | PTE_W   | 0x004  | 可写                          |
| 3    | PTE_X   | 0x008  | 可执行                        |
| 4    | PTE_U   | 0x010  | 用户态可访问                  |
| 5    | PTE_G   | 0x020  | 全局映射                      |
| 6    | PTE_A   | 0x040  | 访问位（硬件自动设置）        |
| 7    | PTE_D   | 0x080  | 脏位（硬件自动设置）          |

**关键判断**：`PTE_LEAF(pte) = (pte & PTE_R) | (pte & PTE_W) | (pte & PTE_X)`
- 非零 → 这是叶子 PTE（指向 4KB 数据页或 2MB 超级页）
- 为零 → 这是中间 PTE（指向下一级页表）

#### 用户进程地址空间（从高到低）

```
MAXVA        = 0x4000000000 (256GB)
TRAMPOLINE   = MAXVA - PGSIZE          = 0x3FFFFFF000
TRAPFRAME    = TRAMPOLINE - PGSIZE     = 0x3FFFFFE000
USYSCALL     = TRAPFRAME - PGSIZE      = 0x3FFFFFD000
... (堆、栈、数据、代码) ...
0x0
```

---

### 操作步骤

**第 1 步**：运行 `make qemu`，然后执行 `pgtbltest`：

```
$ pgtbltest
print_pgtbl starting
va 0x0 pte 0x21FC7C5B pa 0x87F1F000 perm 0x5B
va 0x1000 pte 0x21FC705B pa 0x87F1C000 perm 0x5B
va 0x2000 pte 0x21FC6C17 pa 0x87F1B000 perm 0x17
va 0x3000 pte 0x21FC6807 pa 0x87F1A000 perm 0x7
va 0x4000 pte 0x21FC64D7 pa 0x87F19000 perm 0xD7
va 0x5000 pte 0x0 pa 0x0 perm 0x0
...
va 0x3FFFFFD000 pte 0x0 pa 0x0 perm 0x0
va 0x3FFFFFE000 pte 0x21FD00C7 pa 0x87F40000 perm 0xC7
va 0x3FFFFFF000 pte 0x2000244B pa 0x80009000 perm 0x4B
print_pgtbl: OK
```

**第 2 步**：分析每个 PTE 的权限位。以 `perm 0x5B` 为例：

```
0x5B = 0b01011011
bit 0 (V) = 1  → 有效
bit 1 (R) = 1  → 可读
bit 2 (W) = 0  → 不可写
bit 3 (X) = 1  → 可执行
bit 4 (U) = 1  → 用户可访问
bit 6 (D) = 1  → 脏位
→ 这是用户代码页（text），可读可执行不可写
```

---

### 问题列表（含答案）

**Q1: 对于 print_pgtbl 输出中 perm=0x5B 的页表项，解释它的权限位和逻辑内容。**

答：perm=0x5B = PTE_V | PTE_R | PTE_X | PTE_U | PTE_D。这是用户代码段（text）页面，用户态可读、可执行、不可写。这些页面通过 exec() 从 ELF 文件加载，存放进程的机器指令。

**Q2: perm=0x17 的页表项代表什么？（va=0x2000）**

答：perm=0x17 = PTE_V | PTE_R | PTE_W | PTE_U。这是用户数据页（data/bss 起始），用户态可读可写但不可执行（X=0）。与代码段不同，数据段允许写操作。A/D 位未置位是因为该页尚未被硬件访问过（新进程刚 exec 完，数据段还未被实际读写）。

**Q3: perm=0x7 的页表项为何没有 PTE_U 位？（va=0x3000）**

答：perm=0x7 = PTE_V | PTE_R | PTE_W。PTE_U=0 表示用户态不可访问。这是栈守卫页（guard page），xv6 在用户栈下方放置此页并通过 `uvmclear()` 清除 PTE_U，用户程序一旦栈溢出访问到此页就会触发 page fault 被内核杀死。

**Q4: perm=0xD7 的页表项代表什么？（va=0x4000）**

答：perm=0xD7 = PTE_V | PTE_R | PTE_W | PTE_U | PTE_A | PTE_D。与 0x17 的区别在于 A/D 位已被硬件置位，说明此页已被访问和写入过。这是用户栈首页，exec 时已初始化栈内容（argv、argc 等），所以 A/D 位均为 1。

**Q5: perm=0xC7（TRAPFRAME）和 perm=0x4B（TRAMPOLINE）为什么不设置 PTE_U？**

答：两者都不设 PTE_U 是因为它们包含内核敏感数据：
- TRAPFRAME（perm=0xC7）：保存用户寄存器，包含内核栈指针等敏感信息，用户只读也不行
- TRAMPOLINE（perm=0x4B）：内核和用户态切换的蹦床代码，用户态可在此页上执行，但不能读写

---

## 1. Speed up system calls（easy）— USYSCALL 共享内存

> **需求**：在用户地址空间中映射一个只读页 USYSCALL，存储 `struct usyscall { int pid; }`，让 `ugetpid()` 无需陷入内核即可获取 PID。
>
> `ugetpid()` 已在 `user/ulib.c` 中提供，直接读取 `USYSCALL` 地址处的 `struct usyscall`。

---

### 前置知识

#### 设计原理

传统 `getpid()` 需要通过 ecall 陷入内核 → syscall 分发 → sys_getpid() → 返回。每次调用约需几百个 CPU 周期（上下文切换、TLB 刷新等）。USYSCALL 页将 PID 缓存在用户只读页中，`ugetpid()` 直接读取——零内核陷入。

```
用户空间布局（高地址）:
  TRAMPOLINE   ← 蹦床代码
  TRAPFRAME    ← 陷阱帧（保存寄存器）
  USYSCALL     ← [新] 只读共享页（struct usyscall）
  ... 堆 ...
  ... 栈 ...
  ... 数据 / BSS ...
  ... 代码 ...
```

#### 生命周期参考：trapframe

trapframe 页和 USYSCALL 页有相同的管理模式：
1. **allocation**（allocproc）: kalloc() 分配物理页
2. **mapping**（proc_pagetable）: mappages() 映射到虚拟地址
3. **fork inheritance**（kfork）: 子进程需要自己的副本
4. **cleanup**（freeproc / proc_freepagetable）: uvmunmap + kfree 释放

---

### 实现步骤

#### 步骤 1：在 struct proc 中添加 usyscall 指针

编辑 `kernel/proc.h`，在 `struct proc` 中添加：

```c
struct usyscall *usyscall;   // USYSCALL shared page
```

#### 步骤 2：在 allocproc() 中分配物理页

编辑 `kernel/proc.c`，在 `allocproc()` 中（trapframe 分配之后，proc_pagetable 创建之前）：

```c
// Allocate a USYSCALL page
if((p->usyscall = (struct usyscall *)kalloc()) == 0){
  freeproc(p);
  release(&p->lock);
  return 0;
}
p->usyscall->pid = p->pid;
```

#### 步骤 3：在 proc_pagetable() 中映射 USYSCALL

编辑 `kernel/proc.c`，在 `proc_pagetable()` 中（映射 TRAPFRAME 之后）：

```c
// map the USYSCALL page just below the trapframe page
if(mappages(pagetable, USYSCALL, PGSIZE,
            (uint64)(p->usyscall), PTE_R | PTE_U) < 0){
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmfree(pagetable, 0);
  return 0;
}
```

> **权限选择**：`PTE_R | PTE_U` = 用户只读。不设 PTE_W（防止用户篡改 PID），不设 PTE_X（数据页不需要执行）。

#### 步骤 4：在 proc_freepagetable() 中释放

编辑 `kernel/proc.c`，在 `proc_freepagetable()` 中添加：

```c
uvmunmap(pagetable, USYSCALL, 1, 0);  
```

#### 步骤 5：在 freeproc() 中释放物理页

编辑 `kernel/proc.c`，在 `freeproc()` 中（释放 trapframe 之后）：

```c
if(p->usyscall)
  kfree((void*)p->usyscall);
p->usyscall = 0;
```

#### 步骤 6：在 fork() 中处理子进程

编辑 `kernel/proc.c`，在 `kfork()` 中（uvmcopy 之后），确保子进程的 USYSCALL 页有正确的 pid：

```c
np->usyscall->pid = np->pid;
```

> **为什么需要在 fork 中更新 pid？** uvmcopy() 会复制父进程的整个用户地址空间（包括 USYSCALL 页），但子进程有不同的 pid。所以需要在复制后把子进程的 `usyscall->pid` 更新为 `np->pid`。

#### 步骤 7：编译测试

```bash
$ make qemu
$ pgtbltest
ugetpid_test: OK
```

---

### 哪些其他系统调用可以这样加速？

可以在 `struct usyscall` 中扩展更多字段：

```c
struct usyscall {
  int pid;       // 当前进程 PID
  int uptime;    // 系统运行时间（时钟中断次数）
};
```

- **uptime()**：内核在每个时钟中断时更新此字段，`uuptime()` 直接读取而不需要 ecall。这是最高收益的场景——uptime 经常被频繁调用。
- **fstat()** 的部分字段：对已打开的文件，可以将文件大小等只读属性缓存到共享页。但实现更复杂，因为需要处理文件关闭时的失效问题。

**原理**：任何无参数、只读、不包含敏感内核信息的系统调用都可以用此技术。关键约束是数据不能泄露内核地址或其他进程的信息。

---

## 2. Print a page table（easy）— 实现 vmprint()

> **需求**：实现 `vmprint(pagetable_t pagetable)` 函数，递归遍历三级页表，按格式打印所有有效 PTE。
>
> 系统调用 `kpgtbl()` 已经注册（`user/usys.pl` 中的 `entry("kpgtbl")`），它调用 `vmprint()`。

---

### 前置知识

#### 输出格式要求

```
page table 0x0000000087f22000       ← 根页表地址
 ..0x0000000000000000: pte 0x... pa 0x...
 .. ..0x0000000000000000: pte 0x... pa 0x...
 .. .. ..0x0000000000000000: pte 0x... pa 0x...    ← 叶子（L0）
```

- 第一行：`page table <地址>`
- 每个有效 PTE 一行，缩进 ` ..` 表示深度
- 每行格式：`<缩进>va: pte <pte> pa <物理地址>`
- 不打印无效 PTE（PTE_V=0）
- L2 = 第一级，L1 = 第二级，L0 = 第三级（叶子）

#### 关键技术：区分叶子 vs 中间节点

```c
// 叶子判断：设置了 R/W/X 任一位就是叶子
#define PTE_LEAF(pte) (((pte) & PTE_R) | ((pte) & PTE_W) | ((pte) & PTE_X))
```

- `PTE_LEAF(pte) == 0` → 中间节点，指向下级页表，递归进入
- `PTE_LEAF(pte) != 0` → 叶子节点，打印后返回

---

### 实现步骤

#### 步骤 1：实现递归辅助函数

编辑 `kernel/vm.c`，在 `vmprint()` 之前添加辅助函数：

```c
// 递归打印页表，level 控制缩进
// level: 2=L2, 1=L1, 0=L0
static void
vmprint_level(pagetable_t pagetable, int level)
{
  for(int i = 0; i < 512; i++){
    pte_t pte = pagetable[i];
    if((pte & PTE_V) == 0)
      continue;

    // 构造此 PTE 对应的虚拟地址
    uint64 va = 0;
    // L2 VPN[2] 在 bits 30-38
    // L1 VPN[1] 在 bits 21-29
    // L0 VPN[0] 在 bits 12-20
    // 这里用循环累积有点复杂，更好的方式见下方

    // 打印缩进
    for(int d = 2; d >= level; d--)
      printf(" ..");
    // 打印 PTE 行
    printf("%d: pte %p pa %p\n", i, pte, PTE2PA(pte));

    // 如果是中间节点，递归进入下一级
    if(PTE_LEAF(pte) == 0){
      pagetable_t child = (pagetable_t)PTE2PA(pte);
      vmprint_level(child, level - 1);
    }
  }
}
```

#### 步骤 2：实现 vmprint() 入口

编辑 `kernel/vm.c`：

```c
void
vmprint(pagetable_t pagetable)
{
  printf("page table %p\n", pagetable);
  vmprint_level(pagetable, 2);
}
```

#### 步骤 3：正确构造虚拟地址

更好的实现方式是在递归时传递当前的虚拟地址基址：

```c
static void
vmprint_level(pagetable_t pagetable, uint64 va_base, int level)
{
  for(int i = 0; i < 512; i++){
    pte_t pte = pagetable[i];
    if((pte & PTE_V) == 0)
      continue;

    // va = 此级基址 + i * 此级覆盖范围
    // level=2 每项 1GB, level=1 每项 2MB, level=0 每项 4KB
    uint64 va = va_base | ((uint64)i << PXSHIFT(level));

    for(int d = 2; d > level; d--)
      printf(" ..");
    printf("..%p: pte %p pa %p\n", va, pte, PTE2PA(pte));

    if(PTE_LEAF(pte) == 0 && level > 0){
      pagetable_t child = (pagetable_t)PTE2PA(pte);
      vmprint_level(child, va, level - 1);
    }
  }
}
```

其中 `PXSHIFT(level) = PGSHIFT + 9*level = 12 + 9*level`。

#### 步骤 4：编译测试

```bash
$ make qemu
$ pgtbltest
print_kpgtbl starting
page table 0x0000000087f22000
 ..0x0000000000000000: pte 0x0000000021fc7801 pa 0x0000000087f1e000
 .. ..0x0000000000000000: pte 0x0000000021fc7401 pa 0x0000000087f1d000
 .. .. ..0x0000000000000000: pte 0x0000000021fc7c5b pa 0x0000000087f1f000
 ...
print_kpgtbl: OK
```

---

### vmprint 输出解析

对照本次打印的叶子页和之前 `print_pgtbl` 的输出：

| 叶子 va           | perm  | 含义                   | print_pgtbl 对应 |
| ----------------- | ----- | ---------------------- | ---------------- |
| 0x0               | 0x5B  | 用户代码页（text）     | va 0x0           |
| 0x1000            | 0x5B  | 用户代码页（text）     | va 0x1000        |
| 0x2000            | 0xD7  | 用户数据页（data）     | va 0x2000        |
| 0x3000            | 0x07  | 栈守卫页（无 U）       | va 0x3000        |
| 0x4000            | 0xD7  | 用户栈/堆页            | va 0x4000        |
| 0x3FFFFFD000      | 0x13  | USYSCALL 页（只读）    | 实现前为 0x0     |
| 0x3FFFFFE000      | 0xC7  | TRAPFRAME（无 U）      | va 0xFFFFE000    |
| 0x3FFFFFF000      | 0x4B  | TRAMPOLINE（无 U）     | va 0xFFFFF000    |

---

## 3. Use superpages（moderate/hard）— 实现 2MB 大页

> **需求**：当 `sbrk()` 扩展 ≥ 2MB 且地址 2MB 对齐时，使用 RISC-V 超级页（megapages）而非 512 个 4KB 普通页。完成后 `superpg_fork` 和 `superpg_free` 测试通过。

---

### 前置知识

#### RISC-V 超级页原理

Sv39 允许 L1 PTE 直接映射 2MB 物理区域（跳过 L0 页表）。当 L1 PTE 设置了 PTE_R 位时，硬件将其解释为超级页而非指向 L0 页表的指针：

```
普通 4KB 页：
  L2 PTE → L1 PTE → L0 PTE → 4KB 物理页

超级页 2MB：
  L2 PTE → L1 PTE (PTE_R=1) → 2MB 物理区域（跳过 L0）
```

**关键要求**：超级页的物理地址必须 2MB 对齐。

#### 超级页的 PTE 标志

L1 PTE 作为超级页时的权限位与 L0 PTE 相同，加上 `PTE_V`：
- `PTE_R | PTE_W | PTE_U | PTE_X`：页面访问权限
- `PTE_V`：有效位
- `PTE_A | PTE_D`：硬件自动管理

#### walk() 函数中的超级页处理

`kernel/vm.c` 的 `walk()` 函数已添加超级页支持：

```c
if(PTE_LEAF(*pte)) {  // L1 PTE 设置了 R/W/X 位 → 超级页
  return pte;         // 直接返回 L1 PTE，不再往下走
}
```

---

### 实现步骤

#### 步骤 1：在 kalloc.c 中实现 superalloc() 和 superfree()

编辑 `kernel/kalloc.c`：

**方案 A**：从物理内存顶部预留几个 2MB 区域。

```c
#define NSUPERPAGES 4
#define SUPERPG_NUM NSUPERPAGES

// 超级页分配器：管理 2MB 物理块
struct superrun {
  struct superrun *next;
};

struct {
  struct spinlock lock;
  struct superrun *freelist;
} supermem;

void
superinit()
{
  initlock(&supermem.lock, "supermem");
  // 从 PHYSTOP 往下预留 NSUPERPAGES 个 2MB 区域
  char *p = (char*)PHYSTOP - NSUPERPAGES * SUPERPGSIZE;
  for(int i = 0; i < NSUPERPAGES; i++){
    superfree(p + i * SUPERPGSIZE);
  }
}

void *
superalloc(void)
{
  struct superrun *r;
  acquire(&supermem.lock);
  r = supermem.freelist;
  if(r)
    supermem.freelist = r->next;
  release(&supermem.lock);
  if(r)
    memset((char*)r, 5, SUPERPGSIZE); // fill with junk
  return (void*)r;
}

void
superfree(void *pa)
{
  struct superrun *r;
  if(((uint64)pa % SUPERPGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("superfree");
  memset(pa, 1, SUPERPGSIZE); // fill with junk
  r = (struct superrun*)pa;
  acquire(&supermem.lock);
  r->next = supermem.freelist;
  supermem.freelist = r;
  release(&supermem.lock);
}
```

记得在 `defs.h` 中声明、在 `main.c` 的 `kinit()` 后调用 `superinit()`。

#### 步骤 2：修改 growproc() / uvmalloc() 使用超级页

编辑 `kernel/vm.c`，在 `uvmalloc()` 中添加超级页逻辑：

```c
uint64
uvmalloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz, int xperm)
{
  char *mem;
  uint64 a;
  int sz;

  if(newsz < oldsz)
    return oldsz;

  oldsz = PGROUNDUP(oldsz);
  for(a = oldsz; a < newsz; a += sz){
    sz = PGSIZE;
    // 检查是否可以使用超级页：地址对齐且剩余空间 ≥ 2MB
    if((a % SUPERPGSIZE) == 0 && (newsz - a) >= SUPERPGSIZE){
      mem = superalloc();
      if(mem){
        sz = SUPERPGSIZE;
        if(mappages(pagetable, a, sz, (uint64)mem, PTE_R|PTE_U|xperm) != 0){
          superfree(mem);
          // 降级为普通页重试
          sz = PGSIZE;
        } else {
          continue;  // 超级页映射成功
        }
      }
    }
    // 普通 4KB 分配
    sz = PGSIZE;
    mem = kalloc();
    if(mem == 0){
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
    memset(mem, 0, sz);
    if(mappages(pagetable, a, sz, (uint64)mem, PTE_R|PTE_U|xperm) != 0){
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
  }
  return newsz;
}
```

#### 步骤 3：修改 uvmunmap() 支持超级页释放

编辑 `kernel/vm.c`，在 `uvmunmap()` 中检测并释放超级页：

```c
void
uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free)
{
  uint64 a;
  pte_t *pte;
  int sz = PGSIZE;

  if((va % PGSIZE) != 0)
    panic("uvmunmap: not aligned");

  for(a = va; a < va + npages*PGSIZE; a += sz){
    if((pte = walk(pagetable, a, 0)) == 0)
      continue;
    if((*pte & PTE_V) == 0)
      continue;
    sz = PGSIZE;
    // 检测超级页：L1 PTE 且 PTE_LEAF != 0
    // 通过检查 PTE 的物理地址是否 2MB 对齐来判断
    if(PTE_FLAGS(*pte) == PTE_V)
      panic("uvmunmap: not a leaf");
    if(do_free){
      uint64 pa = PTE2PA(*pte);
      if((pa % SUPERPGSIZE) == 0){
        superfree((void*)pa);
        sz = SUPERPGSIZE;  // 一次跳过 2MB
      } else {
        kfree((void*)pa);
      }
    }
    *pte = 0;
  }
}
```

> **更好的检测方式**：通过判断 PTE 是否在 L1 级别且设置了 R/W/X 位来确认超级页，而非依赖物理地址对齐。

#### 步骤 4：修改 uvmcopy() 支持超级页 fork

编辑 `kernel/vm.c`，在 `uvmcopy()` 中添加超级页复制：

```c
int
uvmcopy(pagetable_t old, pagetable_t new, uint64 sz)
{
  pte_t *pte;
  uint64 pa, i;
  uint flags;
  char *mem;
  int szinc = PGSIZE;

  for(i = 0; i < sz; i += szinc){
    if((pte = walk(old, i, 0)) == 0)
      continue;
    if((*pte & PTE_V) == 0)
      continue;
    pa = PTE2PA(*pte);
    flags = PTE_FLAGS(*pte);

    // 检测超级页（物理地址 2MB 对齐 且 PTE_LEAF）
    if(PTE_LEAF(*pte) && (pa % SUPERPGSIZE) == 0){
      szinc = SUPERPGSIZE;
      mem = superalloc();
      if(mem == 0)
        goto err;
      memmove(mem, (char*)pa, SUPERPGSIZE);
      if(mappages(new, i, SUPERPGSIZE, (uint64)mem, flags) != 0){
        superfree(mem);
        goto err;
      }
      continue;
    }

    // 普通 4KB 页
    szinc = PGSIZE;
    if((mem = kalloc()) == 0)
      goto err;
    memmove(mem, (char*)pa, PGSIZE);
    if(mappages(new, i, PGSIZE, (uint64)mem, flags) != 0){
      kfree(mem);
      goto err;
    }
  }
  return 0;

 err:
  uvmunmap(new, 0, i / PGSIZE, 1);
  return -1;
}
```

#### 步骤 5：超级页部分释放 — 降级（demote）

当 `sbrk` 释放部分超级页时，需要将超级页降级为 512 个 4KB 普通页：

```c
// 在 uvmdealloc() 或 uvmunmap() 中处理部分释放
// 将 2MB 超级页拆分为 512 个 4KB 页
static void
superpage_demote(pagetable_t pagetable, uint64 va)
{
  pte_t *pte = walk(pagetable, va, 0);
  if(pte == 0 || (*pte & PTE_V) == 0)
    return;
  if(PTE_LEAF(*pte) == 0)
    return;  // 不是叶子

  uint64 pa = PTE2PA(*pte);
  int flags = PTE_FLAGS(*pte);

  // 分配 L0 页表
  pagetable_t l0 = (pagetable_t)kalloc();
  if(l0 == 0)
    return;
  memset(l0, 0, PGSIZE);

  // 为 512 个 4KB 子页创建 PTE
  for(int i = 0; i < 512; i++){
    l0[i] = PA2PTE(pa + i * PGSIZE) | flags | PTE_V;
  }

  // 将 L1 PTE 改为指向 L0 页表（不再是叶子）
  *pte = PA2PTE((uint64)l0) | PTE_V;

  // flush TLB
  sfence_vma();
}
```

#### 步骤 6：编译测试

```bash
$ make qemu
$ pgtbltest
superpg_fork: OK
superpg_free: OK
```

---

## 提交

```bash
$ make grade      # 确保所有测试通过
$ make zipball    # 生成 lab.zip 提交文件
```

提交清单：
1. `time.txt` — 写入实验花费的小时数，`git add && git commit`
2. `answers-pgtbl.txt` — 页表分析问题的答案，`git add && git commit`
3. 所有修改过的源文件（`kernel/vm.c`, `kernel/proc.c`, `kernel/proc.h`, `kernel/kalloc.c`, `kernel/defs.h`, `kernel/riscv.h` 等）
4. `make zipball` 生成 `lab.zip`，上传到 Gradescope

运行 `make zipball` 前请确保：
- 所有修改已 `git commit`
- `make grade` 全部测试通过
- `git status` 中没有以 `??` 开头的未跟踪文件

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Page Tables*
