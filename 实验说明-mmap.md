# Lab: mmap — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/mmap.html
> **实验目的**: 深入理解虚拟内存与文件系统的交互机制，通过实现 mmap 和 munmap 系统调用来掌握内存映射文件（memory-mapped files）、惰性分配（lazy allocation）和缺页异常处理。

---

## 实验概述

本实验要求实现 **mmap** 和 **munmap** 两个系统调用，核心是**将文件内容映射到进程的虚拟地址空间**。关键特性是**惰性填充页表**——mmap 不立即分配物理内存或读取文件，而是在缺页异常（page fault）处理中进行。

| 序号 | 任务 | 难度 | 涉及知识点 |
|------|------|------|-----------|
| 1 | 添加系统调用 + 定义 VMA 结构 | moderate | 系统调用流程、VMA 概念 |
| 2 | 实现 mmap：分配 VA + 记录 VMA | moderate | 虚拟地址空间管理、文件引用计数 |
| 3 | 实现缺页处理：惰性读文件 | hard | page fault handler、readi、PTE 权限 |
| 4 | 实现 munmap：unmap + 写回 | hard | uvmunmap、脏页写回（MAP_SHARED） |
| 5 | 修改 exit：进程退出时清理映射 | moderate | exit 流程、资源回收 |
| 6 | 修改 fork：子进程继承映射 | moderate | fork 流程、VMA 拷贝 + 引用计数 |

---

## 实验准备

### 获取代码

```bash
$ git fetch
$ git checkout mmap
$ make clean
```

### 构建和运行

```bash
$ make qemu
```

### 评分测试

```bash
$ make grade                    # 运行所有测试
$ ./grade-lab-mmap mmaptest     # 只运行 mmaptest
```

---

## 背景知识：mmap 和 munmap

### mmap 系统调用

```c
void *mmap(void *addr, size_t len, int prot, int flags,
           int fd, off_t offset);
```

本实验中你可以假设：
- `addr` 始终为 0（内核选择虚拟地址）
- `prot` 为 `PROT_READ`、`PROT_WRITE` 或两者组合
- `flags` 为 `MAP_SHARED`（修改写回文件）或 `MAP_PRIVATE`（修改不写回）
- `offset` 始终为 0

### munmap 系统调用

```c
int munmap(void *addr, size_t len);
```

移除指定地址范围内的 mmap 映射。本实验假设 unmaps 只会发生在区域的**开头、结尾或整个区域**（不会在中间打洞）。

### 核心思想：惰性映射（Lazy Mapping）

```
mmap(fd, 2*PGSIZE):
  用户进程                      内核
  ┌─────────┐                ┌──────────────┐
  │ 调用 mmap │ ───────────→  │ ① 找空闲 VA    │
  │           │               │ ② 创建 VMA 记录 │
  │           │               │ ③ 不分配物理页！ │
  │           │               │ ④ 不读文件！    │
  └─────────┘                └──────────────┘

访问映射内存（第一次）:
  ┌─────────┐    缺页异常      ┌──────────────────┐
  │ load/store│ ───────────→   │ ① kalloc() 分配页 │
  │           │               │ ② readi() 读文件   │
  │           │               │ ③ mappages() 映射  │
  │           │               │ ④ 设 PTE 权限      │
  └─────────┘                └──────────────────┘
```

**惰性的好处**：
1. mmap 大文件（甚至比物理内存还大）很快——只记录元数据
2. 只在实际访问的页上读取文件——稀疏访问不浪费 I/O
3. MAP_PRIVATE 的页如果从未被写，永远不需要拷贝

---

## 实现步骤

本实验需要修改约 6 个文件，按照以下顺序逐步实现。

---

## 第 1 步：添加系统调用和测试程序

### 1.1 添加 UPROGS

在 `Makefile` 中确认 `_mmaptest` 已添加到 UPROGS（mmap 分支默认已有）：

```makefile
ifeq ($(LAB),mmap)
UPROGS += \
    $U/_mmaptest
endif
```

### 1.2 添加系统调用号

在 `user/usys.pl` 中添加 mmap 和 munmap 入口（mmap 分支默认已有）：

```perl
entry("mmap");
entry("munmap");
```

### 1.3 添加用户态声明

在 `user/user.h` 中声明（mmap 分支默认已有）：

```c
void *mmap(void *addr, size_t len, int prot, int flags,
           int fd, off_t offset);
int munmap(void *addr, size_t len);
```

### 1.4 内核态系统调用分发

在 `kernel/syscall.c` 中添加 `sys_mmap` 和 `sys_munmap`：

```c
extern uint64 sys_mmap(void);
extern uint64 sys_munmap(void);

static uint64 (*syscalls[])(void) = {
    // ...
    [SYS_mmap]    sys_mmap,
    [SYS_munmap]  sys_munmap,
};
```

---

## 第 2 步：定义 VMA 结构体

### 设计思路

VMA（Virtual Memory Area）记录一次 mmap 映射的全部元信息。xv6 内核没有动态内存分配器，使用**固定大小数组**管理 VMA。

### 修改 kernel/proc.h

```c
#define NVMA 16  // 每个进程最多 16 个 VMA

struct vma {
  int used;               // 该 VMA 条目是否被使用
  uint64 addr;            // 映射的起始虚拟地址
  uint64 len;             // 映射长度（字节）
  int prot;               // 权限标志：PROT_READ / PROT_WRITE
  int flags;              // MAP_SHARED / MAP_PRIVATE
  struct file *f;         // 被映射的文件的指针
  uint64 offset;          // 文件内偏移（本实验中始终为 0）
};
```

在 `struct proc` 中添加 VMA 数组：

```c
struct proc {
  // ... 原有字段 ...
  struct vma vmas[NVMA];   // VMA 数组
};
```

---

## 第 3 步：实现 sys_mmap()

### 设计思路

mmap 系统调用的核心逻辑：

1. 从用户态获取参数（addr, len, prot, flags, fd, offset）
2. 检查参数合法性（权限匹配等）
3. 在进程地址空间中找一段未使用的区域
4. 分配一个 VMA 条目，填充元数据
5. 增加文件的引用计数（filedup）
6. **不分配物理内存，不读取文件**（惰性）

### 在 kernel/sysfile.c 中实现

```c
uint64
sys_mmap(void)
{
  uint64 addr;
  int len, prot, flags, fd;
  off_t offset;
  struct file *f;
  struct proc *p = myproc();
  struct vma *v;

  // ① 获取参数
  argaddr(0, &addr);      // 始终为 0，内核选择 VA
  argint(1, &len);
  argint(2, &prot);
  argint(3, &flags);
  argint(4, &fd);
  argint(5, (int*)&offset);

  // ② 参数检查
  if (len <= 0 || addr != 0 || offset != 0)
    return 0xffffffffffffffff;

  // 文件以只读打开时，不能 MAP_SHARED + PROT_WRITE
  f = p->ofile[fd];
  if (f == 0)
    return 0xffffffffffffffff;
  if (f->readable == 0 && (prot & PROT_READ))
    return 0xffffffffffffffff;
  if (f->writable == 0 && (prot & PROT_WRITE) && (flags & MAP_SHARED))
    return 0xffffffffffffffff;

  // ③ 找空闲 VMA
  for (v = p->vmas; v < &p->vmas[NVMA]; v++) {
    if (!v->used) break;
  }
  if (v == &p->vmas[NVMA])
    return 0xffffffffffffffff;  // 无空闲 VMA

  // ④ 选择虚拟地址：从 TRAPFRAME 向下生长
  //    找到当前已用 VMA 的最低地址，在其下方分配
  uint64 va = PGROUNDDOWN(TRAPFRAME - len);
  for (struct vma *tmp = p->vmas; tmp < &p->vmas[NVMA]; tmp++) {
    if (tmp->used && tmp->addr < va)
      va = PGROUNDDOWN(tmp->addr - len);
  }
  // 确保不与其他映射冲突，且不小于进程的 heap
  // 简化处理：从 MMAPEND 开始向下（或使用固定基址策略）

  // ⑤ 填充 VMA
  v->used = 1;
  v->addr = va;
  v->len = len;
  v->prot = prot;
  v->flags = flags;
  v->f = filedup(f);
  v->offset = offset;

  return va;
}
```

### 虚拟地址选择策略

xv6 的用户地址空间布局：

```
MAXVA ────────
TRAMPOLINE     (1 page)
TRAPFRAME      (1 page)
...            ← mmap 区域从这里向下生长
heap (sbrk)    ↑ 向上生长
guard page
stack
data
text
0 ───────────
```

一种简化方案：使用固定基址（如 `MMAPBASE = TRAPFRAME - 10*PGSIZE`）然后向下查找空闲空间。另一种：维护一个 `mmap_top` 变量记录当前 mmap 区域的顶部。

---

## 第 4 步：实现惰性缺页处理

### 设计思路

当用户第一次访问 mmap 映射的地址时，页表中没有对应映射（PTE_V = 0），触发 page fault。在 `usertrap()` 或 `vmfault()` 中拦截缺页异常，检查是否属于某个 VMA 的范围，如果是则：

1. 分配物理页（kalloc）
2. 从文件读取对应位置的数据（readi）
3. 映射到用户页表（mappages），设置正确权限
4. 不足一页的部分填 0

### 修改 kernel/vm.c — vmfault()

当前 `vmfault()` 只处理 lazy sbrk 分配。需要扩展它支持 mmap 缺页：

```c
uint64
vmfault(pagetable_t pagetable, uint64 va, int read)
{
  uint64 mem;
  struct proc *p = myproc();

  if (va >= p->sz && va < TRAPFRAME) {
    // va 在 heap 之上但在 trapframe 之下 → 可能是 mmap 区域
    struct vma *v = find_vma(p, va);
    if (v == 0)
      return 0;
    return handle_mmap_fault(v, va);
  }

  if (va >= p->sz)
    return 0;

  va = PGROUNDDOWN(va);
  if (ismapped(pagetable, va))
    return 0;

  // 原有的 lazy sbrk 逻辑
  mem = (uint64)kalloc();
  if (mem == 0)
    return 0;
  memset((void *)mem, 0, PGSIZE);
  if (mappages(p->pagetable, va, PGSIZE, mem, PTE_W|PTE_U|PTE_R) != 0) {
    kfree((void *)mem);
    return 0;
  }
  return mem;
}
```

### 辅助函数：查找 VMA

```c
// 查找包含 va 的 VMA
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

### 辅助函数：处理 mmap 缺页

```c
uint64
handle_mmap_fault(struct vma *v, uint64 va)
{
  uint64 mem;
  struct proc *p = myproc();
  struct file *f = v->f;

  va = PGROUNDDOWN(va);

  mem = (uint64)kalloc();
  if (mem == 0)
    return 0;
  memset((void *)mem, 0, PGSIZE);

  // 从文件读取对应页内容
  uint64 file_offset = v->offset + (va - v->addr);
  int read_bytes = PGSIZE;
  if (file_offset + read_bytes > f->ip->size)
    read_bytes = f->ip->size - file_offset;
  if (read_bytes < 0)
    read_bytes = 0;

  if (read_bytes > 0) {
    ilock(f->ip);
    if (readi(f->ip, 0, mem, file_offset, read_bytes) < 0) {
      iunlock(f->ip);
      kfree((void *)mem);
      return 0;
    }
    iunlock(f->ip);
  }

  // 设置 PTE 权限
  int perm = PTE_U;
  if (v->prot & PROT_READ)  perm |= PTE_R;
  if (v->prot & PROT_WRITE) perm |= PTE_W;
  if (v->prot & PROT_EXEC)  perm |= PTE_X;

  if (mappages(p->pagetable, va, PGSIZE, mem, perm) != 0) {
    kfree((void *)mem);
    return 0;
  }
  return mem;
}
```

**关键细节**：
- `readi()` 需要在持有 inode 锁的情况下调用（`ilock`/`iunlock`）
- 文件可能比映射长度短，不足的部分用 0 填充（memset 已做）
- 权限根据 `v->prot` 设置，`MAP_PRIVATE` 写的页由 PTE dirty bit 追踪

### 修改 kernel/trap.c — usertrap()

确保缺页异常在调用 `vmfault()` 时能处理 mmap 区域的缺页。当前代码已调用 `vmfault()`，只要 `vmfault()` 内部扩展了逻辑即可。

---

## 第 5 步：实现 sys_munmap()

### 设计思路

munmap 需要：

1. 找到包含指定地址范围的 VMA
2. unmap 指定页面（uvmunmap）
3. 如果是 MAP_SHARED 且有脏页，先将修改写回文件
4. 如果 unmap 了整个 VMA 区域，释放 VMA 条目 + 减少文件引用计数
5. 如果只 unmap 部分，调整 VMA 的 addr/len（本实验允许 unmap 开头或结尾）

### 在 kernel/sysfile.c 中实现

```c
uint64
sys_munmap(void)
{
  uint64 addr;
  int len;
  struct proc *p = myproc();

  argaddr(0, &addr);
  argint(1, &len);

  if (len <= 0)
    return -1;

  struct vma *v = find_vma(p, addr);
  if (v == 0)
    return -1;

  // 写回脏页（MAP_SHARED）
  if (v->flags & MAP_SHARED) {
    writeback_dirty_pages(v, addr, len);
  }

  // unmap 页面
  uvmunmap(p->pagetable, PGROUNDDOWN(addr),
           (PGROUNDUP(addr + len) - PGROUNDDOWN(addr)) / PGSIZE, 1);

  // 更新或释放 VMA
  if (addr == v->addr && len == v->len) {
    // 完全 unmap → 释放 VMA
    fileclose(v->f);
    v->used = 0;
  } else if (addr == v->addr) {
    // unmap 开头部分
    v->addr += len;
    v->len -= len;
    v->offset += len;
  } else if (addr + len == v->addr + v->len) {
    // unmap 结尾部分
    v->len -= len;
  } else {
    // 中间打洞 → 本实验不需要支持
    return -1;
  }

  return 0;
}
```

### 写回脏页函数

```c
void
writeback_dirty_pages(struct vma *v, uint64 start_va, int len)
{
  struct proc *p = myproc();
  uint64 va;

  for (va = PGROUNDDOWN(start_va);
       va < start_va + len;
       va += PGSIZE) {
    pte_t *pte = walk(p->pagetable, va, 0);
    if (pte == 0 || (*pte & PTE_V) == 0)
      continue;

    // 可选优化：检查 PTE_D (dirty bit)
    // 简单实现：总是写回

    uint64 pa = PTE2PA(*pte);
    uint64 file_offset = v->offset + (va - v->addr);
    int write_bytes = PGSIZE;
    if (file_offset + write_bytes > v->len)
      write_bytes = v->len - file_offset;
    if (write_bytes > 0) {
      ilock(v->f->ip);
      writei(v->f->ip, 0, pa, file_offset, write_bytes);
      iunlock(v->f->ip);
    }
  }
}
```

---

## 第 6 步：修改 exit

### 设计思路

进程退出时，需要遍历所有 VMA 并执行 munmap 的清理逻辑（写回 MAP_SHARED 脏页 + unmap）。修改 `kexit()` 或 `freeproc()`。

### 修改 kernel/proc.c

在 `kexit()` 中，关闭文件之前添加：

```c
// 清理所有 mmap 映射
for (int i = 0; i < NVMA; i++) {
  struct vma *v = &p->vmas[i];
  if (v->used) {
    // MAP_SHARED → 写回所有脏页
    if (v->flags & MAP_SHARED) {
      writeback_dirty_pages(v, v->addr, v->len);
    }
    // Unmap 所有页面
    for (uint64 va = v->addr; va < v->addr + v->len; va += PGSIZE) {
      // 只要页存在就 unmap
      uvmunmap(p->pagetable, va, 1, 1);
    }
    fileclose(v->f);
    v->used = 0;
  }
}
```

**注意**：此处 `writeback_dirty_pages` 和 `uvmunmap` 不能直接复用 `sys_munmap`，因为进程正在退出，但逻辑相同。

---

## 第 7 步：修改 fork

### 设计思路

fork 时，子进程需要继承父进程的所有 VMA。对于每个 VMA，拷贝一份并增加文件的引用计数。页表方面，**简单方案是让子进程在缺页时自己分配新物理页**（不共享物理页，避免 COW 的复杂性）。

### 修改 kernel/proc.c — kfork()

在 `kfork()` 中，拷贝文件描述符之后添加：

```c
// 拷贝父进程的 VMA
for (int i = 0; i < NVMA; i++) {
  struct vma *pv = &p->vmas[i];
  if (pv->used) {
    // 在子进程中找空闲 VMA
    struct vma *cv = 0;
    for (int j = 0; j < NVMA; j++) {
      if (!np->vmas[j].used) {
        cv = &np->vmas[j];
        break;
      }
    }
    if (cv == 0) {
      freeproc(np);
      release(&np->lock);
      return -1;
    }
    cv->used = 1;
    cv->addr = pv->addr;
    cv->len = pv->len;
    cv->prot = pv->prot;
    cv->flags = pv->flags;
    cv->f = filedup(pv->f);      // 增加引用计数
    cv->offset = pv->offset;
  }
}
```

子进程的页表在 `uvmcopy()` 中通过遍历 `p->sz` 复制页面。mmap 区域的地址高于 `p->sz`，不会被 `uvmcopy()` 复制——这正是我们要的"惰性"：子进程首次访问 mmap 区域时触发缺页，`handle_mmap_fault()` 分配新物理页并读文件。

---

## 修改文件汇总

| # | 文件 | 修改内容 |
|---|------|---------|
| 1 | `Makefile` | 确保 `_mmaptest` 在 UPROGS 中 |
| 2 | `user/usys.pl` | 添加 `mmap` 和 `munmap` 入口 |
| 3 | `user/user.h` | 声明 `mmap()` 和 `munmap()` |
| 4 | `kernel/proc.h` | 定义 `struct vma` + 在 `struct proc` 中添加 `vmas[NVMA]` |
| 5 | `kernel/syscall.c` | 添加 `sys_mmap` 和 `sys_munmap` 到系统调用表 |
| 6 | `kernel/sysfile.c` | 实现 `sys_mmap`、`sys_munmap`、`find_vma`、`writeback_dirty_pages` |
| 7 | `kernel/vm.c` | 扩展 `vmfault()` 支持 mmap 缺页 + 添加 `handle_mmap_fault()` |
| 8 | `kernel/proc.c` | 修改 `kexit()` 清理 VMA + 修改 `kfork()` 拷贝 VMA |
| 9 | `kernel/defs.h` | 声明新增函数 |

---

## 测试

### 运行 mmaptest

```bash
$ mmaptest
```

预期输出：

```
test basic mmap
test basic mmap: OK
test mmap private
test mmap private: OK
test mmap read-only
test mmap read-only: OK
test mmap read/write
test mmap read/write: OK
test mmap dirty
test mmap dirty: OK
test not-mapped unmap
test not-mapped unmap: OK
test lazy access
test lazy access: OK
test mmap two files
test mmap two files: OK
test fork
test fork: OK
test munmap prevents access
usertrap(): unexpected scause 0xd pid=7
            sepc=0x924 stval=0xc0001000
usertrap(): unexpected scause 0xd pid=8
            sepc=0x9ac stval=0xc0000000
test munmap prevents access: OK
test writes to read-only mapped memory
usertrap(): unexpected scause 0xf pid=9
            sepc=0xaf4 stval=0xc0000000
test writes to read-only mapped memory: OK
mmaptest: all tests succeeded
```

**注意**：`usertrap(): unexpected scause ...` 消息是**正常的**——这些测试故意触发 page fault 来验证保护机制。scause 0xd = Load page fault（读未映射内存），scause 0xf = Store page fault（写只读内存）。

### mmaptest 各测试含义

| 测试 | 含义 |
|------|------|
| `test basic mmap` | 基本 mmap + munmap，验证映射内存内容与文件一致 |
| `test mmap private` | MAP_PRIVATE：修改不写回文件 |
| `test mmap read-only` | 只读文件不能 MAP_SHARED + PROT_WRITE |
| `test mmap read/write` | 读写映射 + close(fd) 后映射仍有效 |
| `test mmap dirty` | MAP_SHARED 的修改正确写回文件 |
| `test not-mapped unmap` | 部分 unmap（非对齐的剩余部分） |
| `test lazy access` | 惰性读取：mmap 后、访问前修改文件，应看到新内容 |
| `test mmap two files` | 同时映射两个不同文件 |
| `test fork` | fork 后子进程能看到映射 |
| `test munmap prevents access` | unmap 后访问触发 page fault（子进程被杀） |
| `test writes to read-only mapped memory` | 写只读映射触发 page fault（子进程被杀） |

### 运行 usertests

```bash
$ usertests -q
...
ALL TESTS PASSED
```

---

## 容易遇到的陷阱

1. **文件引用计数**：mmap 必须调用 `filedup()` 增加引用计数，否则文件关闭后 `struct file` 被释放，后续缺页处理时的 `readi` 操作 UAF。

2. **inode 锁**：调用 `readi()` / `writei()` 前后必须 `ilock()` / `iunlock()`。忘记加锁会导致文件系统数据竞争。

3. **虚拟地址选择冲突**：mmap 区域不能与 heap（sbrk）、trapframe、trampoline 重叠。建议从 TRAPFRAME 下方开始向下搜索空闲空间。

4. **PTE 权限位设置**：MAP_PRIVATE 可写映射的文件仍应设置 `PTE_W`（因为用户会写入），但修改不应写回文件。MAP_SHARED + PROT_WRITE 时写回文件。

5. **fork 不拷贝 mmap 页**：`uvmcopy()` 只拷贝 `0 ~ p->sz` 范围内的页。mmap 区域在 sz 之上，子进程首次访问时由 `vmfault()` 处理。

6. **unmap 所有页面后释放 VMA**：注意调用 `fileclose()` 减少引用计数（对应 mmap 时的 `filedup()`）。

7. **超出文件长度的填充**：mmap 的 len 可能大于文件长度。超出部分应填充 0。

8. **exit 时的清理顺序**：应先写回 MAP_SHARED 脏页 + unmap，再 `freewalk` 释放页表，最后 `fileclose` 关闭文件。

---

## 核心概念回顾

```
mmap 的惰性映射：
  ┌──────────────────────────────────────────────┐
  │  mmap(fd, len, prot, flags)                  │
  │    → 找空闲 VA 范围                           │
  │    → 填充 VMA { addr, len, prot, flags, f }  │
  │    → filedup(f) 增加引用计数                   │
  │    → 不分配物理页！不读文件！                    │
  └──────────────────────────────────────────────┘

首次访问触发缺页：
  ┌──────────────────────────────────────────────┐
  │  load/store mmap 地址                         │
  │    → page fault (scause=13/15)               │
  │    → usertrap() → vmfault()                  │
  │       → find_vma() 检查是否属于某个 VMA       │
  │       → kalloc() 分配物理页                   │
  │       → readi() 从文件读取内容                │
  │       → mappages() 映射 PTE                  │
  │       → 返回物理地址，进程继续执行              │
  └──────────────────────────────────────────────┘

munmap 清理：
  ┌──────────────────────────────────────────────┐
  │  munmap(addr, len)                           │
  │    → find_vma() 找到对应 VMA                  │
  │    → MAP_SHARED? writeback_dirty_pages()      │
  │    → uvmunmap() 删除页表映射 + 释放物理页       │
  │    → 完全 unmap? fileclose(f) + VMA 释放      │
  │    → 部分 unmap? 调整 VMA addr/len/offset     │
  └──────────────────────────────────────────────┘

fork 继承：
  ┌──────────────────────────────────────────────┐
  │  fork() → kfork()                            │
  │    → 拷贝父进程 VMA 数组                       │
  │    → filedup(f) 每个 VMA 的文件引用 +1         │
  │    → 不拷贝页表（子进程缺页时自行分配）          │
  └──────────────────────────────────────────────┘

exit 清理：
  ┌──────────────────────────────────────────────┐
  │  exit() → kexit()                            │
  │    → 遍历所有 VMA                             │
  │    → MAP_SHARED? 写回脏页                     │
  │    → unmap 所有页面                           │
  │    → fileclose(f)                            │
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

提交清单：
1. `time.txt` — 写入实验花费的小时数（一个整数），`git add && git commit`
2. 所有修改过的源代码文件
3. `make zipball` 生成 `lab.zip`，上传到 Gradescope

运行 `make zipball` 前请确保：
- 所有修改已 `git commit`
- `make grade` 全部测试通过
- `git status` 中没有以 `??` 开头的未跟踪文件（不会被提交）

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: mmap*
