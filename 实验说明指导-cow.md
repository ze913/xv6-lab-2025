# Lab: Copy-on-Write Fork — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/cow.html
> **实验目的**: 深入理解 fork() 的内存管理，利用 page fault 机制实现写时复制（COW），掌握物理页引用计数和延迟复制技术。

---

## 实验概述

本实验是 xv6 系列中最有挑战性的实验之一，核心任务是 **1 个完整实现**（需修改约 5 个文件）：

| 修改模块 | 难度 | 涉及的知识点 |
|----------|------|-------------|
| PTE_COW 标志位 | easy | PTE 的 RSW 保留位 |
| 物理页引用计数 | moderate | 内存管理、并发安全、spinlock |
| uvmcopy() 共享页面 | moderate | fork 页表操作、权限位修改 |
| usertrap() page fault 处理 | hard | COW 触发的 page fault 处理 |
| copyout() 修改 | moderate | 内核写用户空间的 COW 处理 |

---

## 问题背景

### xv6 原始 fork 的浪费

```
原始 fork：
  父进程有 1000 个 4KB 页面（4MB）
    → fork 时先 kalloc 1000 次（慢！）
    → 再 memmove 复制 1000 次（慢！）
    → 然后子进程调用 exec，这些复制的页面全部释放（浪费！）

shell 几乎每次 fork 后面都跟 exec —— 复制了却用不上。
```

### COW 解决思路

```
COW fork：
  父进程有 1000 个页面
    → fork 时不分配新页面，子进程页表指向父进程的物理页（快！）
    → 标记为只读 + COW
    → 父子进程读这些页面 → 零开销，共享同一物理页
    → 任一进程写页面 → page fault → 此时才分配新页面、复制（按需付费）
```

---

## 实验准备

```bash
$ git checkout cow
$ make qemu
$ ./grade-lab-cow cowtest
$ ./grade-lab-cow usertests
$ make grade
```

---

## 前置知识速成

在动手之前，必须理解三个核心机制。

---

#### 📦 概念 1：PTE_COW — 利用页表给页面"贴标签"

RISC-V PTE 的 bit 8 和 bit 9 是 RSW（Reserved for Software）位——硬件不管它们，操作系统可以随便用。我们就用 bit 8 来标记 COW 页面：

```c
// kernel/riscv.h
#define PTE_COW (1L << 8)   // "这页是 COW 共享的，写入前需要复制"
```

**COW 页面的 PTE 标记**：
- 原来：`PTE_V | PTE_R | PTE_W | PTE_U`
- COW 后：`PTE_V | PTE_R | PTE_U | PTE_COW`（W 被移除了！）

**为什么移除 W？** 因为 W=1 的话 CPU 会直接写入共享的物理页（破坏另一个进程的数据）。W=0 时写入会触发 Store Page Fault，内核在 page fault handler 中才分配新页。

---

#### 📦 概念 2：物理页引用计数 — "这页还有别人在用吗？"

当父子进程共享一个物理页，内核需要知道"这个物理页被几个进程引用"。如果引用计数 > 1 且有人要写，就得先复制。如果只有 1 个引用，直接恢复写权限就行。

```
物理页 0x87650000：
  [refcnt = 1]  →  只有一个进程在用，写时可直接恢复 PTE_W
  [refcnt = 2]  →  父子进程共享，写时需要先复制再写
  [refcnt = 0]  →  没人用了，可以释放回空闲链表
```

---

#### 📦 概念 3：Page Fault 的类型和 STVAL

当 CPU 访问非法地址时触发 page fault，硬件把原因写入 `scause`，把引发故障的虚拟地址写入 `stval`：

| scause | 含义 | COW 处理 |
|--------|------|----------|
| 12 | 取指令 page fault | ❌ 不处理（kill 进程） |
| 13 | Load Page Fault（读） | ⚠️ **不处理** COW！只读不触发 COW |
| 15 | Store/AMO Page Fault（写） | ✅ **这里处理** COW |

> **⚠️ 最重要的坑**：只处理 scause=15！处理 scause=13 会导致 stacktest 死循环。因为 load 时触发 COW 分配新页后，再次 load 又会触发（如果逻辑不对），无限循环。

---

## 🏗️ 动手写代码

> **需求**：修改 xv6 的 `fork()` 使得物理页在父子进程间共享，只在写入时才真正复制。

我们需要修改 5 个文件。按照依赖顺序来做：

```
1. kernel/riscv.h   ← 定义 PTE_COW 标志
2. kernel/kalloc.c  ← 添加引用计数
3. kernel/vm.c      ← 修改 uvmcopy() 和 copyout()，添加 cow_alloc()
4. kernel/trap.c    ← 修改 usertrap() 处理 COW page fault
5. kernel/defs.h    ← 声明新函数
```

---

### 步骤 1：定义 PTE_COW 标志

编辑 `kernel/riscv.h`：

```c
#define PTE_V (1L << 0)
#define PTE_R (1L << 1)
#define PTE_W (1L << 2)
#define PTE_X (1L << 3)
#define PTE_U (1L << 4)
#define PTE_COW (1L << 8)   // ← 添加这一行！用 RSW bit 8
```

---

### 步骤 2：实现物理页引用计数

编辑 `kernel/kalloc.c`。

**2a. 添加引用计数数组**：

```c
// 引用计数：每个物理页一个 uint16 计数器
struct {
  struct spinlock lock;
  uint16 refcount[(PHYSTOP - KERNBASE) / PGSIZE];   // PHYSTOP 和 KERNBASE 在 memlayout.h
} pgref;
```

**2b. 辅助函数：物理地址 → 数组索引**：

```c
static inline int
pa_index(uint64 pa)
{
  return (pa - KERNBASE) / PGSIZE;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `PHYSTOP - KERNBASE` | xv6 物理内存的范围：从内核基址 `0x80000000` 到物理内存顶 `0x88000000`，共 128MB |
| `(pa - KERNBASE) / PGSIZE` | 把物理地址映射到数组下标，例如 `0x80000000` → 下标 0，`0x80001000` → 下标 1 |

**2c. 在 `kinit()` 中初始化引用计数锁**：

```c
void
kinit()
{
  initlock(&kmem.lock, "kmem");
  initlock(&pgref.lock, "pgref");   // ← 添加这一行
  freerange(end, (void*)PHYSTOP);
}
```

**2d. 修改 `kalloc()` — 分配时引用计数初始为 1**：

```c
void *
kalloc(void)
{
  struct run *r;

  acquire(&kmem.lock);
  r = kmem.freelist;
  if(r){
    kmem.freelist = r->next;

    // ← 添加：设置引用计数为 1
    acquire(&pgref.lock);
    pgref.refcount[pa_index((uint64)r)] = 1;
    release(&pgref.lock);
  }
  release(&kmem.lock);

  if(r)
    memset((char*)r, 5, PGSIZE);
  return (void*)r;
}
```

**2e. 实现 `krefinc()` — 增加引用计数（共享时调用）**：

```c
// 当页面被 fork 共享时调用，引用计数 +1
void
krefinc(void *pa)
{
  acquire(&pgref.lock);
  pgref.refcount[pa_index((uint64)pa)]++;
  release(&pgref.lock);
}
```

**2f. 修改 `kfree()` — 引用计数减到 0 才真正释放**：

```c
void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  // ← 添加引用计数检查
  acquire(&pgref.lock);
  int idx = pa_index((uint64)pa);
  if(pgref.refcount[idx] <= 0)
    panic("kfree: refcount already 0");
  pgref.refcount[idx]--;
  if(pgref.refcount[idx] > 0){
    release(&pgref.lock);
    return;   // 还有进程在用，不释放物理内存
  }
  release(&pgref.lock);

  // 引用计数为 0，真正释放
  memset(pa, 1, PGSIZE);
  r = (struct run*)pa;
  acquire(&kmem.lock);
  r->next = kmem.freelist;
  kmem.freelist = r;
  release(&kmem.lock);
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `pgref.refcount[idx]--` | 引用计数减 1 |
| `if(pgref.refcount[idx] > 0) return` | 还有进程在共享，不能释放。直接返回 |
| 后面的 `memset + 放回 freelist` | 计数为 0 时走原来的释放流程 |

---

### 步骤 3：修改 `uvmcopy()` — COW 的核心

编辑 `kernel/vm.c`。这是 fork 时复制页表的关键函数，原来会分配新页 + memmove 复制。改为 COW 后，只共享物理页 + 标记为只读。

```c
int
uvmcopy(pagetable_t old, pagetable_t new, uint64 sz)
{
  pte_t *pte;
  uint64 pa, i;
  uint flags;

  for(i = 0; i < sz; i += PGSIZE){
    if((pte = walk(old, i, 0)) == 0)
      panic("uvmcopy: pte should exist");
    if((*pte & PTE_V) == 0)
      panic("uvmcopy: page not present");
    pa = PTE2PA(*pte);
    flags = PTE_FLAGS(*pte);

    // 如果页面原本是可写的，修改标志：加 COW、去 W
    if(flags & PTE_W){
      flags = (flags | PTE_COW) & ~PTE_W;   // 关键操作！
      *pte = PA2PTE(pa) | flags;            // 更新父进程的 PTE（变只读）
    }

    // 子进程直接映射到同一个物理页（不分配新页！）
    if(mappages(new, i, PGSIZE, pa, flags) != 0){
      kfree((void*)pa);  // 出错处理
      goto err;
    }
    krefinc((void*)pa);   // 引用计数 +1（现在父子进程共享此页）
  }
  return 0;

err:
  uvmunmap(new, 0, i / PGSIZE, 1);
  return -1;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `if(flags & PTE_W)` | 只处理原本可写的页面（代码段等只读页不需要 COW） |
| `(flags \| PTE_COW) & ~PTE_W` | 设置 COW 标志 + 清除 W 标志（写入会触发 page fault） |
| `*pte = PA2PTE(pa) \| flags` | **修改父进程的 PTE！** 父进程也变成只读 + COW |
| `mappages(new, i, PGSIZE, pa, flags)` | 子进程页表映射同一个物理地址 |
| `krefinc((void*)pa)` | 引用计数 +1（父进程之前有 1，现在 +1 = 2） |

**关键理解**：原来 `uvmcopy` 是 `kalloc + memmove`（分配新页+复制内容），现在是 `map same pa + krefinc`（共享同页 + 计数+1）。速度提升巨大，尤其是对大进程的 fork。

---

### 步骤 4：实现 `cow_alloc()` — 处理 COW Page Fault

在 `kernel/vm.c` 中添加处理 COW 的核心函数：

```c
// 处理 COW page fault
// 返回 0 表示成功，-1 表示失败（应 kill 进程）
int
cow_alloc(pagetable_t pagetable, uint64 va)
{
  if(va >= MAXVA) return -1;

  pte_t *pte = walk(pagetable, va, 0);   // 只读遍历——查找 PTE
  if(pte == 0) return -1;
  if((*pte & PTE_V) == 0) return -1;
  if((*pte & PTE_COW) == 0) return -1;   // 不是 COW 页，不处理

  uint64 pa = PTE2PA(*pte);
  uint64 flags = PTE_FLAGS(*pte);

  // 检查引用计数
  acquire(&pgref.lock);
  int ref = pgref.refcount[pa_index(pa)];

  if(ref == 1){
    // 唯一拥有者：直接恢复写权限即可，不需要复制！
    *pte = (*pte | PTE_W) & ~PTE_COW;
    release(&pgref.lock);
    return 0;
  }
  release(&pgref.lock);

  // 多个共享者：分配新页、复制内容
  char *mem = kalloc();
  if(mem == 0) return -1;
  memmove(mem, (char*)pa, PGSIZE);   // 复制原页面内容到新页

  // 解除旧映射（会自动减少引用计数）
  uvmunmap(pagetable, PGROUNDDOWN(va), 1, 0);  // do_free=0, 不释放物理页

  // 映射新页（带写权限，不再需要 COW）
  flags = (flags | PTE_W) & ~PTE_COW;
  if(mappages(pagetable, PGROUNDDOWN(va), PGSIZE, (uint64)mem, flags) != 0){
    kfree(mem);
    return -1;
  }
  return 0;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `walk(pagetable, va, 0)` | 只读遍历页表获取 PTE 指针。alloc=0 表示不分配新页表 |
| `if((*pte & PTE_COW) == 0)` | 不是 COW 页的 page fault 不处理（可能是真正的非法访问） |
| `ref == 1` | **重要优化**！如果只有一个进程引用该页（例如另一个进程已经退出了），直接恢复 W 权限，不要分配新页 |
| `memmove(mem, (char*)pa, PGSIZE)` | 把旧页内容复制到新页 |
| `uvmunmap(..., 1, 0)` | 解除旧映射。`do_free=0` 表示不释放物理页（因为可能还有其他进程在用） |
| `mappages(..., mem, flags)` | 把新分配的物理页映射到相同的虚拟地址 |

---

### 步骤 5：修改 `usertrap()` — 捕获 COW Page Fault

编辑 `kernel/trap.c`，在 `usertrap()` 中添加 page fault 处理：

```c
void
usertrap(void)
{
  // ... 前面的代码 ...

  if(r_scause() == 8){
    // ecall — 保持原有代码
  } else if(r_scause() == 15){
    // Store page fault — 可能是 COW
    uint64 va = r_stval();     // 引发故障的虚拟地址
    if(va >= p->sz || cow_alloc(p->pagetable, va) < 0)
      p->killed = 1;
  } else if((which_dev = devintr()) != 0){
    // 设备中断 — 保持原有代码
  } else {
    // 其他异常 — 保持原有代码
    printf("usertrap(): unexpected scause %p pid=%d\n", r_scause(), p->pid);
    printf("            sepc=%p stval=%p\n", r_sepc(), r_stval());
    p->killed = 1;
  }
  // ...
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `r_scause() == 15` | **只看 15**（Store/AMO page fault），不看 13（Load PF） |
| `r_stval()` | 获取引发 page fault 的虚拟地址 |
| `va >= p->sz` | 地址超出进程内存范围的 page fault 非法，kill |
| `cow_alloc()` | 尝试 COW 处理。返回 -1 表示失败（内存不够等），kill 进程 |

---

### 步骤 6：修改 `copyout()` — 内核写用户空间也要处理 COW

编辑 `kernel/vm.c`。内核通过 `copyout()` 向用户空间写数据（如 `fstat`、`pipe` 的结果）。用户缓冲区也可能是 COW 页，必须处理！

```c
int
copyout(pagetable_t pagetable, uint64 dstva, char *src, uint64 len)
{
  uint64 n, va0, pa0;
  pte_t *pte;

  while(len > 0){
    va0 = PGROUNDDOWN(dstva);   // 页对齐

    // ← 添加：检查是否是 COW 页
    pte = walk(pagetable, va0, 0);
    if(pte && (*pte & PTE_COW)){
      if(cow_alloc(pagetable, va0) < 0)
        return -1;
    }

    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0) return -1;
    n = PGSIZE - (dstva - va0);
    if(n > len) n = len;
    memmove((void *)(pa0 + (dstva - va0)), src, n);

    len -= n;
    src += n;
    dstva = va0 + PGSIZE;
  }
  return 0;
}
```

**为什么必须改 copyout？** 如果不处理，内核向 COW 只读页面写数据（通过物理地址绕过页表保护），数据不会写到新页，导致数据丢失或写入共享页被忽略。

---

### 步骤 7：在 `defs.h` 中声明新函数

编辑 `kernel/defs.h`：

```c
// kalloc.c
void            krefinc(void *pa);

// vm.c
int             cow_alloc(pagetable_t pagetable, uint64 va);
```

**关于 `pgref.lock` 的外部访问**：如果 `cow_alloc()` 中需要访问 `pgref`，可以：
- 在 `kalloc.c` 中实现 `get_refcount(pa)` 函数供外部调用
- 或者把 `pgref` 声明为非 static，在 `defs.h` 中声明 `extern`

---

### 步骤 8：编译运行

```bash
$ make qemu
```

在 xv6 shell 中：

```
$ cowtest
simple: ok
simple: ok
three: ok
three: ok
three: ok
file: ok
ALL COW TESTS PASSED

$ usertests -q
...
ALL TESTS PASSED
```

---

### 步骤 9：评分测试

```bash
$ ./grade-lab-cow cowtest
$ ./grade-lab-cow usertests
```

| 测试 | 说明 |
|------|------|
| cowtest simple | 基本 COW 场景：父子进程分别写入共享页 |
| cowtest three | 三个进程共享一页 |
| cowtest file | 通过文件映射验证 COW |
| usertests | 全回归测试，确保 COW 没有破坏其他功能 |

---

## 📋 方法论总结

**COW 的核心公式**：

```
fork() =
  遍历父进程页表
    → 如果页面是可写的：PTE 加 COW 标志、清 W 标志（父+子）
    → 子进程 mappages 到同一物理地址
    → krefinc 引用计数 +1

写操作触发 COW =
  PageFault(scause=15) → cow_alloc()
    → 引用计数 = 1：恢复 PTE_W，清除 PTE_COW（零开销！）
    → 引用计数 > 1：kalloc 新页 + memmove + mappages + uvmunmap 旧映射

进程退出 =
  kfree → 引用计数 -1 → =0 才真正释放物理内存
```

---

## 关键提示

1. **只处理 scause=15**：千万不要处理 scause=13（Load PF），否则 stacktest 死循环。

2. **引用计数为 1 时的优化**：不需要分配新页，直接恢复 W 权限即可。这个优化很重要——fork 后父进程的页面子进程再也不碰时，父进程写回的"复制"完全没必要。

3. **copyout 必须处理 COW**：内核写用户空间时也要检查 + 触发 cow_alloc。

4. **原本只读的页面**：代码段（text）等本来就是 `PTE_R|PTE_U`，fork 后继续共享，永远不需要 COW 处理。

5. **uvmunmap 的 do_free 参数**：在 cow_alloc 中用 `do_free=0`（不释放物理页），让 kfree 的引用计数逻辑来控制释放时机。

---

## 提交

```bash
$ make grade
$ make zipball
```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Copy-on-Write Fork*
