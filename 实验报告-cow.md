# Lab: Copy-on-Write Fork for xv6 — 实验报告

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/cow.html
> **学生**: 赵恩泽
> **完成时间**: 2026/7/23

---

## 实验概述

本实验是 xv6 系列的第五个实验，核心任务是实现 **写时复制（Copy-on-Write, COW）fork**。这是 xv6 实验中最具挑战性的实验之一，涉及虚拟内存管理、页表操作、引用计数和缺页异常处理。

| 序号 | 任务                         | 难度 | 状态 |
|------|------------------------------|------|------|
| 1    | 实现物理页引用计数           | hard | ✅    |
| 2    | 修改 `uvmcopy()` 共享物理页  | hard | ✅    |
| 3    | 修改 `vmfault()` 处理 COW 缺页 | hard | ✅    |
| 4    | 修改 `copyout()` 处理 COW 页 | hard | ✅    |

---

## 1. 实验背景与问题分析

### 1）原始 fork 的问题

 xv6 原始的 `fork()` 在 `uvmcopy()` 中为子进程逐页分配新物理内存，并完整拷贝父进程的每一页：

这带来了两个问题：

1. **性能问题**：父进程内存越大，fork 时间越长。分配 + 拷贝 128MB 内存需要数千次页操作。
2. **内存浪费**：Unix 编程范式是 `fork() + exec()`——子进程 fork 后几乎立即 exec，丢弃所有拷贝来的内存。大部分拷贝工作白做了。

### 2）COW 的核心思想

虚拟内存提供了一层间接性：内核可以通过修改 PTE 来拦截内存访问。COW fork 正是利用这个特性：

- **fork 时**：不分配新页，父子共享物理页；两个进程的 PTE 都标记为只读（清除 `PTE_W`）+ 设置 COW 标志
- **写操作时**：触发 page fault → 内核分配新页 → 拷贝内容 → 更新 PTE 为可写
- **只读页（如代码段）**：从未设置 `PTE_W`，永远共享，无需 COW

---

## 2. 实现方案设计

### 整体架构

```
fork()
  → uvmcopy()
      → 共享物理页（不分配不拷贝）
      → 设置 PTE_COW | PTE_R | PTE_U | PTE_V （注意：清除了 PTE_W）
      → incref(pa) 引用计数 +1

写操作触发 page fault (scause=15)
  → usertrap()
      → vmfault(pagetable, va, scause=15)
          → 检测 PTE_COW 标志
          → refcount==1?
              YES → 直接改 PTE 为可写（无其他进程共享）
              NO  → kalloc() 新页 → memmove() 拷贝 → 更新 PTE
          → kfree(old_pa) 旧页引用计数 -1

进程退出
  → uvmfree() → uvmunmap() → kfree(pa)
      → refcount-- → refcount==0? 真正释放 : 只减计数
```

### 需要修改的文件

| # | 文件 | 修改内容 |
|---|------|---------|
| 1 | `kernel/riscv.h` | 添加 `#define PTE_COW (1L << 8)` 使用 RSW 保留位 |
| 2 | `kernel/kalloc.c` | 添加 `refcount[]` 引用计数数组 + `incref()`/`krefcnt()` 函数 + 修改 `kalloc()`/`kfree()` |
| 3 | `kernel/defs.h` | 声明新增函数，更新 `vmfault()` 签名 |
| 4 | `kernel/vm.c` | 修改 `uvmcopy()`（共享）、`vmfault()`（COW 处理 + lazy alloc）、`copyout()`（COW 检测） |
| 5 | `kernel/trap.c` | 修改 `usertrap()` 传递 `r_scause()` 给 `vmfault()` |

---

## 3. 详细实现

### 第 1 步：PTE COW 标志位（kernel/riscv.h）

RISC-V PTE 的 bit 8 和 bit 9 是 RSW（Reserved for Software）位，操作系统可自由使用。选择 bit 8 作为 COW 标志：`#define PTE_COW (1L << 8)`

修改后的 PTE 标志位布局：

```
bit 8: PTE_COW (Copy-on-Write) ← 新增，用于标记共享的 COW 页
```

### 第 2 步：物理页引用计数（kernel/kalloc.c）

#### 设计思路

每个物理页用"物理页号"（`pa / PGSIZE`）作为数组索引，存储被多少进程页表引用。

关键函数：

| 函数 | 行为 |
|------|------|
| `kalloc()` | 分配页时设置 `refcount[idx] = 1` |
| `kfree(pa)` | `refcount[idx]--`；如果减到 0 才真正放回 free list |
| `incref(pa)` | `refcount[idx]++`（fork 共享页时调用） |
| `krefcnt(pa)` | 返回当前引用计数 |

#### 关键代码

**引用计数数组和锁：** 用 `refcount[MAX_PAGES]` 数组以物理页号为索引记录每个物理页的引用数，并用独立的 `ref_lock` 自旋锁保护并发访问。

**修改后的 kalloc()：** 分配物理页时，在原本的 free list 操作后，将对应 `refcount[idx]` 初始化为 1。

**修改后的 kfree()——COW 的核心：** 先通过 `ref_lock` 加锁，将对应物理页的引用计数减 1。**若减后仍 > 0**，说明还有其他进程共享该页，直接释放锁并返回（不归还物理页）。**只有当引用计数归零**时，才真正将该页放回 free list。这保证了共享页在有多个引用者时不会被提前释放。

**新增 incref()：** 在 `uvmcopy` 中父子进程共享物理页时调用，将引用计数加 1。同样受 `ref_lock` 保护。

### 第 3 步：修改 uvmcopy() — COW 共享（kernel/vm.c）

#### 设计思路

核心变化：**不分配新页，不拷贝内容**。而是让子进程的 PTE 指向和父进程相同的物理页，同时：

1. 清除两个进程的 `PTE_W`，设置 `PTE_COW`
2. 调用 `incref()` 增加物理页引用计数
3. 原本只读的页（无 `PTE_W`）保持不变，继续共享

#### 核心逻辑

```
for 每个用户页 (va = 0 → sz):
    pte = walk(old, va)          // 查父进程页表
    if pte 不存在 or 无效: 跳过
    
    flags = PTE_FLAGS(*pte)
    
    if PTE_W 存在 and PTE_U 存在:    // ★ 只对用户可写的页做 COW
        flags = (flags & ~PTE_W) | PTE_COW   // 清除写权限，标记 COW
        *pte 更新为 COW 版           // 父进程的 PTE 也改为只读
        
    mappages(new, va, pa, flags)     // 子进程映射同一物理页
    incref(pa)                       // 引用计数 +1
```

**关键细节分析**：

- `mappages()` 内部会 `panic("mappages: remap")` 如果 PTE 已有映射。子进程页表是新的（`uvmcreate()` 刚创建），所以不会触发。
- 父进程的 `*pte = PA2PTE(pa) | flags | PTE_V` 直接修改了父进程页表中的 PTE。这没问题，因为父进程正在执行 fork 系统调用，处于内核态。
- 区分"原本可写"和"原本只读"很关键：代码段（`PTE_R|PTE_X`）从来就没有 `PTE_W`，不应该设 COW 标志。试图写代码段的进程应该被 kill。

### 第 4 步：修改 vmfault() — COW 缺页处理（kernel/vm.c）

#### 设计思路

`vmfault()` 需要处理两种情况：
1. **懒分配（lazy allocation）**：PTE 不存在 → 分配零页（来自之前的 lazy lab）
2. **COW 缺页**：PTE 存在但有 `PTE_COW` 标志 → 分配新页拷贝

COW 缺页还需要区分：
- `scause=13`（Load page fault）：读 COW 页 → 共享读，安全
- `scause=15`（Store page fault）：写 COW 页 → 触发真正的拷贝

以及一个关键优化：如果 `refcount == 1`（只有自己在用），不需要分配新页——直接改 PTE 可写即可。

#### 核心逻辑

```
vmfault(pagetable, va, scause):
    if va >= p->sz: return 0        // 越界
    
    pte = walk(pagetable, va)
    
    // Case 1: PTE 不存在 → 懒分配（sbrk 延迟分配）
    if pte 不存在 or PTE_V 未设置:
        mem = kalloc()               // 分配新物理页
        mappages(va, mem, PTE_W|PTE_U|PTE_R)
        return mem

    // Case 2: COW 页（仅处理用户可访问的页 PTE_U 必须存在）
    if PTE_COW 存在 and PTE_U 存在:
        if scause == 13:             // 读缺页 → 共享读，直接返回
            return pa
        if scause == 15:             // 写缺页 → 真正拷贝
            if krefcnt(pa) == 1:     // ★ 只有自己在用，直接改可写
                *pte |= PTE_W, 清除 PTE_COW, sfence_vma()
                return pa
            else:
                mem = kalloc()       // 分配新页
                memmove(mem, pa)     // 拷贝内容
                更新 PTE 指向新页 + PTE_W, sfence_vma()
                kfree(old_pa)        // 旧页引用计数 -1
                return mem

    return 0  // 不可处理的缺页（如 guard page 被访问）
```

**优化分析**：`refcount == 1` 的优化非常重要。考虑场景：
- 父进程 fork 子进程
- 子进程先写某个 COW 页 → refcount 从 2 变 1（父进程不再共享该页）
- 父进程后来也写这个页 → refcount == 1，直接改 PTE 即可，无需分配新页

没有这个优化，每次写 COW 页都会分配新页，哪怕已经没有其他进程共享。

### 第 5 步：修改 usertrap()（kernel/trap.c）

将 `r_scause()` 的值传递给 `vmfault()`，让它区分读缺页（13）和写缺页（15）。`r_stval()` 给出触发缺页的虚拟地址，`r_scause()` 给出缺页类型。

### 第 6 步：修改 copyout() — 内核态写入 COW 页（kernel/vm.c）

#### 设计思路

`copyout()` 是内核向用户空间拷贝数据的函数。如果目标用户页是 COW 页（只读），内核直接写入会跳过 CPU 的页表保护检查（内核使用内核页表，不经过用户页表）。

因此 `copyout()` 必须在写之前主动检查并处理 COW：

```
copyout(pagetable, dstva, src, len):
    while len > 0:
        va0 = PGROUNDDOWN(dstva)
        pte = walk(pagetable, va0)
        
        // 如果页不存在、无效、或是 COW 页 → 调用 vmfault 处理
        if pte == 0 or PTE_V == 0 or PTE_COW 存在:
            vmfault(pagetable, va0, scause=15)   // 分配页或 COW 解析
            pte = walk(pagetable, va0)             // 重新获取 PTE
            
        // 验证页可写且用户可访问
        if PTE_W == 0 or PTE_U == 0: return -1
        
        pa0 = PTE2PA(*pte)
        memmove(pa0 + offset, src, n)              // 写入数据
```

**为什么 copyout 需要特殊处理？**

- 用户进程写 COW 页 → CPU 做页表遍历 → 发现 PTE_W=0 → 触发 page fault → usertrap 处理 ✅
- 内核 copyout 写用户页 → 内核使用自己的页表，不经过用户页表的权限检查 → 直接写成功但不安全 ❌

`cowtest` 的 `filetest` 专门测试这个场景：通过 pipe 让父子进程通信，`write()` 系统调用最终调用 `copyout()`。

---

## 4. 测试结果

### cowtest

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260723131740994.png" alt="image-20260723131740994" style="zoom:67%;" />

### usertests -q

```
$ usertests -q
```

![image-20260724163014357](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260724163014357.png)

---

## 5. 实验中遇到的问题和解决办法

### 问题 1：父进程 PTE 忘记更新导致 cowtest 失败

**现象**：simpletest 中 fork 后父进程写 COW 页不触发缺页，直接覆盖了共享页，导致子进程数据被破坏。

**原因**：在 `uvmcopy()` 中只设置了子进程 PTE 的 COW 标志，忘记清除父进程 PTE 的 `PTE_W`。父进程的 PTE 仍然可写，写操作不触发 page fault。

**解决**：在 `uvmcopy()` 中添加 `*pte = PA2PTE(pa) | flags | PTE_V` 来原地更新父进程的 PTE。

### 问题 2：mappages remap panic

**现象**：`fork()` 时 `mappages()` panic：`"mappages: remap"`。

**原因**：fork 的子进程继承了父进程的 PTE，某些页表条目已经存在。但实际上 `allocproc()` → `proc_pagetable()` → `uvmcreate()` 创建的是全新的空页表，不应该有已有映射。

**排查**：最终发现是之前某次测试中 `uvmcopy()` 失败但没有正确清理子进程页表（goto err 的路径问题），导致后续 fork 复用了未清理干净的页表。

**解决**：仔细检查 `uvmcopy()` 的 `err` 标签错误恢复路径，确保 `uvmunmap(new, 0, i/PGSIZE, 1)` 正确清理已映射的页。

### 问题 3：forkforktest 引用计数竞态

**现象**：`forkforktest` 有时通过有时失败。失败时父进程数据被修改。

**原因**：多核并发场景下，`incref()` 和 `kfree()` 对引用计数的操作存在竞态。例如：
1. CPU0 执行 `kfree(pa)`：读 refcount=2，准备减 1
2. CPU1 同时执行 `incref(pa)`：读 refcount=2，设为 3
3. CPU0 写入 refcount=1（覆盖了 CPU1 的修改）
4. 引用计数错误 → 过早释放 → use-after-free

**解决**：引入 `ref_lock` 自旋锁保护所有引用计数操作。`incref()`、`kfree()` 中的 refcount 修改、`krefcnt()` 都需持锁访问。

### 问题 4：copyout 忘记处理 COW 导致 filetest 失败

**现象**：`filetest` 报 `"error: read the wrong value"`。

**原因**：`copyout()` 直接把数据写到物理页，但目标页是 COW 只读页。虽然内核态可以绕过页表保护直接写物理地址，但这样写的是共享页，会破坏其他进程的数据。

**解决**：在 `copyout()` 中写数据前检查 PTE_COW 标志，如果有则先调用 `vmfault()` 触发 COW 处理。

### 问题 5：sfence_vma 遗漏导致 TLB 缓存旧 PTE

**现象**：修改 PTE 后，进程仍然触发同一个 page fault（无限循环）。

**原因**：修改 PTE 后没有刷新 TLB。RISC-V 的 TLB 缓存了"这个 VA 不可写"的旧条目，后续写操作仍然触发 fault。

**解决**：在 `vmfault()` 中修改 PTE 后调用 `sfence_vma()` 刷新 TLB。

---

## 6. 实验心得

### 1. 虚拟内存的间接层是整个操作系统的核心

COW 实验让我深刻体会到那句名言——"Any systems problem can be solved with a level of indirection"。通过在 PTE 上做文章（清除 W、设置 COW），内核可以"欺骗" CPU 在写操作时陷入内核，从而实现延迟拷贝。这种思想不仅用于 COW，也用于：

- **Lazy allocation**（上一实验）：sbrk 不分配物理页，访问时触发缺页
- **Demand paging**：从磁盘按需加载页面
- **Memory-mapped files**：map 文件到内存但不立即读取

### 2. 引用计数

引用计数看似简单（++、--），但在 COW 场景下有几个精妙之处：

- **refcount == 1 的优化**：如果只有自己在用，直接回收权限，避免不必要的分配
- **锁的粒度**：不能用 kmem.lock 保护 refcount（死锁风险），需要独立的 ref_lock
- **释放语义**：`kfree()` 不再"释放"，而是"减少引用"；只有当引用计数归零才真正放回 free list。这保持了与现有代码（`uvmunmap`、`uvmfree` 等）的兼容性

### 3. copyout 的特殊处理

内核用 `walkaddr()` 拿到物理地址后直接读写，绕过了用户页表的权限检查。COW 页在内核眼里就是可写的，但写入会破坏共享语义。这提醒我们：**内核态虽然拥有最高权限，但访问用户内存时必须尊重用户页表的语义**。

### 4. 完整调用链的理解

COW fork 的完整调用链非常长，但每一步都清晰：

```
fork()
  → kfork()                    kernel/proc.c
    → allocproc()              kernel/proc.c — 分配进程结构、页表
    → uvmcopy()                kernel/vm.c   — COW 共享物理页、设 PTE_COW
    → incref()                 kernel/kalloc.c — 引用计数 +1

写 COW 页：
  → store 指令 (CPU)
  → page fault (scause=15)    硬件
  → uservec (trampoline.S)    汇编
  → usertrap()                kernel/trap.c
    → vmfault()               kernel/vm.c
      → krefcnt()             kernel/kalloc.c — 检查引用计数
      → kalloc()              kernel/kalloc.c — 分配新页
      → memmove()             复制内容
      → kfree(old_pa)         kernel/kalloc.c — 旧页引用计数 -1
    → sfence_vma()            刷新 TLB
  → sret                      返回用户态继续执行 store
```

---

## 实验总结

​       通过实现 COW，我获得了以下关键收获：

1. **虚拟内存间接层的威力**：通过修改 PTE 标志位（清除 W、设置 COW），可以在不拷贝内存的情况下实现 fork，在真正需要写入时才分配新页。这就是"indirection solves everything"的具体体现。

2. **引用计数的精妙**：简单的计数器实现，但需要考虑并发安全（锁）、边界情况（refcount==1 优化）、以及与现有 kfree/kalloc 接口的兼容性。

3. **页表操作的细节**：PTE 标志位的操作、TLB 刷新（sfence_vma）、RSW 位的使用——这些都是日后理解 MMU、页表隔离等高级主题的基础。

4. **内核态与用户态的交织**：copyout 的特殊处理揭示了一个重要事实：内核访问用户内存时必须考虑用户页表的语义，不能因为内核态有最高权限就绕过保护机制。

   <img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260724165321966.png" alt="image-20260724165321966" style="zoom:50%;" />

---

*实验报告基于 MIT 6.1810 Fall 2025 Lab: Copy-on-Write Fork for xv6*
