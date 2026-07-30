# Lab: locks — 实验报告

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/lock.html
> **学生**: 赵恩泽
> **完成时间**: 2026/7/28

---

## 实验概述

本实验聚焦于多核并发编程中的**锁竞争（lock contention）**问题。通过重新设计数据结构和锁策略来提升并行性能。实验包含两个独立的任务：

| 序号 | 练习                     | 难度     | 状态 |
| ---- | ------------------------ | -------- | ---- |
| 1    | Memory allocator         | moderate | ✅    |
| 2    | Read-write lock          | moderate | ✅    |

---

## 练习 1：Memory Allocator — 每 CPU 空闲链表

### 1）实验目的

- 理解多核环境下单锁保护的共享数据结构带来的锁竞争问题
- 学习使用 per-CPU 数据结构来消除锁竞争的设计方法
- 实现跨 CPU 的内存窃取机制，处理负载不均衡的情况
- 通过 `kalloctest` 测试验证锁竞争大幅降低

### 2）实验步骤

#### 设计思路

原始 xv6 的内存分配器使用**单个空闲链表 + 单个自旋锁**：

当多个核心同时调用 `kalloc()`/`kfree()` 时，竞争同一把锁。优化的核心思路是**"每个 CPU 各有自己的空闲链表和锁"**：

CPU 在自己的链表中分配/释放，完全并行。当某个 CPU 的链表为空时，从其他 CPU "窃取"内存页。

**核心设计**：

```
kalloc():
  ① push_off() + cpuid() → 确定当前 CPU
  ② acquire(kmem[id].lock)
  ③ 从 kmem[id].freelist 取一页
  ④ release(kmem[id].lock)
  ⑤ 如果为空：遍历其他 CPU，窃取一页
  ⑥ pop_off()
  
kfree():
  ① push_off() + cpuid() → 确定当前 CPU
  ② acquire(kmem[id].lock)
  ③ 将页插入 kmem[id].freelist 头部
  ④ release(kmem[id].lock)
  ⑤ pop_off()
```

#### 修改文件：kernel/kalloc.c

**1. 将 kmem 从单个结构改为数组：**

```c
struct {
  struct spinlock lock;
  struct run *freelist;
} kmem[NCPU];
char kmem_lock_names[NCPU][8];   // 锁名 "kmem0"~"kmem7"
```

**2. 修改 kinit()，改为为每一个cpu分别初始化锁**

```c
void kinit()
{
  for(int i = 0; i < NCPU; i++){
    snprintf(kmem_lock_names[i], sizeof(kmem_lock_names[i]), "kmem%d", i);
    initlock(&kmem[i].lock, kmem_lock_names[i]);}
  freerange(end, (void*)PHYSTOP);
}
```

**3. 修改 kfree()，将释放的页归还给当前 CPU 的空闲链表：**

```c
  push_off();
  int id = cpuid();
  acquire(&kmem[id].lock);
  r->next = kmem[id].freelist;
  kmem[id].freelist = r;
  release(&kmem[id].lock);
  pop_off();

```

**4. 修改 kalloc() — 加入窃取逻辑：**

```c
 // 先从自己的链表取
  acquire(&kmem[id].lock);
  r = kmem[id].freelist;
  if(r)
    kmem[id].freelist = r->next;
  release(&kmem[id].lock);
  // 自己没有了，从其他 CPU 窃取
  if(r == 0){
    for(int i = 1; i < NCPU; i++){
      int target = (id + i) % NCPU;
      acquire(&kmem[target].lock);
      r = kmem[target].freelist;
      if(r){
        kmem[target].freelist = r->next;
        release(&kmem[target].lock);
        break;}
      release(&kmem[target].lock);}}
```

#### 测试验证

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260729123255291.png" alt="image-20260729123255291" style="zoom:50%;" />



验证完整正确性：

![image-20260729123343513](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260729123343513.png)

### 3）实验中遇到的问题和解决办法

**问题 1：cpuid() 在开中断下使用导致数据错乱**

**现象**：`kalloc()` 偶尔返回已被使用的页，导致 `panic: kfree`（重复释放）。

**原因**：在开中断状态下调用 `cpuid()`。执行流程如下：
1. CPU 1 执行 `cpuid()` → 返回 1
2. 此时定时器中断发生 → 被调度到 CPU 2
3. CPU 2 继续执行 `kalloc()`，使用 `id=1`，操作了 CPU 1 的链表
4. 两个 CPU 同时操作 CPU 1 的链表 → 竞态 → 链表损坏

**解决**：用 `push_off()/pop_off()` 包裹临界区，确保整个操作在同一个 CPU 上完成。

**问题 2：锁名称不匹配导致评分失败**

**现象**：`make grade` 中 kalloctest 报 FAIL，但手动运行 kalloctest 看起来正确。

**原因**：锁名使用 `"kmem_per_cpu"` 而非 `"kmem"` 开头。`statslock()` 中通过 `strncmp(locks[i]->name, "kmem", strlen("kmem"))` 过滤锁，不匹配的锁不会被统计，`tot` 始终为 0 但评分的检查逻辑有特殊处理。

**解决**：使用 `snprintf` 生成 `"kmem0"`、`"kmem1"` ... 格式的锁名称。

### 4）实验心得

**1. Per-CPU 数据结构是消除锁竞争的最直接方法**

​     将一份共享数据拆成 NCPU 份独立数据，每份配一把锁。每个核心访问自己的那份，完全不与其他核心碰撞。这种方法的前提是数据可分区（内存分配器天然可分区——哪个 CPU 释放的页对调用者来说没有差别）。

**2. cpuid() 与中断的关系**

​    `cpuid()` 本身是一个快速指令（读取 `tp` 寄存器），但它的**时效性**只在关中断时成立。这是一个容易忽视但致命的 bug 源——所有 `cpuid()` 的调用都应该被 `push_off()/pop_off()` 包裹。

---

## 练习 2：Read-Write Lock — 读写自旋锁

### 1）实验目的

- 理解读写锁的语义：多个读者可以并发持有锁，写者需要独占
- 实现写者优先策略，防止写者因持续到来的读者而饿死（starvation）
- 掌握原子操作（atomic operations）在实现多线程同步原语中的应用
- 通过 `rwlktest` 验证实现的正确性

### 2）实验步骤

#### 设计思路

- **多个读者**可以同时持有锁（共享读）
- **最多一个写者**持有锁（互斥写）
- 读者和写者互斥
- **写者优先**：一旦有写者等待，后续读者必须排队

#### 修改文件 1：kernel/spinlock.h：建立读写锁数据结构

```c
struct rwspinlock {
  struct spinlock l;          // 保护内部状态的低级锁
  int readers;                // 活跃读者数（-1 表示写者持有，0 表示空闲）
  int waiting_writers;        // 等待中的写者数
};
```

**两个信号量**：

| readers | waiting_writers | 含义 |
|---------|-----------------|------|
| 0 | 0 | 空闲（无人持有） |
| > 0 | 任意 | N 个活跃读者，新读者被 waiting_writers 阻塞 |
| -1 | 任意 | 活跃写者，所有人被阻塞 |

#### 修改文件 2：kernel/spinlock.c

**1. initrwlock()：初始化读写锁**

**2. read_acquire_inner()：**

```c
read_acquire:
  ① acquire(&rwlk->l)          // 获取内部锁
  ② while (readers == -1 || waiting_writers > 0):
         // 有活跃写者或有写者在等待 → 释放内部锁 → 自旋 → 重新获取内部锁
  ③ readers++                   // 成功获取读锁
  ④ release(&rwlk->l)          // 释放内部锁
```

- `readers == -1`：有活跃写者 → 读者不能进入
- `waiting_writers > 0`：有写者在排队 → **即使没有活跃写者，新读者也不能进入**（写者优先）
- 两个条件都不满足时，读者可以安全进入

**3. read_release_inner()：**

```c
  acquire(&rwlk->l);
  rwlk->readers--;
  release(&rwlk->l);
```

**4. write_acquire_inner()：**

```c
write_acquire:
  ① acquire(&rwlk->l)
  ② waiting_writers++          // 声明有写者在等待（阻止新读者）
  ③ while (readers != 0):
         // 有活跃读者或写者 → 释放内部锁 → 自旋 → 重新获取内部锁
  ④ readers = -1               // 标记写者持有
  ⑤ waiting_writers--
  ⑥ release(&rwlk->l)
```

**三步获取过程分析**：
1. `waiting_writers++` 必须在检查 readers 之前——如果顺序反了（先检查再标记），检查通过的读者可能造成新读者持续涌入
2. `while (readers != 0)` 中 `release` + `acquire` 让其他 CPU 有机会释放锁
3. `readers = -1` 标记独占——所有后续的读者和写者都会被阻塞

**5. write_release_inner()：**

```c
  acquire(&rwlk->l);
  rwlk->readers = 0;
  release(&rwlk->l);
```

#### 测试验证

```bash
$ rwlktest
```

输出结果：

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260729132553415.png" alt="image-20260729132553415" style="zoom: 33%;" />

### 3）实验中遇到的问题和解决办法

**问题 1：读者在写者等待期间溜入临界区**

**现象**：`rwlktest` step 5 失败，输出 `"reader sneaked ahead of waiting writer"`。

**原因**：`write_acquire_inner` 中先检查 `readers` 再加 `waiting_writers`：

**时间线分析**：

```
t1: Writer 检查 readers==0 → 通过 → 准备 ++waiting_writers
t2: Reader 检查 waiting_writers==0 → 通过 → readers++
t3: Writer ++waiting_writers（但读者已经进入了）
```

**解决**：先 `waiting_writers++` 声明等待意图，再检查 `readers`：

**问题 2：读者持续涌入导致写者饿死**

**现象**：写者永远无法获取锁，`rwlktest` step 5 超时。

**原因**：`read_acquire_inner` 中只检查了 `readers == -1`（活跃写者），没有检查 `waiting_writers`（等待写者）。新读者不断进入，活跃读者数永不降为 0。

**时间线分析**：
```
t1: Reader A 获取 (readers=1)
t2: Writer 尝试获取 → waiting_writers=1 → while(readers!=0) → 自旋
t3: Reader A 释放 (readers=0)
t4: Reader B 尝试获取 → readers==0 且 waiting_writers==1
    → ❌ 不检查 waiting_writers → readers++ → readers=1
t5: Writer 仍阻塞... → 循环
```

**解决**：在 `read_acquire_inner` 中添加 `waiting_writers > 0` 的检查：

**问题 3：内部锁自旋导致的活锁**

**现象**：高并发下 `rwlktest` 偶尔超时（4 个 CPU 的自旋循环同时释放和争夺 `rwlk->l`）。

**原因**：`read_acquire_inner` 中的 `release → acquire` 循环在没有进展的情况下反复释放/获取内部锁，CPU 之间的缓存一致性协议（cache coherence）开销很大。

**解决**：在 `release` 和 `acquire` 之间增加一个小延迟，让其他 CPU 有时间完成操作：

```c
while (...){
  release(&rwlk->l);
  for(int i = 0; i < 100; i++)
    __sync_synchronize();     // CPU 不执行内存操作的 fence 自旋
  acquire(&rwlk->l);
}
```

### 4）实验心得

**1. 写者优先策略**

写者优先不是简单的"写者优先级更高"，而是通过两个机制协同保证：

1. **写者声明等待**（`waiting_writers++`）：在检查是否有活跃读者之前就声明等待意图
2. **读者检查等待者**（`waiting_writers > 0` 时阻塞）：新读者看到等待中的写者就主动让路

如果只有机制 1 没有机制 2，读者会持续涌入，写者饿死。如果只有机制 2 没有机制 1，写者和读者之间会有竞态。两个机制缺一不可。

**2. 原子操作 vs 锁的粒度权衡**

​       本实现使用一把内部锁（`rwlk->l`）保护所有状态转换。使用内部锁简化了设计，代价是在高并发时有内部锁的轻微竞争。

---

## 实验总结

本次 Lab: locks 通过两个独立的任务，覆盖了多核并发编程中最核心的两个优化策略：

### 1. 数据分区消除锁竞争

Per-CPU freelist 的核心思想是"如果数据可以分区，就不要让多个核心共享"。将一份 freelist 拆成 NCPU 份，每份配一把锁，不同核心的分配/释放完全并行。窃取机制处理了分区不均衡的边缘情况。

### 2. 读写锁允许多读者并发

读写锁的核心思想是"区分共享读和互斥写"。读者之间不互斥，写者与所有人互斥。写者优先策略通过 `waiting_writers` 计数器防止写者饿死。

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260730162412700.png" alt="image-20260730162412700" style="zoom:50%;" />

---

*实验报告基于 MIT 6.1810 Fall 2025 Lab: locks*
