# Lab: Page Tables — 实验报告

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/pgtbl.html
> **学生**: 赵恩泽
> **完成时间**: 2026/7/17

---

## 实验概述

本实验是 xv6 系列的第三个实验，深入探索 RISC-V 页表机制。包含 **1 个分析练习**和 **3 个编码练习**。

| 序号 | 练习                              | 难度          | 状态 |
| ---- | --------------------------------- | ------------- | ---- |
| 0    | Inspect a user-process page table | easy          | ✅    |
| 1    | Speed up system calls             | easy          | ✅    |
| 2    | Print a page table                | easy          | ✅    |
| 3    | Use superpages                    | moderate/hard | ✅    |

---

## 0. Inspect a user-process page table（easy）— 用户进程页表分析

### 1）实验目的

- 理解 RISC-V Sv39 三级页表结构
- 掌握 PTE 权限位（V/R/W/X/U/A/D/G）的含义
- 理解用户进程地址空间布局
- 学会从页表 dump 推测页面的逻辑内容

### 2）实验步骤

运行 `make qemu`，执行 `pgtbltest`，得到以下输出：

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260717125413528.png" alt="image-20260717125413528" style="zoom:67%;" />

逐项分析各 PTE 的权限位和逻辑内容：

#### 前 10 页（低地址区域）

| va       | perm  | 分解                                          | 逻辑内容               |
| -------- | ----- | --------------------------------------------- | ---------------------- |
| 0x0      | 0x5B  | V+R+X+U+D（可读可执行，用户可访问，脏位）     | 用户代码段（text）首页 |
| 0x1000   | 0x5B  | 同上                                          | 用户代码段后续页       |
| 0x2000   | 0x17  | V+R+W+U（可读可写，用户可访问，无执行）       | 用户数据段（data/bss） |
| 0x3000   | 0x7   | V+R+W（无可执行，无用户访问 = 栈守卫页）      | 栈守卫页（guard page） |
| 0x4000   | 0xD7  | V+R+W+U+A+D（可读可写，用户可访问，A/D 置位） | 用户栈首页             |
| 0x5000+  | 0x0   | 无效                                          | 未映射（堆尚未扩展）   |

#### 后 10 页（高地址区域，靠近 MAXVA）

| va              | perm  | 分解                      | 逻辑内容                |
| --------------- | ----- | ------------------------- | ----------------------- |
| 0x3FFFFF6000~D000 | 0x0 | 无效                      | 未映射（含 USYSCALL）   |
| 0x3FFFFFE000    | 0xC7  | V+R+W+A+D，无 U           | TRAPFRAME               |
| 0x3FFFFFF000    | 0x4B  | V+R+X+D，无 U，无 W       | TRAMPOLINE              |

### 3）实验中遇到的问题和解决办法

- **权限位解读**：初始容易混淆 A（Accessed）和 D（Dirty）位。RISC-V 手册说明 A 和 D 位由硬件自动管理——A 在页面被访问时置位，D 在页面被写入时置位。内核可以检查这些位来实现页面换出算法，但 xv6 没有实现 swap，所以仅用于理解。

- **栈守卫页的识别**：perm=0x7 有 R+W 却没有 U 位，初看很困惑——为什么用户地址空间里有页不让用户访问？查看 `kernel/exec.c` 发现 xv6 在 exec 时使用 `uvmclear()` 清除栈守卫页的 PTE_U 位，这样一旦用户栈溢出访问到此页就会触发 page fault。

### 4）实验心得

​      通过对 `print_pgtbl` 输出的逐行分析，我对 RISC-V Sv39 页表有了直观的理解。特别是发现了 xv6 进程地址空间的几个巧妙设计：

1. **页表项既是数据也是元数据**：PTE 的低 10 位不仅是权限控制，硬件还会自动更新 A/D 位，无需内核参与。
2. **栈守卫页通过清除 U 位实现**：不需要额外的物理页来当"哨兵"，只需在页表层面修改一个位。

---

## 1. Speed up system calls（easy）— USYSCALL 共享内存

### 1）实验目的

- 理解内核态与用户态共享内存的机制
- 掌握 `mappages()` 的使用方法
- 学习进程生命周期中新增页面的管理
- 消除不必要的内核陷入，提升系统调用性能

### 2）实验步骤

#### 设计思路

​      在用户地址空间的高端（TRAPFRAME 下方）映射一个只读页 USYSCALL，内核在进程创建时初始化其中的 `struct usyscall { int pid; }`，用户态通过 `ugetpid()` 直接读取。整个生命周期参考 trapframe 的管理模式。

#### 修改文件列表

| #    | 文件              | 修改内容                                                   |
| ---- | ----------------- | ---------------------------------------------------------- |
| 1    | `kernel/proc.h`   | struct proc 中添加 `struct usyscall *usyscall;` 字段        |
| 2    | `kernel/proc.c`   | allocproc() 中分配 + proc_pagetable() 中映射 + kfork() 中更新 |
| 3    | `kernel/proc.c`   | freeproc() 和 proc_freepagetable() 中释放                   |

#### 关键代码

**allocproc() — 分配 USYSCALL 物理页**：

```c
if((p->usyscall = (struct usyscall *)kalloc()) == 0){
  freeproc(p);
  release(&p->lock);
  return 0;}
p->usyscall->pid = p->pid;
```

**proc_pagetable() — 映射到用户地址空间**：

```c
if(mappages(pagetable, USYSCALL, PGSIZE,
            (uint64)(p->usyscall), PTE_R | PTE_U) < 0){
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmfree(pagetable, 0);
  return 0;}
```

权限选择 `PTE_R | PTE_U` —— 用户可读但不可写（防止篡改 PID），不可执行（数据页）。

**kfork() — 子进程继承后更新 PID**：

```c
np->usyscall->pid = np->pid;  // 子进程有不同的 PID
```

**释放路径**：

- `freeproc()` 中 `kfree(p->usyscall)` 释放物理页
- `proc_freepagetable()` 中 `uvmunmap(pagetable, USYSCALL, 1, 0)` 解除映射

#### 测试

![image-20260717134304384](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260717134304384.png)

### 3）实验中遇到的问题和解决办法

- **fork 后子进程 PID 错误**：最初以为 `uvmcopy()` 会自动复制 USYSCALL 页并更新 pid，但 `uvmcopy()` 只是逐页复制物理内存，不知道页面内容的语义。需要在 fork 中显式更新 `np->usyscall->pid = np->pid`。
- **多次释放usyscall物理内存**：一开始我没有搞清楚freeproc()和proc_freepagetable()的区别，在两个函数内都释放了一次共享页的内存，导致编译报错。后来看了看报错理解了这两个函数一个用来释放物理页，一个用来解除映射。

### 4）实验心得

   传统的 `getpid()` 每次调用都需要走完整的 ecall → usertrap → syscall → sys_getpid → return 路径，涉及特权级切换、寄存器保存恢复、TLB 刷新等。而 `ugetpid()` 只是一次普通的内存读取（`u->pid`），零开销。

---

## 2. Print a page table（easy）— 实现 vmprint()

### 1）实验目的

- 掌握递归遍历 RISC-V 三级页表的算法
- 理解叶子 PTE 与中间 PTE 的区别
- 学会通过 `PTE_LEAF()` 宏判断超级页
- 实现可视化页表调试工具

### 2）实验步骤

#### 设计思路

实现递归函数遍历三级页表：
1. 遍历当前页表的 512 个 PTE
2. 跳过无效 PTE（PTE_V=0）
3. 根据当前深度打印缩进 + PTE 信息
4. 如果 PTE 是中间节点（PTE_LEAF=0），递归进入下一级

关键是在递归时传递虚拟地址基址，以便正确计算每个 PTE 对应的虚拟地址。

#### 实现代码

```c
static void
vmprint_level(pagetable_t pagetable, uint64 va_base, int level)
{
  for(int i = 0; i < 512; i++){//遍历二级页表
    pte_t pte = pagetable[i];
    if((pte & PTE_V) == 0)//页表项有效
      continue;
    uint64 va = va_base | ((uint64)i << PXSHIFT(level));//虚拟地址
    for(int d = 2; d > level; d--)
      printf(" ..");
    printf("..%p: pte %p pa %p\n", (void*)va, (void*)pte, (void*)PTE2PA(pte));
    if(PTE_LEAF(pte) == 0 && level > 0){// 非叶子 → 递归进入下一级
      pagetable_t child = (pagetable_t)PTE2PA(pte);
      vmprint_level(child, va, level - 1);}}
}
```

其中 `PXSHIFT(level)` = `PGSHIFT + 9*level`，用于计算各级索引对应的地址偏移：
- Level 2: shift = 12 + 18 = 30（每项覆盖 1GB）
- Level 1: shift = 12 + 9 = 21（每项覆盖 2MB）
- Level 0: shift = 12（每项覆盖 4KB）

#### 输出结果

![image-20260717210235211](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260717210235211.png)

#### 各叶子页解析

| 叶子 VA               | perm  | 内容              | 与 print_pgtbl 的对应           |
| --------------------- | ----- | ----------------- | ------------------------------- |
| 0x0                   | 0x5B  | 用户代码（text）  | va 0x0                          |
| 0x1000                | 0x5B  | 用户代码          | va 0x1000                       |
| 0x2000                | 0xD7  | 用户数据（data）  | va 0x2000                       |
| 0x3000                | 0x07  | 栈守卫页（无U）    | va 0x3000                       |
| 0x4000                | 0xD7  | 栈/堆页           | va 0x4000                       |
| 0x3FFFFFD000          | 0x13  | USYSCALL（R+U）    | 实现前为 0x0，实现后有效         |
| 0x3FFFFFE000          | 0xC7  | TRAPFRAME（无U）   | va 0xFFFFE000                   |
| 0x3FFFFFF000          | 0x4B  | TRAMPOLINE（无U）  | va 0xFFFFF000                   |

vmprint 的优势在于展示了完整的页表树结构，包括 L2 和 L1 的中间节点。
### 3）实验中遇到的问题和解决办法

- **虚拟地址计算错误**：最初用 `i * PGSIZE * 512` 之类的简单乘法计算 va，忽略了三级页表每级覆盖范围不同。修正为用 `PXSHIFT(level)` 计算各级偏移量。
- **".." 缩进方向错误**：初始实现缩进随深度增加而增加，但输出示例是从外到内缩进，即 L2 缩进最少、L0 缩进最多。调整缩进循环为 `for(d = 2; d > level; d--)` 后正确。

### 4）实验心得

​       手写递归页表遍历让我对 Sv39 的地址转换流程有了肌肉记忆。之前看文档只知道"VPN[2]→VPN[1]→VPN[0]→offset"，但亲自实现后才发现很多细节：

1. **PTE_LEAF 是关键判断**：RISC-V 规范中，中间页表 PTE 只有 V 位，不设 R/W/X；非叶子就是中间页表。这个设计很优雅——不需要额外标志位来区分。
2. **PXSHIFT 的规律**：`PXSHIFT(level) = 12 + 9*level`，随着 level 降低，每次右移 9 位——正好对应 VPN 字段从高到低的提取。

---

## 3. Use superpages（moderate/hard）— 实现 2MB 大页

### 1）实验目的

- 理解 RISC-V Sv39 超级页（megapages）的硬件机制
- 掌握 2MB 物理内存块的分配与释放
- 学习 sbrk 扩展时的优化策略
- 实现超级页的部分释放降级（demote）
- 理解 fork 时超级页的复制

### 2）实验步骤

#### 设计思路

1. **物理内存管理**：从 PHYSTOP 向下预留几个 2MB 块，实现 `superalloc()`/`superfree()`
2. **sbrk 扩展**：在 `uvmalloc()` 中检测扩展大小和地址对齐，满足条件时使用超级页
3. **fork 支持**：在 `uvmcopy()` 中识别超级页，分配新的 2MB 块并 `memmove`
4. **部分释放**：在 `uvmunmap()` 或 `uvmdealloc()` 中检测部分释放，降级超级页为 512 个 4KB 普通页

#### 修改文件

| #    | 文件               | 修改内容                                        |
| ---- | ------------------ | ----------------------------------------------- |
| 1    | `kernel/kalloc.c`  | 添加 superalloc() / superfree() / superinit()    |
| 2    | `kernel/defs.h`    | 声明 superalloc / superfree / superinit          |
| 3    | `kernel/main.c`    | 在 kinit() 后调用 superinit()                    |
| 4    | `kernel/vm.c`      | uvmalloc 使用超级页 / uvmunmap 释放超级页        |
| 5    | `kernel/vm.c`      | uvmcopy 复制超级页 / demote 降级处理             |

#### 关键代码

**superalloc() / superfree()**：

管理 2MB 对齐物理块的独立 freelist。

```c
#define NSUPERPAGES 4

struct superrun { struct superrun *next; };
struct { struct spinlock lock; struct superrun *freelist; } supermem;

void *superalloc(void) { /* 从 supermem.freelist 取一块 */ }
void superfree(void *pa) { /* 归还到 supermem.freelist */ }
```

**uvmalloc() — 超级页分配**：

```c
if((a % SUPERPGSIZE) == 0 && (newsz - a) >= SUPERPGSIZE){
  mem = superalloc();
  if(mem){
    sz = SUPERPGSIZE;
    if(mappages(pagetable, a, sz, (uint64)mem, PTE_R|PTE_U|xperm) == 0)
      continue;  // 超级页成功
    superfree(mem);
  }
}
// fallback: 普通 4KB 页
```

**uvmcopy() — 超级页 fork**：

```c
if(PTE_LEAF(*pte) && (pa % SUPERPGSIZE) == 0){
  szinc = SUPERPGSIZE;
  mem = superalloc();
  memmove(mem, (char*)pa, SUPERPGSIZE);
  mappages(new, i, SUPERPGSIZE, (uint64)mem, flags);
  continue;
}
```

**超级页降级（demote）**：

当 sbrk(-PGSIZE) 释放超级页的一部分时，将超级页拆分为 512 个 4KB 页：

```c
static void
superpage_demote(pagetable_t pagetable, uint64 va)
{
  pte_t *pte = walk(pagetable, va, 0);
  uint64 pa = PTE2PA(*pte);
  int flags = PTE_FLAGS(*pte);

  pagetable_t l0 = (pagetable_t)kalloc();
  memset(l0, 0, PGSIZE);
  for(int i = 0; i < 512; i++)
    l0[i] = PA2PTE(pa + i * PGSIZE) | flags | PTE_V;
  *pte = PA2PTE((uint64)l0) | PTE_V;
  sfence_vma();
}
```

降级后，超级页的 2MB 物理块被拆分为 512 个独立 4KB 页，后续可以用 `uvmunmap` 逐个释放。

#### 测试

![image-20260719192354488](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260719192354488.png)

### 3）实验中遇到的问题和解决办法

- **降级时机**：最初在 `uvmdealloc()` 中做降级，但发现 `uvmunmap()` 也需要处理（`proc_freepagetable` 调用 `uvmunmap` 释放所有页）。最终在两个路径都添加了检测。
- **superpg_free 测试失败**：降级后忘记调用 `sfence_vma()` 刷新 TLB，导致 CPU 仍使用旧的超级页 TLB 条目访问已降级的地址。添加 `sfence_vma()` 后解决。

### 4）实验心得

超级页的实现让我体会到操作系统中"性能 vs 复杂度"的经典权衡：

1. **收益**：一个超级页替代 1 个 L1 PTE + 1 个 L0 页表（512 个 PTE）+ 512 次 4KB 分配。内存节省显著（512 × 8 bytes ≈ 4KB 仅页表），TLB 覆盖率提升 512 倍。
2. **代价**：引入降级逻辑、双重分配器（kalloc + superalloc）、fork/exit 中的特殊处理。代码复杂度明显增加。

---

## 实验总结

本次 Lab: Page Tables 是 xv6 系列中深入虚拟内存的第一个实验。我获得了以下关键收获：

1. **页表的"双重视角"**：页表既是硬件（MMU 用来做地址转换），又是软件（内核通过 PTE 管理权限和映射）。`vmprint` 的实现让我掌握了如何程序化地遍历这个数据结构。

2. **共享内存的性能哲学**：USYSCALL 展示了性能优化的核心思想——将频繁操作从内核移到用户态。`flexSC` 等学术论文甚至提出完全消除系统调用的内核旁路方案。

3. **超级页的工程权衡**：2MB 大页需要独立的分配器、降级逻辑、fork 支持。但它带来的 TLB 效率提升对大型程序（数据库、JVM）非常显著。

4. **调试能力**：通过 `vmprint` 可视化页表，通过 `pgpte` 检查单个 PTE，这些工具在后两个实验（cow、mmap）中会非常有用。

   <img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260719193217043.png" alt="image-20260719193217043" style="zoom:50%;" />

---

*实验报告基于 MIT 6.1810 Fall 2025 Lab: Page Tables*
