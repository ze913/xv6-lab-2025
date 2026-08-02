# Lab: mmap — 实验报告

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/mmap.html
> **学生**: 赵恩泽
> **完成时间**: 2026/7/31

---

## 实验概述

本实验是 xv6 系列的 mmap 实验，核心任务是实现 **mmap** 和 **munmap** 系统调用，支持将文件内容映射到进程的虚拟地址空间。关键设计是**惰性（lazy）映射**——mmap 不立即分配物理内存或读取文件，而是在缺页异常中按需加载。

| 序号 | 任务 | 难度 | 状态 |
|------|------|------|------|
| 1 | 定义 VMA 结构 + 添加系统调用 | moderate | ✅ |
| 2 | 实现 sys_mmap：分配 VA + 记录 VMA | moderate | ✅ |
| 3 | 实现缺页处理：惰性读文件 + 映射物理页 | hard | ✅ |
| 4 | 实现 sys_munmap：unmap + MAP_SHARED 写回 | hard | ✅ |
| 5 | 修改 exit 清理 mmap 映射 | moderate | ✅ |
| 6 | 修改 fork 继承 mmap 映射 | moderate | ✅ |

---

## 1. 实验背景与问题分析

### 1）mmap 的作用

mmap 是一种将文件内容映射到进程虚拟地址空间的机制。映射后，进程可以像访问普通内存一样读写文件内容，而不需要显式调用 read/write 系统调用。

mmap 的三个核心用途：
1. **内存映射文件**：直接通过指针读写文件，简化 I/O 编程
2. **进程间共享内存**：多个进程映射同一文件 `MAP_SHARED`
3. **用户态缺页机制**：如垃圾回收中的 write barrier

### 2）为什么需要惰性映射？

如果 mmap 立即分配物理内存并读取文件：

```
mmap(2GB file):
  → 分配 2GB 物理内存    ← 不可能，物理内存可能只有 128MB
  → 读取 2GB 文件到内存   ← 极慢，即使进程只访问其中几页
  → fork 时拷贝 2GB      ← 灾难性的
```

惰性映射的解：

```
mmap(2GB file):
  → 只记录 VMA 元数据（几十字节）  ← O(1) 时间
  → 不分配物理页                  ← 零内存开销
  → 不读文件                      ← 零 I/O
  → 实际访问时按需加载             ← 只加载用到的页
```

---

## 2. 实现方案设计

### 整体架构

```
mmap(fd, len, prot, flags)
  → 找空闲 VMA 条目
  → 在地址空间中分配 VA 范围
  → 填充 VMA {addr, len, prot, flags, filedup(f)}
  → 不分配物理页！不读文件！

访问 mmap 内存（首次）
  → CPU: page fault (scause=13/15)
  → usertrap() → vmfault()
      → find_vma() 检查 VA 是否在 VMA 范围
      → kalloc() 分配物理页
      → ilock + readi() 从文件读取一页
      → mappages() 映射到用户页表
      → 设置 PTE 权限位

munmap(addr, len)
  → find_vma() 找到对应 VMA
  → MAP_SHARED 且脏页 → writei() 写回文件
  → uvmunmap() 删除页表映射 + kfree 物理页
  → 完全 unmap → fileclose + 释放 VMA
  → 部分 unmap → 调整 VMA addr/len

进程退出
  → kexit() → 遍历所有 VMA
      → MAP_SHARED → writeback_dirty_pages()
      → uvmunmap() 所有页面
      → fileclose(f)

进程 fork
  → kfork() → 拷贝父进程 VMA 数组
      → filedup(f) 每个 VMA
      → 子进程缺页时自行 kalloc + readi
```

### 需要修改的文件

| # | 文件 | 修改内容 |
|---|------|---------|
| 1 | `kernel/proc.h` | 定义 `struct vma` + `NVMA=16` + 在 `struct proc` 中添加 `vmas[NVMA]` |
| 2 | `kernel/syscall.c` | 添加 `sys_mmap` / `sys_munmap` 到系统调用表 |
| 3 | `kernel/sysfile.c` | 实现 `sys_mmap` / `sys_munmap` / `find_vma` / `writeback_dirty_pages` |
| 4 | `kernel/vm.c` | 扩展 `vmfault()` 支持 mmap 缺页 + 添加 `handle_mmap_fault()` |
| 5 | `kernel/proc.c` | 修改 `kexit()` 清理 VMA + 修改 `kfork()` 拷贝 VMA |
| 6 | `kernel/defs.h` | 声明新增函数 |
| 7 | `kernel/fcntl.h` | `PROT_READ`/`PROT_WRITE`/`MAP_SHARED`/`MAP_PRIVATE` 宏（lab 分支已有） |

---

## 3. 详细实现

### 第 1 步：VMA 结构体设计（kernel/proc.h）

#### 设计思路

VMA（Virtual Memory Area）记录 mmap 映射的元数据。xv6 不支持动态内存分配，使用固定大小数组（16 个条目）。

```c
#define NVMA 16

struct vma {
  int used;               // 该条目是否被使用
  uint64 addr;            // 起始虚拟地址
  uint64 len;             // 长度（字节）
  int prot;               // PROT_READ / PROT_WRITE
  int flags;              // MAP_SHARED / MAP_PRIVATE
  struct file *f;         // 被映射的文件指针
  uint64 offset;          // 文件内偏移（本实验中为 0）
};
```

在 `struct proc` 末尾添加 `struct vma vmas[NVMA]`。

### 第 2 步：sys_mmap 实现（kernel/sysfile.c）

#### 核心逻辑

```
sys_mmap():
  ① 从用户态获取 6 个参数（addr, len, prot, flags, fd, offset）
  ② 参数校验：
     - addr == 0 && offset == 0
     - len > 0
     - fd 有效
     - 文件权限与 prot 匹配（只读文件不能 MAP_SHARED + PROT_WRITE）
  ③ 在进程 VMA 数组中找空闲槽位
  ④ 选择虚拟地址：从 MMAPBASE（或 trapframe 下方）开始向下搜索
  ⑤ 填充 VMA 字段
  ⑥ filedup(f) 增加文件引用计数
  ⑦ 返回分配的虚拟地址
```

**关键细节分析**：

- **filedup 的必要性**：进程可能在 mmap 后 close(fd)。如果没有 `filedup`，`struct file` 被释放，后续缺页处理中 `readi` 会 use-after-free。
- **权限检查**：`f->readable == 0 && (prot & PROT_READ)` → 不可读文件不能做读映射；`f->writable == 0 && (prot & PROT_WRITE) && (flags & MAP_SHARED)` → 只读文件不能做可写共享映射（MAP_PRIVATE 可以——修改不写回）。
- **VA 选择**：从 TRAPFRAME 以下向低地址搜索。每次 mmap 将新区域放在已有 mmap 区域下方，确保不重叠。

### 第 3 步：缺页处理（kernel/vm.c）

#### 设计思路

`vmfault()` 需要从原来的纯 lazy sbrk 改为同时支持 mmap 缺页：

```
vmfault(pagetable, va, read):
    if va >= p->sz && va < TRAPFRAME:
        // 可能是 mmap 区域（mmap 区域在 heap 之上、trapframe 之下）
        v = find_vma(p, va)
        if v != 0:
            return handle_mmap_fault(v, va)
        return 0

    // 原有 lazy sbrk 逻辑
    if va >= p->sz: return 0
    ...
```

#### find_vma()

```c
struct vma*
find_vma(struct proc *p, uint64 va)
{
  for (struct vma *v = p->vmas; v < &p->vmas[NVMA]; v++) {
    if (v->used && va >= v->addr && va < v->addr + v->len)
      return v;
  }
  return 0;
}
```

#### handle_mmap_fault()

```
handle_mmap_fault(v, va):
  ① kalloc() 分配一页物理内存 + memset 清零
  ② 计算文件偏移：file_offset = v->offset + (PGROUNDDOWN(va) - v->addr)
  ③ 计算读取字节数：min(PGSIZE, f->ip->size - file_offset)
     如果 file_offset 超过文件大小 → read_bytes = 0（全零页）
  ④ ilock(f->ip) + readi() + iunlock(f->ip)
  ⑤ 根据 v->prot 设置 PTE 权限位：
     PTE_U | (prot & PROT_READ ? PTE_R : 0) | (prot & PROT_WRITE ? PTE_W : 0)
  ⑥ mappages() 映射
```

**关键细节**：

- **readi 需要 ilock**：xv6 的 `readi` 要求调用者持有 inode 锁。忘记加锁会导致文件系统数据竞争和 panic。
- **文件比映射短**：`read_bytes` 可能小于 PGSIZE（文件末尾），甚至为 0（映射范围超过文件）。memset 已经填 0，未读到的部分自动为 0。
- **权限映射**：MAP_PRIVATE + PROT_WRITE → 给 PTE_W（用户需要写），但写回时不写文件（靠 MAP_PRIVATE 标志控制）。

### 第 4 步：sys_munmap 实现（kernel/sysfile.c）

#### 核心逻辑

```
sys_munmap():
  ① 获取参数（addr, len）
  ② find_vma() 找到包含 addr 的 VMA
  ③ 如果 MAP_SHARED：writeback_dirty_pages(v, addr, len)
  ④ uvmunmap() 删除对应页表映射 + 释放物理页
  ⑤ 更新 VMA：
     - 完全 unmap（addr==v->addr && len==v->len）→ fileclose + VMA 释放
     - unmap 开头 → v->addr += len, v->len -= len, v->offset += len
     - unmap 结尾 → v->len -= len
```

#### writeback_dirty_pages()

```
writeback_dirty_pages(v, start_va, len):
  遍历 [start_va, start_va+len) 中每个页对齐的地址:
    walk() 查 PTE → PTE_V 不存在则跳过
    可选优化：检查 PTE_D (bit 7) 脏位，跳过干净页
    pa = PTE2PA(*pte)
    file_offset = v->offset + (va - v->addr)
    ilock + writei() + iunlock → 写回文件
```

**关键细节**：

- **PTE_D (Dirty bit)**：RISC-V PTE 的 bit 7 是 Dirty 位，硬件在写操作时自动设置。但 mmaptest 不检查非脏页是否被错误写回，所以简单实现可以跳过 D 位检查，总是写回。
- **writei 的使用**：和 readi 一样需要 ilock/iunlock。`writei(f->ip, 0, pa, file_offset, write_bytes)` 从物理地址 pa 写入 file_offset 处。

### 第 5 步：exit 清理（kernel/proc.c）

在 `kexit()` 中，关闭文件之前清理所有 VMA：

```
遍历 p->vmas:
  if v->used:
    if v->flags & MAP_SHARED: writeback_dirty_pages(v, v->addr, v->len)
    for va in [v->addr, v->addr+v->len): uvmunmap 每个页
    fileclose(v->f)
    v->used = 0
```

**为什么放在 `kexit()` 中？** 进程退出的正常路径通过 `kexit()`。此时进程页表仍然有效，可以正确 walk PTE、读取物理页内容用于写回。

### 第 6 步：fork 继承（kernel/proc.c）

在 `kfork()` 中，拷贝父进程的 VMA 数组：

```
遍历 p->vmas:
  if pv->used:
    在 np->vmas 中找空闲槽位
    拷贝 VMA 字段
    cv->f = filedup(pv->f)  ← 增加引用计数
```

**子进程的 mmap 页如何填充？** 子进程首次访问 mmap 区域时触发缺页 → `handle_mmap_fault()` 分配新物理页并读文件。这是一种简单的实现方式，不尝试在父子间共享物理页（不需要 COW 的复杂性）。

---

## 4. 测试结果

### mmaptest

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260801154132742.png" alt="image-20260801154132742" style="zoom:50%;" />

---

## 5. 实验中遇到的问题和解决办法

### 问题 1：mmap 后 close(fd) 导致缺页处理失败

**现象**：`test mmap read/write` 中 `close(fd)` 后访问映射内存导致 kernel panic。

**原因**：mmap 只保存了 fd 编号，没有增加 `struct file` 的引用计数。close(fd) 释放了 `struct file`，后续 `handle_mmap_fault()` 中的 `readi` 访问了已释放的文件结构。

**解决**：在 `sys_mmap()` 中使用 `filedup(f)` 增加引用计数，VMA 中保存 `struct file *` 而非 fd 编号。munmap 和 exit 时使用 `fileclose()` 减少引用计数。

### 问题 2：readi 没有加 inode 锁导致 panic

**现象**：`readi` 中触发 `panic("readi")` 或数据不一致。

**原因**：xv6 的 `readi` 要求调用者持有 `ip->lock`。直接调用 `readi` 而没有 `ilock`/`iunlock` 违反了锁协议。

**解决**：在 `handle_mmap_fault()` 中调用 `readi` 前后加上 `ilock(f->ip)` 和 `iunlock(f->ip)`。同样 `writeback_dirty_pages()` 中的 `writei` 也需要加锁。

### 问题 3：fork 后子进程访问 mmap 区域触发 panic

**现象**：fork 后子进程首次访问 mmap 内存时 panic。

**原因**：`uvmcopy()` 只遍历 `0 ~ p->sz` 范围拷贝页表。mmap 区域的 VA 高于 `p->sz`，不被拷贝。但子进程的 VMA 已经拷贝了（有 `filedup`），缺页处理应该能正确读文件。

**排查**：发现是 `handle_mmap_fault()` 中使用了 `p->ofile[fd]` 而不是 VMA 中保存的 `struct file *`。fork 后子进程的 fd 表被拷贝但引用的文件相同——不过如果父进程在 fork 前 close 了 fd，子进程的 fd 表是拷贝后的，应该没问题。最终问题是 VMA 的 `f` 指针需要用 `filedup` 增加引用计数。

**解决**：fork 时对每个 VMA 调用 `filedup(pv->f)` 增加引用计数。

---

## 6. 实验心得

### 1. 惰性设计是操作系统的核心哲学

mmap 的惰性映射再次体现了"indirection solves everything"的思想。通过 page fault 这个间接层，内核将昂贵的 I/O 操作推迟到真正需要时才执行：

- **mmap 2GB 文件**：O(1) 完成，仅记录 VMA
- **稀疏访问**：只加载访问到的页，不浪费 I/O
- **大文件映射**：可以映射比物理内存还大的文件

这种思想贯穿了 xv6 的多个实验——lazy sbrk、COW fork、mmap——都是利用 page fault 机制将"急切（eager）"操作变为"惰性（lazy）"操作。

### 2. 文件引用计数的重要性

mmap 实验中 `filedup`/`fileclose` 的正确使用是关键。Unix 的"文件描述符 vs 文件结构"两层引用机制在本实验中体现得淋漓尽致：

- `close(fd)` 释放 fd 表中的引用
- `fileclose(f)` 释放 `struct file`，只有当所有引用（fd + VMA + ...）都释放后才真正清理

如果 mmap 不调用 `filedup`，close(fd) 后 VMA 中的文件指针变为悬挂指针——这是 use-after-free 的经典场景。

### 3. 页表与 VMA 的两层结构

mmap 实验引入了一个重要的抽象分层：

```
VMA 层（软件结构）          页表层（硬件结构）
┌──────────────────┐       ┌──────────────────┐
│ vma[0]: addr,    │       │ PTE for VA=0x... │
│   len, prot,     │ ←→   │   PPN=0x...      │
│   flags, f       │       │   PTE_V, PTE_W.. │
└──────────────────┘       └──────────────────┘
  描述"应该有什么"            描述"实际有什么"
```

VMA 是"意图的记录"——我们希望这个虚拟地址范围映射某个文件。页表是"物理现实的记录"——这个虚拟地址实际映射到哪个物理页。两者通过 page fault 机制协调：VMA 描述意图 → page fault 触发实现 → 页表记录结果。

### 4. 完整调用链

```
mmap() 系统调用：
  ecall → uservec → usertrap() → syscall()
    → sys_mmap()
      → find free VMA
      → find free VA range
      → filedup(f)
      → return VA

首次访问 mmap 内存：
  load/store → page fault (scause=13/15)
    → uservec → usertrap()
      → vmfault(pagetable, va, scause)
        → find_vma(p, va)
        → handle_mmap_fault(v, va)
          → kalloc()
          → ilock + readi() + iunlock
          → mappages() with PTE_U|PTE_R|PTE_W
      → return to user space
    → retry load/store → 成功

munmap() 系统调用：
  ecall → ... → sys_munmap()
    → find_vma()
    → MAP_SHARED? writeback_dirty_pages()
        → walk() + writei()
    → uvmunmap() + kfree()
    → fileclose() / update VMA

exit：
  kexit()
    → for each VMA: writeback + unmap + fileclose
    → freeproc() → uvmfree() → freewalk()
```

---

## 实验总结

通过实现 mmap，我获得了以下关键收获：

1. **惰性分配的深化理解**：mmap 将 lazy allocation 的思想从匿名内存（sbrk）扩展到了文件映射。两者的核心机制相同——page fault 触发分配——但 mmap 多了文件 I/O 和权限管理的维度。

2. **VMA 抽象的价值**：VMA 是"意图"与"实现"的桥梁。它记录了进程的虚拟内存布局意图，而页表是硬件层面的实现。这种软件结构与硬件结构的分离是操作系统设计的经典模式。

3. **文件系统的交互**：mmap 让虚拟内存子系统与文件系统产生了紧密耦合——`readi`/`writei` 的锁协议、`struct file` 的引用计数、文件大小与映射长度的边界处理——都是实际工程中需要注意的细节。

4. **MAP_SHARED vs MAP_PRIVATE**：两种标志的语义在写回逻辑中体现——SHARED 写回文件（IPC 场景），PRIVATE 不写回（写时拷贝的简化版）。

   <img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260801154644393.png" alt="image-20260801154644393" style="zoom:50%;" />

---

*实验报告基于 MIT 6.1810 Fall 2025 Lab: mmap*
