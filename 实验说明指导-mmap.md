# Lab: mmap — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/mmap.html
> **实验目的**: 实现 mmap/munmap 系统调用，理解内存映射文件机制、VMA 管理、延迟分配（lazy allocation）和 page fault 处理。

---

## 实验概述

本实验包含 **1 个核心任务**——实现两个系统调用：

| 系统调用 | 功能 | 难度 |
|----------|------|------|
| `mmap` | 将文件内容映射到进程虚拟地址空间 | hard |
| `munmap` | 解除内存映射，MAP_SHARED 时写回脏页 | moderate |

---

## 前置知识

### 内存映射是什么？

普通读文件：`open → read → buffer → 处理 → write`
mmap 读文件：`mmap → 直接访问内存地址（像数组一样）→ munmap`

```
mmap /etc/passwd → 进程地址空间中多出一块内存
    ↓
*(char*)(addr + 5)  ← 直接读文件第 5 个字节！不需要 read() 调用
```

**优势**：
- 零拷贝：文件数据直接映射到用户空间，少了内核缓冲区→用户缓冲区的复制
- 方便：像操作数组一样操作文件
- 共享：多个进程可以映射同一文件、看到彼此的修改（MAP_SHARED）

---

## 实验准备

```bash
$ git checkout mmap
$ make qemu
$ ./grade-lab-mmap mmaptest
$ ./grade-lab-mmap fork_test
$ make grade
```

---

## 前置知识速成

---

#### 📦 概念 1：延迟分配（Lazy Allocation）— 和 COW 是同一个套路

`mmap` 不立即分配物理页！它只记录"这块虚拟地址空间对应哪个文件"（VMA）。当进程第一次读写这片内存时，CPU 触发 page fault，内核才真正分配物理页并从文件读取数据。

```
mmap 调用：只记录 VMA，p->sz += length（不 kalloc！）

第一次访问：
  CPU 读 addr[0] → page fault (scause=13)
  → usertrap: 检查是 VMA 区域
    → kalloc 一页 → readi 从文件读数据到该页
    → mappages 映射到虚拟地址
  → CPU 重试读操作 → 成功

写入时：
  CPU 写 addr[0] → page fault (scause=15，还没映射过)
  或者 → 页已映射（之前读过），直接写入
  → 标记 PTE_D (dirty)，munmap 时写回文件
```

---

#### 📦 概念 2：VMA — Virtual Memory Area

每个进程维护一个 VMA 数组（最多 16 个），记录所有 mmap 映射：

```c
struct vma {
  int used;           // 这个槽位是否在用
  uint64 addr;        // 映射起始虚拟地址
  int length;         // 映射长度（字节）
  int prot;           // 保护位：PROT_READ | PROT_WRITE
  int flags;          // MAP_SHARED 或 MAP_PRIVATE
  struct file *f;     // 被映射的文件
  int offset;         // 文件内的偏移（本实验始终为 0）
};
```

---

#### 📦 概念 3：MAP_SHARED vs MAP_PRIVATE

| | MAP_SHARED | MAP_PRIVATE |
|------|------|------|
| 写操作 | 写入直接修改共享的物理页 | 写时复制（COW），只影响自己 |
| munmap | 脏页写回文件 | 不做写回 |
| 多进程 | 可见彼此的修改 | 各自独立 |

---

### 🏗️ 动手写代码

> **需求**：实现 `mmap(0, length, prot, flags, fd, 0)` 和 `munmap(addr, length)`。

---

#### 步骤 1：定义 VMA 结构体

编辑 `kernel/proc.h`：

```c
#define NVMA 16

struct vma {
  int used;
  uint64 addr;
  int length;
  int prot;
  int flags;
  struct file *f;
  int offset;
};

struct proc {
  // ... 原有字段 ...
  struct vma vmas[NVMA];   // ← 添加 VMA 数组
};
```

在 allocproc 和 freeproc 中不需要特别处理 VMA（静态数组，`used=0` 即表示空闲）。

---

#### 步骤 2：注册系统调用和常量

**定义常量**（可以放在 `kernel/fcntl.h` 或 `kernel/mmap.h` 新建文件）：

```c
#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define MAP_SHARED  0x1
#define MAP_PRIVATE 0x2
```

**5 个文件的注册**（和之前实验完全一样）：

| # | 文件 | 修改 |
|---|------|------|
| 1 | `user/user.h` | `void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset);`<br>`int munmap(void *addr, size_t len);` |
| 2 | `user/usys.pl` | `entry("mmap"); entry("munmap");` |
| 3 | `kernel/syscall.h` | `#define SYS_mmap 22`<br>`#define SYS_munmap 23` |
| 4 | `kernel/syscall.c` | `syscalls[]` 添加映射 |
| 5 | `kernel/sysfile.c` | 实现函数体 |

---

#### 步骤 3：实现 `sys_mmap()` — 记录映射

编辑 `kernel/sysfile.c`：

```c
uint64
sys_mmap(void)
{
  uint64 addr;
  int length, prot, flags, fd, offset;
  struct file *f;
  struct proc *p = myproc();

  // 获取参数
  argaddr(0, &addr);
  argint(1, &length);
  argint(2, &prot);
  argint(3, &flags);
  argint(4, &fd);
  argint(5, &offset);

  // 简化假设检查
  if(addr != 0 || offset != 0 || length <= 0)
    return 0xffffffffffffffff;

  // 检查 fd 有效且文件可读
  if(fd < 0 || fd >= NOFILE) return 0xffffffffffffffff;
  f = p->ofile[fd];
  if(f == 0 || f->readable == 0) return 0xffffffffffffffff;

  // 如果要求 MAP_SHARED + 可写，文件必须可写
  if((prot & PROT_WRITE) && (flags == MAP_SHARED) && !f->writable)
    return 0xffffffffffffffff;

  // 找空闲 VMA 槽位
  struct vma *v = 0;
  for(int i = 0; i < NVMA; i++){
    if(!p->vmas[i].used){
      v = &p->vmas[i];
      break;
    }
  }
  if(v == 0) return 0xffffffffffffffff;

  // 分配虚拟地址空间（从 p->sz 开始）
  uint64 map_addr = p->sz;
  p->sz = PGROUNDUP(map_addr + length);   // 向上对齐到页边界

  // 填充 VMA
  v->used = 1;
  v->addr = map_addr;
  v->length = length;
  v->prot = prot;
  v->flags = flags;
  v->f = f;
  v->offset = 0;
  filedup(f);   // 增加文件引用计数（防止文件过早关闭）

  return map_addr;   // 返回映射后的虚拟地址
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `p->sz = PGROUNDUP(map_addr + length)` | **只推进 p->sz，不分配物理页！** 这就是延迟分配 |
| `filedup(f)` | **关键！** 增加文件引用计数。否则用户 close(fd) 后文件被释放，后续 page fault 时读文件会 crash |
| `return 0xffffffffffffffff` | mmap 失败时返回 -1（无符号就是全 1） |

---

#### 步骤 4：实现辅助函数 — 查找 VMA

```c
// 查找包含虚拟地址 va 的 VMA
struct vma*
find_vma(struct proc *p, uint64 va)
{
  for(int i = 0; i < NVMA; i++){
    struct vma *v = &p->vmas[i];
    if(v->used && va >= v->addr && va < v->addr + v->length)
      return v;
  }
  return 0;
}
```

---

#### 步骤 5：实现 mmap 的 page fault 处理

当用户首次访问 mmap 区域时触发 page fault。我们需要在 page fault handler 中识别它并分配物理页。

**5a. 实现 mmap 页分配函数**（在 `kernel/sysfile.c` 或 `kernel/vm.c`）：

```c
int
mmap_page_fault(struct proc *p, uint64 va)
{
  struct vma *v = find_vma(p, va);
  if(v == 0) return -1;

  uint64 aligned_va = PGROUNDDOWN(va);
  char *mem = kalloc();
  if(mem == 0) return -1;
  memset(mem, 0, PGSIZE);

  // 从文件读取数据
  int file_off = aligned_va - v->addr + v->offset;
  int read_len = PGSIZE;
  if(file_off + read_len > v->length)
    read_len = v->length - file_off;

  if(read_len > 0){
    ilock(v->f->ip);
    readi(v->f->ip, 0, (uint64)mem, file_off, read_len);
    iunlock(v->f->ip);
  }

  // 确定页表权限
  int pte_flags = PTE_U;
  if(v->prot & PROT_READ)  pte_flags |= PTE_R;
  if(v->prot & PROT_WRITE) pte_flags |= PTE_W;

  // 映射到用户页表
  if(mappages(p->pagetable, aligned_va, PGSIZE, (uint64)mem, pte_flags) != 0){
    kfree(mem);
    return -1;
  }
  return 0;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `file_off = va - v->addr` | 计算要读取的文件偏移（文件中的第几个字节） |
| `readi(v->f->ip, ...)` | 从文件 inode 读取数据到物理页 |
| `read_len = v->length - file_off` | 如果文件剩余不足一页，只读剩余部分 |
| `pte_flags` | 根据 mmap 时指定的 prot 设置页表权限 |

**5b. 在 `usertrap()` 中调用**（编辑 `kernel/trap.c`）：

```c
// usertrap() 中，在已有的 page fault 处理部分添加
} else if(r_scause() == 13 || r_scause() == 15){
  uint64 va = r_stval();
  if(va >= p->sz || va >= MAXVA){
    p->killed = 1;
  } else if(mmap_page_fault(p, va) == 0){
    // mmap page fault 处理成功，什么都不做
  } else {
    p->killed = 1;
  }
}
```

---

#### 步骤 6：实现 `sys_munmap()`

```c
uint64
sys_munmap(void)
{
  uint64 addr;
  int length;
  struct proc *p = myproc();

  argaddr(0, &addr);
  argint(1, &length);

  if(length <= 0) return -1;

  for(int i = 0; i < NVMA; i++){
    struct vma *v = &p->vmas[i];
    if(v->used && addr >= v->addr && addr < v->addr + v->length){

      // 如果是 MAP_SHARED，写回被修改过的页
      if(v->flags == MAP_SHARED){
        uint64 start = PGROUNDDOWN(addr);
        int npages = PGROUNDUP(length) / PGSIZE;
        for(int j = 0; j < npages; j++){
          uint64 page_va = start + j * PGSIZE;
          pte_t *pte = walk(p->pagetable, page_va, 0);
          if(pte && (*pte & PTE_V) && (*pte & PTE_D)){
            // 脏页：写回文件
            uint64 pa = PTE2PA(*pte);
            int file_off = page_va - v->addr + v->offset;
            int n = PGSIZE;
            if(file_off + n > v->length) n = v->length - file_off;
            if(n > 0){
              ilock(v->f->ip);
              writei(v->f->ip, 0, pa, file_off, n);
              iunlock(v->f->ip);
            }
          }
        }
      }

      // 解除页表映射并释放物理页
      uvmunmap(p->pagetable, PGROUNDDOWN(addr), PGROUNDUP(length)/PGSIZE, 1);

      // 调整 VMA
      if(addr == v->addr && length >= v->length){
        // 完全删除
        fileclose(v->f);
        memset(v, 0, sizeof(struct vma));
      } else if(addr == v->addr){
        // 从开头缩减
        v->addr += length;
        v->length -= length;
        v->offset += length;
      } else {
        // 从末尾缩减
        v->length = addr - v->addr;
      }
      return 0;
    }
  }
  return -1;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `*pte & PTE_D` | **脏位检测**：硬件在页面被写入时自动设置 D 位 |
| `writei(...)` | 将脏页内容写回文件 |
| `uvmunmap(..., 1)` | 解除映射并释放物理页（`do_free=1`） |
| `fileclose(v->f)` | **关键！** 释放 mmap 时 filedup 的引用 |
| VMA 缩减逻辑 | 支持部分 munmap（从开头或末尾缩小映射范围） |

---

#### 步骤 7：修改 `exit()` 和 `fork()`

**7a. `exit()` 中清理所有 VMA**（编辑 `kernel/proc.c`）：

```c
// 在 exit() 函数中，进程退出前
for(int i = 0; i < NVMA; i++){
  if(p->vmas[i].used){
    struct vma *v = &p->vmas[i];
    // MAP_SHARED 的脏页写回（和 munmap 类似逻辑）
    if(v->flags == MAP_SHARED){
      // ... 写回脏页 ...
    }
    uvmunmap(p->pagetable, v->addr, PGROUNDUP(v->length)/PGSIZE, 1);
    fileclose(v->f);
    v->used = 0;
  }
}
```

**7b. `fork()` 中复制 VMA**（编辑 `kernel/proc.c`）：

```c
// 在 fork() 函数中，子进程复制父进程的 VMA
for(int i = 0; i < NVMA; i++){
  if(p->vmas[i].used){
    np->vmas[i] = p->vmas[i];
    filedup(np->vmas[i].f);   // 子进程也引用同一文件

    // 需要实际复制页表映射（因为子进程需要能访问同样的地址）
    // 对于 MAP_PRIVATE，可以用 COW 语义
    for(uint64 va = p->vmas[i].addr; va < p->vmas[i].addr + p->vmas[i].length; va += PGSIZE){
      pte_t *pte = walk(p->pagetable, va, 0);
      if(pte && (*pte & PTE_V)){
        // ... 复制映射到子进程页表 ...
      }
    }
  }
}
```

---

#### 步骤 8：修改 `uvmunmap()` — 容忍未映射的页

mmap 使用延迟分配，所以有些虚拟地址有 VMA 但没有物理页映射。`uvmunmap` 遇到 V=0 的 PTE 时不要 panic：

```c
void
uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free)
{
  // ...
  for(...){
    if((pte = walk(pagetable, a, 0)) == 0)
      panic("uvmunmap: walk");
    if((*pte & PTE_V) == 0){
      // panic("uvmunmap: not mapped");  ← 注释或去掉 panic！
      continue;   // 跳过未映射的页
    }
    // ...
  }
}
```

同样，`uvmcopy()` 中也要容忍 V=0 的 PTE（fork 时）。

---

#### 步骤 9：编译运行

```bash
$ make qemu
```

在 xv6 shell 中：

```
$ mmaptest
mmap_test starting
test mmap f: OK
test mmap private: OK
test mmap read-only: OK
test mmap read/write: OK
test mmap dirty: OK
test not-mapped unmap: OK
test mmap two files: OK
mmap_test: ALL OK

fork_test starting
fork_test OK

mmaptest: all tests succeeded
```

---

#### 步骤 10：评分测试

```bash
$ ./grade-lab-mmap mmaptest
$ ./grade-lab-mmap fork_test
```

| 测试 | 说明 |
|------|------|
| mmap f | 映射文件，读取验证内容 |
| mmap private | MAP_PRIVATE 写入不影响原文件 |
| mmap read-only | PROT_READ 映射写入应报错 |
| mmap read/write | 写入 → munmap → 读回检查 |
| mmap dirty | 只写回脏页 |
| fork_test | fork 后子进程继承 VMA 和映射 |

---

## 📋 方法论总结

**内存映射文件实现的核心公式**：

```
mmap =
  找空闲 VMA → 记录(文件指针, 虚拟地址, 权限, 标志)
  → p->sz += length（只推进地址空间，不分配物理页）
  → filedup 增加文件引用计数

page fault =
  查 VMA → kalloc → readi 从文件读数据 → mappages

munmap =
  MAP_SHARED? → 遍历脏页(PTE_D=1) → writei 写回文件
  → uvmunmap 取消映射 + 释放物理页
  → fileclose 释放文件引用

exit =
  遍历所有 VMA → munmap 逻辑 → fileclose
```

这个机制是现代操作系统中 `mmap` 的核心实现原理。

---

## 提交

```bash
$ make grade
$ make zipball
```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: mmap*
