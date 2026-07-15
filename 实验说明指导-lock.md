# Lab: Locks — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/lock.html
> **实验目的**: 深入理解多核并发编程中的锁竞争问题，通过重新设计内存分配器和缓冲区缓存来减少锁竞争、提升并行性能。

---

## 实验概述

本实验包含 **2 个任务**，都是围绕「把一个粗粒度锁拆成多个细粒度锁，减少争用」：

| 序号 | 任务 | 难度 | 涉及的知识点 |
|------|------|------|-------------|
| 1 | Memory Allocator（内存分配器） | moderate | per-CPU 空闲链表、steal 机制、死锁避免 |
| 2 | Buffer Cache（缓冲区缓存） | hard | 哈希桶锁、LRU 时间戳替换、双重检查 |

---

## 问题背景

xv6 原始设计用了很多粗粒度锁——一把锁保护一整个子系统。多核 CPU 同时争用同一把锁时会大量自旋等待，多核性能甚至不如单核。

**一把锁保护全部 → 每个 CPU 变成「排队叫号」**：
```
CPU0 要 kalloc ─┐
CPU1 要 kalloc ─┤→ 抢 kmem.lock → 抢到的先走，没抢到的空转等待
CPU2 要 kalloc ─┘
```

**拆成多把锁 → 各忙各的**：
```
CPU0 → kmem[0].lock → kmem[0].freelist
CPU1 → kmem[1].lock → kmem[1].freelist
CPU2 → kmem[2].lock → kmem[2].freelist
```

---

## 实验准备

```bash
$ git checkout lock
$ make qemu   # 需要多核环境（默认 3 核）
$ ./grade-lab-lock kalloctest
$ ./grade-lab-lock bcachetest
$ make grade
```

---

## 前置知识速成（两个练习通用）

---

#### 📦 概念 1：锁竞争怎么看？

xv6 内核在每个 spinlock 上记录了两个统计：

```
lock: kmem: #fetch-and-add 12345 #test-and-set 67890
```

| 统计项 | 含义 |
|--------|------|
| `fetch-and-add` | CPU 试图获取锁时发现锁已被占用（说明有竞争） |
| `test-and-set` | CPU 获取锁成功 |

**竞争严重** = fetch-and-add 数值很大。本实验的目标就是让这些数字降到很低。

---

#### 📦 概念 2：`cpuid()` 的危险和 `push_off()`

`cpuid()` 返回当前 CPU 的编号。但如果你在获取 CPU 号之后被中断、然后被调度到另一个 CPU 上继续执行，`cpuid()` 的结果就过期了（你还在用旧 CPU 的锁！）。

**解决办法**：用 `push_off()` 关中断 → 读 cpuid → 操作完成 → `pop_off()` 开中断。

```c
push_off();           // 关闭中断
int id = cpuid();     // 安全获取 CPU ID
// ... 用 id 做操作 ...
pop_off();            // 恢复中断
```

---

#### 📦 概念 3：死锁是怎么产生的？

```
CPU0 持有锁 A，等待锁 B
CPU1 持有锁 B，等待锁 A
→ 谁也等不到谁 → 死锁！
```

**预防办法**：统一获取锁的顺序。比如永远先获取 bucket 编号小的锁，再获取大的。

---

## 1. Memory Allocator（moderate）— 🔰 入门详解

> 把原来「所有人共用一个空闲链表」改成「每个 CPU 有自己的空闲链表，自己的用完了就去别人那里偷」。

---

### 🏗️ 动手写代码

> **需求**：修改 `kernel/kalloc.c`，用 per-CPU 空闲链表替代单链表，减少 `kalloc`/`kfree` 的锁竞争。

---

#### 步骤 1：定义 per-CPU 结构

编辑 `kernel/kalloc.c`，把原来的：

```c
struct {
  struct spinlock lock;
  struct run *freelist;
} kmem;
```

改为：

```c
struct {
  struct spinlock lock;
  struct run *freelist;
  char name[8];          // 调试用的锁名字
} kmem[NCPU];            // ← 改成数组！每个 CPU 一份
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `kmem[NCPU]` | `NCPU` 定义在 `kernel/param.h` 中（xv6 默认 8），每个 CPU 一个独立的空闲链表 |

---

#### 步骤 2：修改 `kinit()` — 初始化所有锁

```c
void
kinit()
{
  for(int i = 0; i < NCPU; i++){
    snprintf(kmem[i].name, 8, "kmem%d", i);     // 锁名字：kmem0, kmem1, ...
    initlock(&kmem[i].lock, kmem[i].name);
  }
  freerange(end, (void*)PHYSTOP);   // 所有空闲内存先给 CPU0
}
```

---

#### 步骤 3：修改 `kfree()` — 归还到当前 CPU

```c
void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  memset(pa, 1, PGSIZE);
  r = (struct run*)pa;

  push_off();                    // ← 关中断
  int id = cpuid();              // ← 安全获取当前 CPU ID
  acquire(&kmem[id].lock);       // ← 用当前 CPU 的锁
  r->next = kmem[id].freelist;   // 放回当前 CPU 的空闲链表
  kmem[id].freelist = r;
  release(&kmem[id].lock);
  pop_off();                     // ← 开中断
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `push_off()` | 关闭中断，防止获取 cpuid 后被迁移到其他 CPU |
| `int id = cpuid()` | 拿到当前正在运行的 CPU 编号 |
| `acquire(&kmem[id].lock)` | 只锁当前 CPU 的链表（不会和别的 CPU 竞争！） |
| `r->next = kmem[id].freelist` | 头插法放回链表 |
| `pop_off()` | 恢复中断 |

---

#### 步骤 4：修改 `kalloc()` — 先取自己的，空了就偷

```c
void *
kalloc(void)
{
  struct run *r;

  push_off();
  int id = cpuid();

  // 1. 优先从自己的空闲链表取
  acquire(&kmem[id].lock);
  r = kmem[id].freelist;
  if(r)
    kmem[id].freelist = r->next;
  release(&kmem[id].lock);

  // 2. 自己的空了？去别人那里「借」
  if(r == 0){
    for(int i = 0; i < NCPU; i++){
      if(i == id) continue;               // 跳过自己
      acquire(&kmem[i].lock);
      r = kmem[i].freelist;
      if(r){
        kmem[i].freelist = r->next;
        release(&kmem[i].lock);
        break;                            // 借到了！
      }
      release(&kmem[i].lock);
    }
  }

  pop_off();

  if(r)
    memset((char*)r, 5, PGSIZE);          // 填充垃圾数据
  return (void*)r;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `if(r == 0)` | 自己的链表为空，需要去其他 CPU 偷 |
| `for(i = 0; i < NCPU; i++)` | 按顺序扫描所有 CPU |
| `if(i == id) continue` | 跳过自己（已经知道是空的） |
| `acquire(&kmem[i].lock)` | 锁定目标 CPU 的链表 |
| `if(r){ release; break; }` | 偷到了就释放锁、结束循环 |
| `memset(..., 5, ...)` | kalloc 返回前用垃圾数据填充，帮助检测 use-after-free |

---

#### 步骤 5：编译运行

```bash
$ make qemu
```

在 xv6 shell 中：

```
$ kalloctest
start test1:
test1 results:
--- lock kmem/bcache stats
lock: kmem0: #fetch-and-add 0 #test-and-set 0
lock: kmem1: #fetch-and-add 0 #test-and-set 0
lock: kmem2: #fetch-and-add 0 #test-and-set 0
tot= 0
```

如果 `tot` 很小（比如 < 10），说明锁竞争大幅减少了！

---

#### 步骤 6：评分测试

```bash
$ ./grade-lab-lock kalloctest
```

| 测试 | 说明 |
|------|------|
| kalloctest test1 | 多核并发 kalloc/kfree 测试 |
| kalloctest test2 | 压力测试，检查 steal 逻辑正确性 |
| usertests sbrkmuch | 确保内存分配完整性 |

---

### 📋 方法论总结

**Per-CPU 数据结构的通用模式**：

```
1. 把单例变成 NCPU 数组
2. push_off → cpuid → 操作自己的 → pop_off
3. 自己的空了就 steal（注意死锁：先释放自己的锁，再锁定别人的）
4. 初始化时把所有资源给 CPU0，运行时自然分散到各 CPU
```

---

## 2. Buffer Cache（hard）— 🔰 入门详解

> 把原来「一个双向链表 + 一把锁」改成「哈希表（多个桶，每个桶一把锁）+ 时间戳 LRU」。

---

### 前置知识速成

---

#### 📦 buffer cache 是什么？

磁盘读写很慢，xv6 在内存中缓存最近读写的磁盘块。`struct buf` 代表一个缓存块，所有 buf 用双向链表管理。

**原始设计**：一个全局 `bcache.lock` 保护所有 buf。读文件时多核全在抢这把锁。

**新设计**：按 blockno 哈希到不同的桶，每个桶一个锁。读写不同文件的进程不会互相阻碍。

```
原始：                  新设计：
bcache.lock             hash[0].lock → [buf, buf, ...]
  ├── buf0              hash[1].lock → [buf, buf, ...]
  ├── buf1              hash[2].lock → [buf, buf, ...]
  ├── buf2              ...
  └── ...               hash[12].lock → [buf, buf, ...]
                        每个桶 = 独立锁 + 独立链表
```

---

### 🏗️ 动手写代码

> **需求**：用哈希表 + 每桶锁替代 bcache 的单链表 + 单锁。

---

#### 步骤 1：修改数据结构

编辑 `kernel/bio.c`，把原来的：

```c
struct {
  struct spinlock lock;
  struct buf buf[NBUF];
  struct buf head;
} bcache;
```

改为：

```c
#define NBUCKET 13   // 质数，减少哈希冲突

struct {
  struct spinlock lock;
  struct buf head;   // 双向链表头（替代原来的 bcache.head）
} hashtable[NBUCKET];

// 还需要一个全局锁防止同一 block 被重复缓存
struct spinlock eviction_lock;
```

编辑 `kernel/buf.h`，在 `struct buf` 中添加时间戳字段：

```c
struct buf {
  int valid;
  int disk;
  uint dev;
  uint blockno;
  struct sleeplock lock;
  uint refcnt;
  struct buf *prev;
  struct buf *next;
  uchar data[BSIZE];
  uint timestamp;   // ← 添加！用于 LRU 替换选择
};
```

---

#### 步骤 2：修改 `binit()` — 初始化哈希表

```c
void
binit(void)
{
  struct buf *b;

  initlock(&eviction_lock, "eviction");

  for(int i = 0; i < NBUCKET; i++){
    initlock(&hashtable[i].lock, "bcache");
    hashtable[i].head.prev = &hashtable[i].head;
    hashtable[i].head.next = &hashtable[i].head;
  }

  // 把所有 buf 均匀分配到各个桶的链表
  for(b = bcache.buf; b < bcache.buf + NBUF; b++){
    int bucket = b->blockno % NBUCKET;
    b->next = hashtable[bucket].head.next;
    b->prev = &hashtable[bucket].head;
    hashtable[bucket].head.next->prev = b;
    hashtable[bucket].head.next = b;
    initsleeplock(&b->lock, "buffer");
    b->timestamp = ticks;   // 初始化时间戳
  }
}
```

---

#### 步骤 3：重写 `bget()` — 哈希查找 + 替换

这是整个实验最复杂的函数。核心流程：

```
1. 算哈希值 blockno % NBUCKET
2. 锁对应桶 → 在桶的链表中查找 → 找到就返回
3. 没找到 → 获取 eviction_lock（全局锁）
4. 双重检查（可能别的 CPU 刚好加进去了）
5. 在所有桶中找 refcnt==0 且时间戳最小的 buf 作为 victim
6. 把 victim 移到目标桶，更新 blockno/dev
```

```c
static struct buf*
bget(uint dev, uint blockno)
{
  struct buf *b;
  int bucket = blockno % NBUCKET;

  // 1. 在自己的桶里查找
  acquire(&hashtable[bucket].lock);
  for(b = hashtable[bucket].head.next; b != &hashtable[bucket].head; b = b->next){
    if(b->dev == dev && b->blockno == blockno){
      b->refcnt++;
      release(&hashtable[bucket].lock);
      acquiresleep(&b->lock);   // 拿睡眠锁（可能等磁盘 I/O）
      return b;
    }
  }
  release(&hashtable[bucket].lock);

  // 2. 不在缓存中，需要找一个 victim
  acquire(&eviction_lock);

  // 3. 双重检查：可能刚刚被另一个 CPU 加进来了
  acquire(&hashtable[bucket].lock);
  for(b = hashtable[bucket].head.next; b != &hashtable[bucket].head; b = b->next){
    if(b->dev == dev && b->blockno == blockno){
      b->refcnt++;
      release(&hashtable[bucket].lock);
      release(&eviction_lock);
      acquiresleep(&b->lock);
      return b;
    }
  }
  release(&hashtable[bucket].lock);

  // 4. 在所有桶中寻找最久未使用的 victim（LRU 时间戳最小）
  struct buf *lru = 0;
  for(int i = 0; i < NBUCKET; i++){
    int bid = (bucket + i) % NBUCKET;   // 从目标桶开始，减少锁竞争
    acquire(&hashtable[bid].lock);
    for(b = hashtable[bid].head.next; b != &hashtable[bid].head; b = b->next){
      if(b->refcnt == 0 && (lru == 0 || b->timestamp < lru->timestamp))
        lru = b;
    }
    if(lru){
      // 找到了 victim，不要释放这个桶的锁（后面移动需要）
      break;
    }
    release(&hashtable[bid].lock);
  }
  if(lru == 0) panic("bget: no buffers");

  int old_bucket = lru->blockno % NBUCKET;

  // 5. 如果 victim 在不同桶，把它从旧桶链表中移除
  if(old_bucket != bucket){
    lru->prev->next = lru->next;
    lru->next->prev = lru->prev;
    release(&hashtable[old_bucket].lock);

    // 加入新桶
    acquire(&hashtable[bucket].lock);
    lru->next = hashtable[bucket].head.next;
    lru->prev = &hashtable[bucket].head;
    hashtable[bucket].head.next->prev = lru;
    hashtable[bucket].head.next = lru;
  }
  release(&hashtable[bucket].lock);
  release(&eviction_lock);

  // 6. 初始化新缓存块
  lru->dev = dev;
  lru->blockno = blockno;
  lru->valid = 0;
  lru->refcnt = 1;
  lru->timestamp = ticks;

  acquiresleep(&lru->lock);
  return lru;
}
```

**逐行解释核心步骤**：

| 代码 | 作用 |
|------|------|
| `双重检查` | 在拿 eviction_lock 之间的窗口期，另一个 CPU 可能已缓存了该块。不检查会创建两份缓存 → 数据不一致 |
| `(bucket + i) % NBUCKET` | 不是从桶 0 开始搜索，而是从目标桶开始。减少全部 CPU 在桶 0 竞争热点 |
| `b->timestamp < lru->timestamp` | 用时间戳做 LRU 选择：最近最少使用的先被替换 |
| `eviction_lock` | 全局锁保证同一时刻只有一个 CPU 在做替换操作。防止两个 CPU 同时缓存同一 block |

---

#### 步骤 4：修改 `brelse()` — 更新时间戳

```c
void
brelse(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("brelse");

  releasesleep(&b->lock);

  int bucket = b->blockno % NBUCKET;
  acquire(&hashtable[bucket].lock);
  b->refcnt--;
  if(b->refcnt == 0){
    b->timestamp = ticks;   // ← 释放时更新 LRU 时间戳
  }
  release(&hashtable[bucket].lock);
}
```

---

#### 步骤 5：修改 `bpin()` 和 `bunpin()`

```c
void
bpin(struct buf *b) {
  int bucket = b->blockno % NBUCKET;
  acquire(&hashtable[bucket].lock);
  b->refcnt++;
  release(&hashtable[bucket].lock);
}

void
bunpin(struct buf *b) {
  int bucket = b->blockno % NBUCKET;
  acquire(&hashtable[bucket].lock);
  b->refcnt--;
  release(&hashtable[bucket].lock);
}
```

---

#### 步骤 6：编译运行

```bash
$ make qemu
```

在 xv6 shell 中：

```
$ bcachetest
start test0:
test0 results:
--- lock kmem/bcache stats
lock: bcache0: #fetch-and-add 0 #test-and-set 0
lock: bcache1: #fetch-and-add 0 #test-and-set 0
...
tot= 0
```

如果各桶锁的 `fetch-and-add` 都很小（`tot < 500`），说明锁竞争大幅减少！

---

#### 步骤 7：评分测试

```bash
$ ./grade-lab-lock bcachetest
$ usertests -q     # 确保改动没破坏其他功能
$ make grade
```

| 测试 | 说明 |
|------|------|
| bcachetest test0 | 多核并发读写磁盘 |
| bcachetest test1 | 高竞争场景 |
| usertests | 回归测试 |

---

## 📋 方法论总结

**减少锁竞争的通用策略**：

```
1. 哈希分桶：把一个大锁拆成 N 个小锁，key 决定走哪个桶
2. Eviction 锁：防止重复缓存，只在"没找到"时才获取
3. 双重检查：释放锁再获取的间隙可能被修改，必须重新验证
4. 时间戳 LRU：避免维护全局有序链表的开销
5. 锁顺序：永远按固定顺序（如桶号从小到大）获取锁
```

---

## 提交

```bash
$ make grade
$ make zipball
```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Locks*
