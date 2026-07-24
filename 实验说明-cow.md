# Lab: Copy-on-Write Fork for xv6 — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/cow.html
> **实验目的**: 深入理解虚拟内存的间接层（level of indirection）机制，通过实现写时复制（Copy-on-Write）fork 来掌握页表操作、引用计数和缺页异常处理。

---

## 实验概述

本实验是 xv6 系列的第五个实验，要求实现 **写时复制 fork**。核心任务如下：

| 序号 | 任务                                   | 难度 | 涉及知识点                                           |
|------|----------------------------------------|------|------------------------------------------------------|
| 1    | 修改 `uvmcopy()` 共享物理页            | hard | 页表映射、PTE 标志位、RSW 保留位                     |
| 2    | 实现物理页引用计数                     | hard | `kalloc.c` 改造、引用计数数组、竞态条件               |
| 3    | 修改 `vmfault()` 处理 COW 缺页         | hard | 缺页异常处理、scause 寄存器、写时复制语义            |
| 4    | 修改 `copyout()` 处理 COW 页           | hard | 内核向用户空间拷贝、COW 页的安全写入                 |

---

## 实验准备

### 获取代码

```bash
$ git fetch
$ git checkout cow
$ make clean
```

### 构建和运行

```bash
$ make qemu
```

### 评分测试

```bash
$ make grade                    # 运行所有测试
$ ./grade-lab-cow cowtest       # 只运行 cowtest
```

---

## 背景知识：为什么需要 COW？

### 问题

xv6 原来的 `fork()` 系统调用会把父进程的**全部用户空间内存**拷贝给子进程：

```c
// kernel/vm.c — uvmcopy() 原始逻辑
for(i = 0; i < sz; i += PGSIZE){
    pa = PTE2PA(*pte);
    mem = kalloc();              // 分配新物理页
    memmove(mem, (char*)pa, PGSIZE);  // 复制整页内容
    mappages(new, i, PGSIZE, (uint64)mem, flags);  // 映射到子进程
}
```

两个问题：
1. **慢**：父进程内存越大，fork 越慢
2. **浪费**：fork 后通常紧跟 exec()，子进程立即丢弃拷贝来的全部内存

### 解决方案：写时复制（COW）

```
fork() 时：
  父进程页表                   子进程页表
  ┌────────┐                 ┌────────┐
  │ PTE_W=0│                 │ PTE_W=0│
  │ PTE_COW│                 │ PTE_COW│
  └───┬────┘                 └───┬────┘
      │          共享           │
      └────────┬───────────────┘
               ▼
        ┌──────────────┐
        │  物理页 (ref=2)│
        └──────────────┘

写操作时（触发 page fault）：
  父进程页表                   子进程页表
  ┌────────┐                 ┌────────┐
  │ PTE_W=1│                 │ PTE_W=0│
  │ no COW │                 │ PTE_COW│
  └───┬────┘                 └───┬────┘
      │                          │
      ▼                          ▼
  ┌────────┐              ┌──────────────┐
  │ 新物理页 │              │ 原物理页(ref=1)│
  └────────┘              └──────────────┘
```

**核心思想**：fork 时不拷贝，共享物理页；只有当某个进程真的写数据时，才触发缺页异常，分配新页。

---

## 实现步骤

本实验需要修改约 5 个文件，按照以下顺序逐步实现。

---

## 第 1 步：在 kalloc.c 中实现物理页引用计数

### 前置知识

每个物理页可能被多个进程的页表共享。需要跟踪每页被引用的次数，**引用计数降为 0 才能真正释放**。

### 设计思路

使用固定大小的数组存储引用计数，以物理页号（`pa / PGSIZE`）作为索引：

```c
// 物理地址范围：end ~ PHYSTOP
// 页号范围：0 ~ PHYSTOP/PGSIZE
// 数组大小 = PHYSTOP/PGSIZE
```

核心 API：

| 函数 | 作用 |
|------|------|
| `krefcnt(void *pa)` | 获取物理页 pa 的引用计数 |
| `incref(void *pa)` | 增加引用计数 |
| `decref(void *pa)` | 减少引用计数 |

### 修改 kernel/kalloc.c

**1. 定义引用计数数组和相关常量：**

```c
// 引用计数数组：以物理页号索引
#define PA2INDEX(pa) (((uint64)(pa)) / PGSIZE)
#define MAX_PAGES (PHYSTOP / PGSIZE)

int refcount[MAX_PAGES];          // 全局引用计数数组
struct spinlock ref_lock;         // 保护引用计数的锁
```

**2. 在 `kinit()` 中初始化锁：**

```c
void kinit()
{
  initlock(&kmem.lock, "kmem");
  initlock(&ref_lock, "refcount");
  freerange(end, (void*)PHYSTOP);
}
```

**3. 在 `kalloc()` 中初始化引用计数为 1：**

```c
void *kalloc(void)
{
  struct run *r;
  acquire(&kmem.lock);
  r = kmem.freelist;
  if(r)
    kmem.freelist = r->next;
  release(&kmem.lock);

  if(r){
    memset((char*)r, 5, PGSIZE);
    acquire(&ref_lock);
    refcount[PA2INDEX((uint64)r)] = 1;  // 初始引用计数 = 1
    release(&ref_lock);
  }
  return (void*)r;
}
```

**4. 修改 `kfree()`：引用计数 > 1 时不释放，只减少计数：**

```c
void kfree(void *pa)
{
  struct run *r;
  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  acquire(&ref_lock);
  int idx = PA2INDEX((uint64)pa);
  if(refcount[idx] <= 0)
    panic("kfree: refcount <= 0");
  refcount[idx]--;
  if(refcount[idx] > 0){
    release(&ref_lock);
    return;              // 还有引用，不释放
  }
  release(&ref_lock);

  // refcount == 0，真正释放
  memset(pa, 1, PGSIZE);
  r = (struct run*)pa;
  acquire(&kmem.lock);
  r->next = kmem.freelist;
  kmem.freelist = r;
  release(&kmem.lock);
}
```

**5. 添加辅助函数：**

```c
// 获取引用计数
int krefcnt(void *pa)
{
  return refcount[PA2INDEX((uint64)pa)];
}

// 增加引用计数
void incref(void *pa)
{
  acquire(&ref_lock);
  refcount[PA2INDEX((uint64)pa)]++;
  release(&ref_lock);
}
```

**6. 在 `kernel/defs.h` 中声明：**

```c
// kalloc.c
int             krefcnt(void *);
void            incref(void *);
```

---

## 第 2 步：在 riscv.h 中定义 COW 标志位

RISC-V PTE 的 bit 8 和 bit 9 是 **RSW（Reserved for Software）位**，操作系统可以自由使用。

### 修改 kernel/riscv.h

```c
#define PTE_COW (1L << 8)   // Copy-on-Write 标志（使用 RSW 位）
```

### PTE 位布局总览

```
bit 0: V (Valid)
bit 1: R (Read)
bit 2: W (Write)
bit 3: X (Execute)
bit 4: U (User)
bit 5: G (Global)
bit 6: A (Accessed)
bit 7: D (Dirty)
bit 8: COW (Copy-on-Write) ← 新增
bit 9: (RSW, 可用)
```

---

## 第 3 步：修改 uvmcopy() 实现 COW 共享

### 设计思路

原来的 `uvmcopy()` 为子进程分配新物理页并复制内容。修改后：
- 父进程和子进程**共享同一个物理页**
- 两个进程的 PTE 都清除 `PTE_W`，设置 `PTE_COW`
- 物理页引用计数 +1

### 修改 kernel/vm.c — uvmcopy()

```c
int
uvmcopy(pagetable_t old, pagetable_t new, uint64 sz)
{
  pte_t *pte;
  uint64 pa, i;
  uint flags;

  for(i = 0; i < sz; i += PGSIZE){
    if((pte = walk(old, i, 0)) == 0)
      continue;                                   // PTE 不存在，跳过
    if((*pte & PTE_V) == 0)
      continue;                                   // 物理页未分配，跳过
    pa = PTE2PA(*pte);
    flags = PTE_FLAGS(*pte);

    // 清除写标志，设置 COW 标志
    // 注意：原本只读的页（如代码段）保持只读，不加 COW
    if(flags & PTE_W){
      flags = (flags & ~PTE_W) | PTE_COW;         // 清除 W，设置 COW
      *pte = PA2PTE(pa) | flags | PTE_V;           // 更新父进程 PTE
    }

    // 子进程映射同一物理页（使用更新后的 flags）
    if(mappages(new, i, PGSIZE, pa, flags) != 0)
      goto err;

    incref((void*)pa);                             // 引用计数 +1
  }
  return 0;

 err:
  uvmunmap(new, 0, i / PGSIZE, 1);
  return -1;
}
```

**关键细节**：
- 原本 `PTE_W` 未设置的页（如代码段 `PTE_R|PTE_X`）保持原样，不设 COW
- 父进程的 PTE 也要更新（清除 W，设置 COW），防止父进程直接写
- `mappages()` 中有 `if(*pte & PTE_V) panic("mappages: remap")` — 确保子进程页表是空的

---

## 第 4 步：修改 vmfault() 处理 COW 缺页异常

### 前置知识

当进程尝试写一个 COW 页（PTE_W=0 但有 PTE_COW）时，CPU 触发 **Store/AMO page fault**：

| scause 值 | 含义 |
|-----------|------|
| 12 | Instruction page fault |
| 13 | Load page fault（读缺页）|
| 15 | Store/AMO page fault（写缺页）|

### 设计思路

`vmfault()` 的完整逻辑：

```
if va >= p->sz → 返回 0（非法地址）
va = PGROUNDDOWN(va)

if PTE 不存在 → lazy allocation（分配零页）
if PTE 存在且是 COW 页：
  if scause == 13 (读) → 共享读，可以直接读，返回 pa
  if scause == 15 (写) → COW 处理：
    1. kalloc() 新页
    2. memmove() 复制旧页内容
    3. 旧页引用计数 -1 (kfree)
    4. 更新 PTE：指向新页，设置 PTE_W，清除 PTE_COW
    5. 返回新页物理地址
if PTE 存在但不可写且非 COW → 返回 0（真正只读页，写即杀进程）
```

### 修改 kernel/vm.c — vmfault()

```c
uint64
vmfault(pagetable_t pagetable, uint64 va, int scause)
{
  uint64 pa, mem;
  pte_t *pte;
  struct proc *p = myproc();

  if (va >= p->sz)
    return 0;

  va = PGROUNDDOWN(va);
  pte = walk(pagetable, va, 0);

  // Case 1: PTE 不存在 → 懒分配（来自 lazy lab 的逻辑）
  if (pte == 0 || (*pte & PTE_V) == 0){
    mem = (uint64) kalloc();
    if(mem == 0) return 0;
    memset((void *)mem, 0, PGSIZE);
    if(mappages(pagetable, va, PGSIZE, mem, PTE_W|PTE_U|PTE_R) != 0){
      kfree((void *)mem);
      return 0;
    }
    return mem;
  }

  pa = PTE2PA(*pte);
  uint flags = PTE_FLAGS(*pte);

  // Case 2: COW 页
  if (flags & PTE_COW){
    if (scause == 13){
      // 读缺页 → COW 页可读，直接返回物理地址（不需要修改 PTE）
      return pa;
    }
    if (scause == 15){
      // 写缺页 → 真正的 COW 处理
      // 如果引用计数 == 1，可以直接重用本页，不用分配新页
      if (krefcnt((void*)pa) == 1){
        // 只有自己引用，直接改回可写
        *pte = PA2PTE(pa) | (flags & ~PTE_COW) | PTE_W | PTE_V;
        sfence_vma();
        return pa;
      }

      // 分配新页、复制、更新映射
      mem = (uint64)kalloc();
      if(mem == 0) return 0;
      memmove((void*)mem, (void*)pa, PGSIZE);

      // 新页是可写的，旧的物理页引用计数 -1
      *pte = PA2PTE(mem) | (flags & ~PTE_COW) | PTE_W | PTE_V;
      sfence_vma();
      kfree((void*)pa);     // 旧页引用计数 -1
      return mem;
    }
  }

  return 0;  // 不可处理的缺页
}
```

**关键优化**：如果物理页的引用计数为 1（只有自己在用），直接改 PTE 就行，不需要分配新页。

---

## 第 5 步：修改 usertrap() 调用 vmfault()

### 修改 kernel/trap.c — usertrap()

```c
} else if((r_scause() == 15 || r_scause() == 13) &&
          vmfault(p->pagetable, r_stval(), r_scause()) != 0) {
  // page fault handled: lazy allocation or COW
} else {
  printf("usertrap(): unexpected scause 0x%lx pid=%d\n", r_scause(), p->pid);
  printf("            sepc=0x%lx stval=0x%lx\n", r_sepc(), r_stval());
  setkilled(p);
}
```

**关键点**：`vmfault()` 现在接收 `r_scause()` 作为第三个参数（而不是之前的 0/1），因为需要区分读缺页（13）和写缺页（15）。

---

## 第 6 步：修改 copyout() 处理 COW 页

### 背景

`copyout()` 是内核向用户空间写数据（例如 `read()` 系统调用、`pipe` 写）。当目标用户页是 COW 页时，内核直接写也会触发问题。

### 修改 kernel/vm.c — copyout()

```c
int
copyout(pagetable_t pagetable, uint64 dstva, char *src, uint64 len)
{
  uint64 n, va0, pa0;
  pte_t *pte;

  while(len > 0){
    va0 = PGROUNDDOWN(dstva);
    if(va0 >= MAXVA)
      return -1;

    pte = walk(pagetable, va0, 0);
    if(pte == 0 || (*pte & PTE_V) == 0){
      // 页不存在，尝试 vmfault
      if(vmfault(pagetable, va0, 15) == 0)
        return -1;
      pte = walk(pagetable, va0, 0);
    }

    // 如果页是 COW 页，先处理 COW
    if(*pte & PTE_COW){
      if(vmfault(pagetable, va0, 15) == 0)
        return -1;
      pte = walk(pagetable, va0, 0);
    }

    pa0 = PTE2PA(*pte);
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

---

## 第 7 步：修改 uvmunmap() — 使用引用计数释放

`uvmunmap()` 在 `do_free=1` 时调用 `kfree()`。现在 `kfree()` 内部会处理引用计数，所以 `uvmunmap()` **不需要修改**。

但需要确保：当进程退出时（`uvmfree` → `uvmunmap` → `kfree`），如果物理页还被其他进程引用，`kfree()` 自动减少计数而不真正释放。

---

## 第 8 步：更新 defs.h 函数声明

### 修改 kernel/defs.h

```c
// kalloc.c
int             krefcnt(void *);
void            incref(void *);
```

`vmfault()` 的声明也需要更新（参数从 `int read` 改为 `int scause`）：

```c
// vm.c
uint64          vmfault(pagetable_t, uint64, int);
```

---

## 修改文件汇总

| # | 文件 | 修改内容 |
|---|------|---------|
| 1 | `kernel/riscv.h` | 添加 `#define PTE_COW (1L << 8)` |
| 2 | `kernel/kalloc.c` | 添加引用计数数组 + 修改 `kalloc()`/`kfree()` + 新增 `incref()`/`krefcnt()` |
| 3 | `kernel/defs.h` | 声明 `incref()`、`krefcnt()`，更新 `vmfault()` 声明 |
| 4 | `kernel/vm.c` | 修改 `uvmcopy()`（COW 共享）、`vmfault()`（COW 处理）、`copyout()`（COW 检测） |
| 5 | `kernel/trap.c` | 修改 `usertrap()` 传递 `r_scause()` 给 `vmfault()` |

---

## 测试

### 运行 cowtest

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260723131740994.png" alt="image-20260723131740994" style="zoom:67%;" />

### 运行 usertests

```bash
$ usertests -q
```

![image-20260724162715330](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260724162715330.png)

### cowtest 各测试含义

| 测试 | 含义 |
|------|------|
| `simpletest` | 分配超过一半物理内存后 fork。不加 COW 会因内存不足失败 |
| `threetest` | 三个进程（父→子→孙）各自写 COW 页，检查数据隔离 |
| `filetest` | 通过 pipe 测试 `copyout()` 是否正确处理 COW 页 |
| `forkforktest` | 压力测试：大量 fork + 竞争条件，验证引用计数正确性 |

---

## 容易遇到的陷阱

1. **忘记更新父进程的 PTE**：`uvmcopy()` 中不仅要设置子进程的 PTE，父进程的 PTE_W 也要清除。
2. **引用计数竞态**：多核场景下 `kalloc`/`kfree`/`incref` 之间的竞态。使用 `ref_lock` 保护所有引用计数操作。
3. **`mappages()` 的 `remap` panic**：`mappages()` 不允许覆盖已有映射。确保子进程页表是新的（`uvmcreate()` 后是空的）。
4. **`copyout()` 忘记处理 COW**：`copyout()` 直接使用 `walkaddr()` 拿到 pa 就写，但如果是 COW 页且 PTE_W=0，需要先触发 COW 处理。
5. **引用计数为 1 的优化**：如果物理页只有自己在用，可以直接改 PTE，不需要分配新页。这能大幅节省内存。

---

## 核心概念回顾

```
fork 时的内存共享：
  ┌──────────────────────────────────────────────┐
  │  fork() → uvmcopy()                          │
  │    父进程 PTE_W=0 PTE_COW=1                  │
  │    子进程 PTE_W=0 PTE_COW=1                  │
  │    物理页 refcount++                         │
  │    不分配新页！不拷贝内容！                     │
  └──────────────────────────────────────────────┘

写时触发 COW：
  ┌──────────────────────────────────────────────┐
  │  store 指令 → page fault (scause=15)         │
  │    → usertrap() → vmfault()                  │
  │       → PTE_COW 检测                         │
  │       → refcount==1? 直接复用 : 分配新页       │
  │       → kfree(旧页) 减少引用计数               │
  └──────────────────────────────────────────────┘

进程退出时的清理：
  ┌──────────────────────────────────────────────┐
  │  exit() → uvmfree() → uvmunmap() → kfree()  │
  │    → refcount--                               │
  │    → refcount==0? 真正释放 : 只减计数         │
  └──────────────────────────────────────────────┘
```

---

## 提交

1. 创建 `time.txt`，写入完成实验花费的小时数。

2. 运行全部测试确保通过：
   ```bash
   $ make grade
   ```

3. 生成提交文件：
   ```bash
   $ make zipball
   ```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Copy-on-Write Fork for xv6*
