# Lab: locks — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/lock.html
> **实验目的**: 深入理解多核并发编程中的锁竞争（lock contention）问题，通过重新设计数据结构和锁策略来提升并行性能。本实验聚焦于内存分配器和读-写自旋锁。

---

## 实验概述

本实验包含 **2 个练习**：

| 序号 | 练习                     | 难度     | 涉及的知识点                                     |
| ---- | ------------------------ | -------- | ------------------------------------------------ |
| 1    | Memory allocator         | moderate | 每 CPU 空闲链表、锁竞争优化、跨 CPU 内存窃取       |
| 2    | Read-write lock          | moderate | 读写锁语义、写者优先策略、原子操作、读者/写者并发 |

**实验核心目标**：在多核机器上，单个自旋锁保护共享数据结构会导致频繁的锁竞争。本实验通过为每个 CPU 分配独立的空闲链表（per-CPU freelist）和实现读写锁（允许多个读者并发执行）来减少锁竞争。

---

## 实验准备

### 获取代码

```bash
$ git fetch
$ git checkout lock
$ make clean
```

**重要**：`conf/lab.mk` 中已经设置了 `LAB=lock`，这将定义 `-DLAB_LOCK` 宏，启用本实验所需的锁统计、`rwspinlock` 结构和测试函数。

### 构建和运行

```bash
$ make qemu
```

### 评分测试

```bash
$ make grade                              # 运行所有测试
$ ./grade-lab-lock kalloctest1            # 只测 kalloc test1
$ ./grade-lab-lock kalloctest2            # 只测 kalloc test2
$ ./grade-lab-lock kalloctest3            # 只测 kalloc test3
$ ./grade-lab-lock kalloctest4            # 只测 kalloc test4
$ ./grade-lab-lock rwlktest               # 只测 rwlktest
```

---

## 背景知识：为什么需要优化锁？

### 问题：锁竞争（Lock Contention）

在原始 xv6 中，内存分配器 `kalloc()` 使用**单个空闲链表（freelist）**，受**单个自旋锁（kmem.lock）**保护：

```c
// 原始设计：所有 CPU 共享一个 freelist + 一个锁
struct {
  struct spinlock lock;
  struct run *freelist;
} kmem;
```

当多个 CPU 核心同时调用 `kalloc()` 或 `kfree()` 时，只有一个核心能获得锁，其他核心在 `acquire()` 中**自旋等待**：

```
CPU 0: acquire(&kmem.lock) → 获得锁 → 分配内存 → release
CPU 1: acquire(&kmem.lock) → 自旋等待... → 获得锁 → 分配内存 → release
CPU 2: acquire(&kmem.lock) → 自旋等待... → 自旋等待... → 获得锁
```

`kalloctest` 的输出展示了这种竞争的严重程度：

```
lock: kmem: #test-and-set 18820 #acquire() 433058
```

`#test-and-set` 是 `acquire()` 中自旋循环的失败次数——即尝试获取未果的锁的次数。数字越大，锁竞争越严重。

### 测试程序说明

`kalloctest` 运行 4 个测试，其中：

- **test1/tests4**: 3 个进程并发地增长和收缩地址空间，大量调用 `kalloc` 和 `kfree`，压力测试锁竞争。输出 kmem 锁和 bcache 锁的统计，以及 top 5 竞争最激烈的锁，汇总 `tot=` 为 kmem 锁的总竞争次数。**test1 要求 tot=0，test4 要求 tot < 15000**。
- **test2**: 验证所有空闲物理页能够被分配（共 32768 页，通过 sbrk 和 COW fork 等机制分配）。
- **test3**: fork 10000 个子进程，回收它们的内存，验证内存分配器的正确性。
- **test4**: 与 test1 类似但压力更大，子进程完成 100000 次内存操作。

`rwlktest` 测试读写锁的正确性：
- 读者可以并发持有锁
- 写者不能与任何读者或其他写者并发
- 写者优先：一旦有写者等待，后续读者必须排队

---

## 练习 1：Memory Allocator（moderate）— 每 CPU 空闲链表

### 1.1 前置知识

#### 原始 kmem 结构

```c
// kernel/kalloc.c
struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  struct run *freelist;
} kmem;
```

`kalloc()` 从 `freelist` 头部取一页，`kfree()` 将页放回头部——两者竞争同一把锁。

#### 核心思想：Per-CPU Freelist

每个 CPU 维护自己的空闲链表和自己的锁：

```
CPU 0:            CPU 1:            CPU 2:
┌──────────┐     ┌──────────┐     ┌──────────┐
│ lock_0   │     │ lock_1   │     │ lock_2   │
│ freelist │     │ freelist │     │ freelist │
└──────────┘     └──────────┘     └──────────┘

kalloc() on CPU 1:
  ① acquire(&kmem[1].lock)
  ② 从 kmem[1].freelist 取一页
  ③ release(&kmem[1].lock)
  
→ 不与其他 CPU 竞争！
```

**窃取（Stealing）机制**：如果当前 CPU 的空闲链表为空，从其他 CPU 的链表中"窃取"部分页面。

#### cpuid() 的安全使用

```c
push_off();              // 关闭中断，防止被切换到其他 CPU
int id = cpuid();        // 获取当前 CPU 编号
// ... 使用 id ...
pop_off();               // 恢复中断状态
```

> **关键**：`cpuid()` 必须在关中断状态下调用。因为在开中断状态下，当前核心可能被定时器中断抢占，切换到其他核心运行，导致 cpuid() 返回错误的值。

---

### 1.2 实现步骤

#### 步骤 1：修改 kmem 结构体（kernel/kalloc.c）

将单个 `kmem` 改为 `kmem[NCPU]` 数组，并为每个 CPU 的锁起以 `"kmem"` 开头的名字：

```c
struct {
  struct spinlock lock;
  struct run *freelist;
} kmem[NCPU];                            // 每个 CPU 一个空闲链表
```

同时添加一个字符串数组用于锁的名称：

```c
char kmem_lock_names[NCPU][8];           // 存储 "kmem0" ~ "kmem7"
```

#### 步骤 2：修改 kinit()（kernel/kalloc.c）

为每个 CPU 初始化自己的锁：

```c
void
kinit()
{
  for(int i = 0; i < NCPU; i++){
    snprintf(kmem_lock_names[i], sizeof(kmem_lock_names[i]), "kmem%d", i);
    initlock(&kmem[i].lock, kmem_lock_names[i]);
  }
  freerange(end, (void*)PHYSTOP);
}
```

#### 步骤 3：修改 kfree()（kernel/kalloc.c）

将释放的页归还给**当前 CPU** 的空闲链表：

```c
void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  push_off();
  int id = cpuid();
  acquire(&kmem[id].lock);
  r->next = kmem[id].freelist;
  kmem[id].freelist = r;
  release(&kmem[id].lock);
  pop_off();
}
```

> **注意**：使用 `push_off()/pop_off()` 保护 `cpuid()` 调用。中断可能在 `cpuid()` 和使用 `id` 之间发生，导致被调度到其他 CPU 上。

#### 步骤 4：修改 kalloc()（kernel/kalloc.c）

先从当前 CPU 的空闲链表分配；如果为空，从其他 CPU 窃取"一半"内存：

```c
void *
kalloc(void)
{
  struct run *r;

  push_off();
  int id = cpuid();
  acquire(&kmem[id].lock);
  r = kmem[id].freelist;
  if(r)
    kmem[id].freelist = r->next;
  release(&kmem[id].lock);

  // 如果自己的链表为空，从其他 CPU 窃取
  if(r == 0){
    for(int i = 1; i < NCPU; i++){
      int target = (id + i) % NCPU;      // 轮询其他 CPU
      acquire(&kmem[target].lock);
      r = kmem[target].freelist;
      if(r){
        // 窃取操作：拿走目标链表中的第一个空闲页
        // 为了提高效率，可以一次窃取多页
        kmem[target].freelist = r->next;
        release(&kmem[target].lock);
        break;
      }
      release(&kmem[target].lock);
    }
  }
  pop_off();

  if(r)
    memset((char*)r, 5, PGSIZE);
  return (void*)r;
}
```

**窃取策略**：

```
CPU 0 freelist: [A] → [B] → [C]
CPU 1 freelist: (empty)
CPU 2 freelist: [D] → [E]

CPU 1 alloc:
  ① 自己为空 → 查 CPU 2
  ② 从 CPU 2 窃取 [D]
  ③ 返回 [D]
```

> **优化建议**：如果窃取时目标链表有多个页，可以一次窃取多个页（如"一半"的页），减少后续窃取频率。实现方法是遍历链表找到中间节点，断开并整体移动到自己的链表。

#### 步骤 5：处理 freerange()

`freerange()` 在 `kinit()` 的后半段调用，将所有初始空闲内存交给**当前正在运行的 CPU**。在当前实现中，它调用 `kfree()`，而 `kfree()` 会自动将页放入当前 CPU 的链表。因此 **不需要修改 `freerange()`**。

#### 步骤 6：编译测试

```bash
$ make qemu
$ kalloctest
```

预期输出（test1 和 test4 都应为 OK）：

```
start test1
test1 results:
--- lock kmem/bcache stats
lock: kmem0: #test-and-set 0 #acquire() 117911
lock: kmem1: #test-and-set 0 #acquire() 169464
lock: kmem2: #test-and-set 0 #acquire() 145786
lock: bcache: #test-and-set 0 #acquire() 1744
--- top 5 contended locks:
...
tot= 0
test1 OK
```

> **关键指标**：`#test-and-set` 应该为 0 或非常小。`tot=` 是所有 kmem 锁的 `#test-and-set` 之和。test1 要求 **tot = 0**，test4 要求 **tot < 15000**。

---

### 1.3 常见问题与陷阱

1. **锁名称必须以 "kmem" 开头**：`statslock()` 函数通过前缀 `"kmem"` 来过滤需要统计的锁。如果不遵循此命名规则，评分程序将找不到你的锁。

2. **`cpuid()` 必须关中断**：在开中断状态下调用 `cpuid()` 可能导致运行时被调度到其他 CPU，造成竞态。始终使用 `push_off()/pop_off()` 包裹。

3. **freerange 的分配策略**：`freerange` 将所有初始页面交给正在运行的 CPU（通常是 hart 0）。其他 CPU 在需要内存时通过窃取机制获得。这是正常的——初始时只有一个 CPU 运行内核初始化代码。

4. **窃取时的死锁预防**：如果可以按固定顺序获取锁（如按 CPU 编号递增），可以避免死锁。但简单的实现（先释放自己的锁，再尝试获取其他 CPU 的锁）即可避免死锁。

5. **性能优化**：如果只窃取 1 页，CPU 频繁访问自己的链表变成空时需要反复窃取。建议一次窃取多页。

---

## 练习 2：Read-Write Lock（moderate）— 读写自旋锁

### 2.1 前置知识

#### 原始问题

xv6 的 `sys_uptime()` 和 `sys_pause()` 读取全局 `ticks` 变量时，必须获取 `tickslock`。这把锁阻止了 `clockintr` 的并发写入，但也阻止了**多个核心同时读取 `ticks`**——而纯粹并发读取是安全的。

#### 读写锁的语义

```
                允许并发读者？  允许并发写者？
读者持有锁      ✅              ❌
写者持有锁      ❌              ❌
无人持有锁      ✅              ✅
```

- **多个读者**可以同时持有锁（共享读）
- **最多一个写者**持有锁（互斥写）
- 读者和写者互斥
- **写者优先**：一旦有写者等待，后续读者必须排队

#### 原子操作

RISC-V 架构提供了原子操作指令（如 `amoswap.w`），GCC 提供了 `__atomic_*` 内置函数。读写锁的实现依赖这些原子操作来避免在修改锁状态时引入竞态。

关键原子函数：

```c
// 原子加法，返回旧值
__sync_fetch_and_add(&v, 1);

// 原子减法，返回新值
__sync_sub_and_fetch(&v, 1);

// 原子比较交换
__sync_bool_compare_and_swap(&v, old, new);
```

---

### 2.2 实现步骤

#### 步骤 1：修改 struct rwspinlock（kernel/spinlock.h）

需要跟踪：锁的状态（是否有写者）、活跃读者数、是否有写者在等待。

```c
struct rwspinlock {
  struct spinlock l;         // 保护内部状态的低级互斥锁
  int readers;               // 当前活跃的读者数量（或 -1 表示写者持有）
  int waiting_writers;       // 等待中的写者数量
};
```

**状态编码**：
- `readers > 0`：有 readers 个活跃读者，无写者
- `readers == 0`：无人持有
- `readers == -1`：有一个活跃写者

使用 `l` 这个低级自旋锁保护 `readers` 和 `waiting_writers` 的修改。

#### 步骤 2：实现 initrwlock()（kernel/spinlock.c）

```c
void
initrwlock(struct rwspinlock *rwlk)
{
  initlock(&rwlk->l, "rwlk");
  rwlk->readers = 0;
  rwlk->waiting_writers = 0;
}
```

#### 步骤 3：实现 read_acquire_inner()（kernel/spinlock.c）

读者获取锁的逻辑：

```
read_acquire:
  ① acquire(&rwlk->l)          // 获取内部锁
  ② while (readers == -1 || waiting_writers > 0):
         // 有活跃写者或有写者在等待 → 释放内部锁 → 自旋 → 重新获取内部锁
  ③ readers++                   // 成功获取读锁
  ④ release(&rwlk->l)          // 释放内部锁
```

**关键：写者优先策略**——如果 `waiting_writers > 0`，即使当前没有写者，新读者也不能进入，必须等待所有等待中的写者先完成。

```c
static void
read_acquire_inner(struct rwspinlock *rwlk)
{
  acquire(&rwlk->l);
  // 等待：如果有活跃写者 (readers == -1) 或有等待的写者，读者阻塞
  while (rwlk->readers == -1 || rwlk->waiting_writers > 0) {
    release(&rwlk->l);
    // 短暂自旋让写者有机会获取锁
    acquire(&rwlk->l);
  }
  rwlk->readers++;
  release(&rwlk->l);
}
```

#### 步骤 4：实现 read_release_inner()（kernel/spinlock.c）

```c
static void
read_release_inner(struct rwspinlock *rwlk)
{
  acquire(&rwlk->l);
  rwlk->readers--;
  release(&rwlk->l);
}
```

#### 步骤 5：实现 write_acquire_inner()（kernel/spinlock.c）

写者获取锁的逻辑：

```
write_acquire:
  ① acquire(&rwlk->l)
  ② waiting_writers++          // 声明有写者在等待（阻止新读者）
  ③ while (readers != 0):
         // 有活跃读者或写者 → 释放内部锁 → 自旋 → 重新获取内部锁
  ④ readers = -1               // 标记写者持有
  ⑤ waiting_writers--
  ⑥ release(&rwlk->l)
```

```c
static void
write_acquire_inner(struct rwspinlock *rwlk)
{
  acquire(&rwlk->l);
  rwlk->waiting_writers++;       // 阻止新读者
  while (rwlk->readers != 0) {   // 等待所有活跃读者/写者退出
    release(&rwlk->l);
    // 短暂自旋
    acquire(&rwlk->l);
  }
  rwlk->readers = -1;            // 标记写者持有
  rwlk->waiting_writers--;
  release(&rwlk->l);
}
```

#### 步骤 6：实现 write_release_inner()（kernel/spinlock.c）

```c
static void
write_release_inner(struct rwspinlock *rwlk)
{
  acquire(&rwlk->l);
  rwlk->readers = 0;
  release(&rwlk->l);
}
```

---

### 2.3 正确性保证

#### 写者优先的具体体现

```
时间线：
t1: Reader A 获取锁 (readers=1)
t2: Writer W 尝试获取 → waiting_writers=1 → while(readers!=0) → 自旋
t3: Reader B 尝试获取 → while(waiting_writers>0) → 自旋 ← 被阻止！
t4: Reader A 释放 (readers=0)
t5: Writer W 成功获取 (readers=-1, waiting_writers=0)
t6: Writer W 释放 (readers=0)
t7: Reader B 成功获取 ← 现在才被允许
```

**测试验证**：`rwlktest` 的 step 5 和 step 10 专门验证写者优先行为——通过 `delay()` 保证时序，检查读者是否在写者等待期间非法进入临界区。

#### 并发读者验证

`rwlktest` 的 step 6 和 step 7 验证：
- step 6: 写者持有锁时 `v` 最多为 1（不能有并发读者/写者）
- step 7: 读者持有锁时 `v` 至少为 2（有并发读者存在）

---

### 2.4 测试

```bash
$ rwlktest
rwspinlock_test: step 1
rwspinlock_test: step 2
rwspinlock_test: step 3
rwspinlock_test: step 4
rwspinlock_test: step 5
rwspinlock_test: step 6
rwspinlock_test: step 7
rwspinlock_test(0): 0
rwspinlock_test(2): 0
rwspinlock_test(1): 0
rwlktest: passed 3/3
```

确保 `usertests -q` 全部通过：

```bash
$ usertests -q
...
ALL TESTS PASSED
```

---

### 2.5 常见问题与陷阱

1. **内部锁自旋问题**：`read_acquire_inner` 中的 `while` 循环在释放-重新获取 `rwlk->l` 之间应有一个短暂自旋延迟（使用 `__sync_synchronize()` 或小循环），否则可能导致活锁。

2. **写者抢占**：`write_acquire` 必须先将 `waiting_writers` 加 1，然后再检查 `readers`。先检查再加 1 会导致新读者在写者声明等待前"溜进去"。

3. **readers 计数溢出**：`readers` 字段需要对并发访问有正确的原子性保护。所有读写都在持有 `rwlk->l` 的情况下进行，保证了原子性。

4. **死锁风险**：读者尝试获取写锁（或写者尝试获取读锁）会导致死锁——持有读锁后不能再获取写锁。

5. **中断安全**：与普通自旋锁一样，读写锁的 `read_acquire/write_acquire` 外层调用 `push_off()`。但不能在持有读写锁的情况下再获取另一个可能被中断处理程序使用的锁。

---

## 修改文件汇总

| # | 文件 | 修改内容 |
|---|------|---------|
| 1 | `kernel/kalloc.c` | 修改 `kmem` 为 `kmem[NCPU]` + 修改 `kalloc()`/`kfree()` 实现每 CPU 空闲链表 + 实现窃取机制 |
| 2 | `kernel/spinlock.h` | 修改 `struct rwspinlock` 添加 `readers`/`waiting_writers` 字段 |
| 3 | `kernel/spinlock.c` | 实现 `read_acquire_inner`/`read_release_inner`/`write_acquire_inner`/`write_release_inner`/`initrwlock` |

---

## 测试与验证

### 运行 kalloctest

```bash
$ make qemu
$ kalloctest
```

预期：test1、test2、test3、test4 全部 OK。test1 的 `tot=0`，test4 的 `tot < 15000`。

### 运行 rwlktest

```bash
$ rwlktest
```

预期：`rwlktest: passed 3/3`

### 运行 usertests

```bash
$ usertests -q
```

预期：`ALL TESTS PASSED`

### 可选的竞态检测

```bash
$ make clean
$ make KCSAN=1 qemu
$ kalloctest
```

KCSAN（Kernel Concurrency Sanitizer）是 xv6 的竞态检测器。它会显著降低运行速度，但能帮助发现数据竞态。如果发现竞态，会打印两个调用栈。

---

## 核心概念回顾

```
练习 1 — 每 CPU 空闲链表：
  ┌──────────────────────────────────────────┐
  │  原始：单一 freelist + 单一锁             │
  │  CPU 0,1,2 共享 → 大量 acquire 自旋等待   │
  │                                          │
  │  优化：每 CPU 独立 freelist + 独立锁       │
  │  CPU 0 → kmem[0].freelist (锁 "kmem0")   │
  │  CPU 1 → kmem[1].freelist (锁 "kmem1")   │
  │  CPU 2 → kmem[2].freelist (锁 "kmem2")   │
  │  自己的链表为空时 → 从其他 CPU 窃取         │
  └──────────────────────────────────────────┘

练习 2 — 读写自旋锁：
  ┌──────────────────────────────────────────┐
  │  原始：所有读者/写者串行化（互斥锁）         │
  │                                          │
  │  优化：读者并发 + 写者独占                  │
  │  readers > 0 → 多个读者并发持有             │
  │  readers = -1 → 写者独占持有               │
  │  waiting_writers > 0 → 阻止新读者          │
  │                                          │
  │  写者优先：一旦写者等待，后续读者排队         │
  └──────────────────────────────────────────┘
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
2. 所有修改过的源代码文件（`kernel/kalloc.c`, `kernel/spinlock.h`, `kernel/spinlock.c`）
3. `make zipball` 生成 `lab.zip`，上传到 Gradescope

运行 `make zipball` 前请确保：
- 所有修改已 `git commit`
- `make grade` 全部测试通过
- `git status` 中没有以 `??` 开头的未跟踪文件（不会被提交）

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: locks*
