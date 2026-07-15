# Lab: Network Driver — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/net.html
> **实验目的**: 编写 xv6 的 E1000 千兆以太网卡设备驱动程序，理解网络栈基本原理、DMA 传输、环形描述符队列和设备寄存器 I/O。

---

## 实验概述

本实验包含 **1 个核心任务**——实现两个函数：

| 函数 | 功能 | 难度 |
|------|------|------|
| `e1000_transmit(struct mbuf *m)` | 发送数据包到网络 | moderate |
| `e1000_recv()` | 从网络接收数据包 | moderate |

---

## 前置知识

### 网络拓扑

```
┌───────┐            ┌──────────────┐            ┌──────────┐
│  xv6  │ ←──→ QEMU  │ 虚拟 E1000 网卡│ ←──→ 虚拟局域网 │ ←──→ │ 宿主机  │
│10.0.2.15│           │ (模拟硬件)     │            │10.0.2.2  │
└───────┘            └──────────────┘            └──────────┘
```

xv6 已有的网络栈代码（`kernel/net.c`）已经处理了 IP/UDP/ARP 协议，你只需要完成最底层—网卡驱动程序。

---

## 实验准备

```bash
$ git checkout net
$ make qemu
$ ./grade-lab-net
```

**测试需要两个终端**：
- 终端 1：`make server`（启动网络服务进程）
- 终端 2：`make qemu`（启动 xv6）

---

## 前置知识速成

---

#### 📦 概念 1：DMA（直接内存访问）— 网卡怎么读写内存？

CPU 不需要逐字节地把数据"喂"给网卡。DMA 允许网卡**直接访问物理内存**来读写数据：

```
发送时：
  CPU 把数据放到 DMA 缓冲区 → 告诉网卡"数据在地址 0x87650000"
  → 网卡自己从内存读数据 → 发送到网络

接收时：
  网卡收到数据 → 网卡把数据写入预设的 DMA 缓冲区
  → 设置标志位"新数据到了"→ 触发中断通知 CPU
```

**这就是为什么描述符中存的是物理地址（`uint64 addr`）**——网卡不认识虚拟地址，只认物理地址。

---

#### 📦 概念 2：环形描述符队列 — 驱动和网卡的"传话筒"

驱动和网卡之间通过一个固定大小的环形队列来传递消息，队列中的每个条目叫"描述符"：

```
TX Ring（发送队列，大小 64）：
┌───┬───┬───┬───┬───┬───┐   ┌───┐
│ 0 │ 1 │ 2 │...│   │   │...│63 │   ← 描述符数组
└───┴───┴───┴───┴───┴───┘   └───┘
  ↑                         ↑
 TDH (Head)                TDT (Tail)
 网卡正在处理的位置         驱动下次写入的位置

当 TDH == TDT → 环为空
当 (TDT+1)%64 == TDH → 环为满
```

看一眼 `kernel/e1000.c` 初始化的代码（不需要改，但要理解）：

```c
// TX 和 RX 环形队列（已初始化）
struct tx_desc tx_ring[TX_RING_SIZE];
struct rx_desc rx_ring[RX_RING_SIZE];
struct mbuf *tx_mbufs[TX_RING_SIZE];  // 发送缓冲
struct mbuf *rx_mbufs[RX_RING_SIZE];  // 接收缓冲

// 网卡寄存器（通过 MMIO 访问）
volatile uint32 *regs;   // 映射到网卡的 PCI BAR0 地址空间
```

---

#### 📦 概念 3：关键寄存器和标志位

**寄存器**（通过 `regs[索引]` 访问）：

| 寄存器 | 索引 | 作用 |
|--------|------|------|
| `E1000_TDT` | 0x3818/4 | 发送描述符尾指针（驱动写） |
| `E1000_TDH` | 0x3810/4 | 发送描述符头指针（网卡写） |
| `E1000_RDT` | 0x2818/4 | 接收描述符尾指针（驱动写） |
| `E1000_RDH` | 0x2810/4 | 接收描述符头指针（网卡写） |

**标志位**：

| 标志 | 含义 |
|------|------|
| `E1000_TXD_STAT_DD` (0x01) | Descriptor Done：发送完成 |
| `E1000_RXD_STAT_DD` (0x01) | Descriptor Done：新数据到达 |
| `E1000_TXD_CMD_RS` (0x08) | Report Status：发送后写状态 |
| `E1000_TXD_CMD_EOP` (0x01) | End of Packet：最后一个描述符 |

**描述符结构**：

```c
struct tx_desc {
  uint64 addr;    // 数据缓冲区的物理地址
  uint16 length;  // 数据长度
  uint8  cmd;     // 命令位
  uint8  status;  // 状态位（DD=0x01 表示已完成）
};

struct rx_desc {
  uint64 addr;    // 数据缓冲区的物理地址（网卡写入到这里）
  uint16 length;  // 接收到的数据长度
  uint8  status;  // 状态位（DD=0x01 表示有新数据）
};
```

---

### 🏗️ 动手写代码

> **需求**：实现 `e1000_transmit()`（发送）和 `e1000_recv()`（接收）两个函数。

---

## 1. e1000_transmit() — 发送数据包

### 设计思路

```
1. 检查 TX Ring 是否有空位（看 TDT 指向的描述符 DD 位是否置位）
   → DD=1 表示上次发送已完成，该位置可复用
   → DD=0 表示还在发送中，环满，返回 -1

2. 如果有旧 mbuf，释放掉

3. 填充描述符：物理地址、长度、命令（RS + EOP）

4. 保存 mbuf 指针（用于后续释放）

5. 更新 TDT 寄存器（尾指针前进 1）
   → 网卡检测到 TDT 变化后开始发送
```

### 实现

编辑 `kernel/e1000.c`：

```c
int
e1000_transmit(struct mbuf *m)
{
  acquire(&e1000_lock);   // 发送需要加锁（多 CPU 可能同时发送）

  // 1. 读取当前 TDT（下一个可用的描述符索引）
  uint32 tdt = regs[E1000_TDT];

  // 2. 检查该位置的描述符是否可用（DD 位是否被网卡置位）
  if(!(tx_ring[tdt].status & E1000_TXD_STAT_DD)){
    release(&e1000_lock);         // 环满，返回错误
    return -1;
  }

  // 3. 释放该位置上的旧 mbuf（如果存在）
  if(tx_mbufs[tdt])
    mbuffree(tx_mbufs[tdt]);

  // 4. 填充描述符
  tx_ring[tdt].addr = (uint64)m->head;     // 数据缓冲区物理地址
  tx_ring[tdt].length = (uint16)m->len;     // 数据包长度
  tx_ring[tdt].cmd = E1000_TXD_CMD_RS      // 发送后要求硬件回写状态
                    | E1000_TXD_CMD_EOP;   // 标记为数据包结束
  tx_ring[tdt].status = 0;                  // 清除状态（准备发送）
  tx_mbufs[tdt] = m;                        // 保存 mbuf 指针

  // 5. 更新 TDT 寄存器（通知网卡有新数据要发送）
  __sync_synchronize();                     // 内存屏障：确保前面的写入对 DMA 可见
  regs[E1000_TDT] = (tdt + 1) % TX_RING_SIZE;

  release(&e1000_lock);
  return 0;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `acquire(&e1000_lock)` | 2025 版发送需要加锁（多个 CPU 可能同时发送） |
| `regs[E1000_TDT]` | 读取 TDT 寄存器——注意是 **volatile**，每次读都会真正访问硬件寄存器 |
| `E1000_TXD_STAT_DD` | 检查 Descriptor Done 位。网卡在完成发送后硬件设置此位 |
| `mbuffree(tx_mbufs[tdt])` | 释放上次发送的 mbuf。因为网卡已完成发送，数据已无用了 |
| `tx_ring[tdt].addr = (uint64)m->head` | `m->head` 是 mbuf 中数据区的物理地址 |
| `E1000_TXD_CMD_RS` | Report Status：告诉网卡发送完成后设置 DD 位 |
| `E1000_TXD_CMD_EOP` | End of Packet：这是数据包的最后一个片段 |
| `__sync_synchronize()` | **内存屏障**：确保 C 代码中对 tx_ring 和 tx_mbufs 的修改都刷新到内存，网卡 DMA 才能看到正确的值 |
| `regs[E1000_TDT] = (tdt + 1) % TX_RING_SIZE` | 更新尾指针。**写 TDT 寄存器是触发网卡开始发送的信号** |

---

## 2. e1000_recv() — 接收数据包

### 设计思路

```
循环处理新数据包：
  1. 取 (RDT + 1) % RX_RING_SIZE = 下一个待检查的描述符

  2. 检查该描述符 DD 位
     → DD=1：有新数据！处理它
     → DD=0：没新数据，退出循环

  3. 提取 mbuf，设置长度

  4. 分配新 mbuf 替换（保证网卡始终有空位可写入）

  5. 更新 RDT 寄存器（告诉网卡该描述符可复用）

  6. 调用 net_rx(m) 上交协议栈处理

  7. 回到步骤 1（循环直到没有新数据包）
```

### 实现

编辑 `kernel/e1000.c`：

```c
static void
e1000_recv(void)
{
  // 2025 版：接收不需要加锁
  // 因为接收由中断触发，关中断运行，PLIC 保证同一时刻只有一个 CPU 处理

  while(1){
    // 1. 计算下一个待读取的描述符索引
    uint32 rdt = (regs[E1000_RDT] + 1) % RX_RING_SIZE;

    // 2. 检查 DD 位——网卡是否已写入新数据
    if(!(rx_ring[rdt].status & E1000_RXD_STAT_DD))
      break;   // 没有新数据包，结束循环

    // 3. 获取接收到的 mbuf
    struct mbuf *m = rx_mbufs[rdt];
    m->len = rx_ring[rdt].length;    // 设置实际接收到的数据长度

    // 4. 分配新 mbuf 替换（保持环形队列中始终有空缓冲区）
    struct mbuf *new_mbuf = mbufalloc(0);
    if(!new_mbuf) panic("e1000_recv: no mbuf");

    rx_mbufs[rdt] = new_mbuf;
    rx_ring[rdt].addr = (uint64)new_mbuf->head;   // 新缓冲区的物理地址
    rx_ring[rdt].status = 0;                       // 清除 DD 位交给网卡

    // 5. 更新 RDT 寄存器（告诉网卡：这个描述符已处理，可复用）
    __sync_synchronize();
    regs[E1000_RDT] = rdt;

    // 6. 将数据包交给上层网络栈处理
    net_rx(m);   // net_rx 内部会调用 mbuffree(m)
  }
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `(regs[E1000_RDT] + 1) % RX_RING_SIZE` | RDT 是网卡最后写入的位置，它的下一个就是驱动需要检查的 |
| `E1000_RXD_STAT_DD` | 网卡写入新数据后硬件设置此位。驱动检查此位来判断是否有数据 |
| `m->len = rx_ring[rdt].length` | 网卡在接收描述符中填写了实际接收到的字节数 |
| `mbufalloc(0)` | 分配一个空 mbuf（只有缓冲区头，数据区填 0） |
| 替换 mbuf | 把处理完的 mbuf 拿走，放新的空 mbuf 回队列。这样网卡始终有一个空位可以写 |
| `regs[E1000_RDT] = rdt` | **写 RDT 寄存器是告知网卡该描述符已释放的关键操作** |
| `net_rx(m)` | 把数据包交给 `kernel/net.c` 中的网络栈（UDP/IP/ARP 处理） |

**rx_ring 环形队列的数据流**：

```
网卡收到数据包：
  → 网卡 DMA 写入 rx_ring[RDH].addr 指向的物理内存
  → 网卡设置 rx_ring[RDH].status = DD，并递增 RDH

驱动 e1000_recv() 被中断调用：
  → 检查 rx_ring[RDT+1] 的 DD 位
  → 拿到 rx_mbufs[RDT+1]（包含数据）
  → 创建新 mbuf → 更新描述符 → 更新 RDT
  → 调用 net_rx(m) 上交

环形队列从不为空：
  → 驱动每次拿走一个 mbuf 后立即补一个新的空 mbuf
  → 网卡永远有一个空位可以写入新数据
```

---

## 编译运行

两个终端：

**终端 1** — 启动网络服务：
```bash
$ make server
```

**终端 2** — 启动 xv6：
```bash
$ make qemu
```

在 xv6 shell 中：

```
$ nettests
nettests running on port 25603
testing ping: OK
testing single-process pings: OK
testing multi-process pings: OK
testing DNS
DNS arecord for pdos.csail.mit.edu. is 128.52.129.126
DNS OK
all tests passed.
```

还可以用 tcpdump 抓包验证：
```bash
$ tcpdump -XXnr packets.pcap
```

---

## 评分测试

```bash
$ ./grade-lab-net
```

| 测试 | 说明 |
|------|------|
| ping | 基本网络连通性 |
| single-process pings | 单进程发送/接收 |
| multi-process pings | 多进程并发收发 |
| DNS | DNS 域名解析 |

---

## 📋 方法论总结

**设备驱动的核心模式**：

```
1. DMA 环形描述符队列：驱动和硬件的通信协议
   - TX：驱动写描述符 → 更新 TDT → 硬件发现变化 → 发送
   - RX：硬件写描述符 → 设置 DD → 触发中断 → 驱动处理

2. 生产者-消费者模型：
   - TX：驱动是生产者（放描述符），网卡是消费者（取描述符）
   - RX：网卡是生产者（放数据），驱动是消费者（取数据）

3. DD 位是关键信号：
   - TX: DD=1 → 发送完成，位置可复用
   - RX: DD=1 → 新数据到达，需要处理

4. 内存屏障 __sync_synchronize()：
   - 确保 C 代码的写入在更新寄存器之前刷新到物理内存

5. mbuf 生命周期：
   - TX: 驱动分配 mbuf → 填描述符 → 网卡发送 → 驱动释放
   - RX: 驱动预分配 mbuf → 网卡写入数据 → 驱动取出 → net_rx 释放
```

---

## 关键提示

1. **TX 要加锁，RX 不用加锁**（2025 版）：接收由中断触发且关中断执行。

2. **不要忘了 mbuf 释放**：发送完成后旧 mbuf 必须 `mbuffree`；接收后 `net_rx` 内部会释放。

3. **描述符的 status 要清零**：无论是发送（`tx_ring[tdt].status = 0`）还是接收替换（`rx_ring[rdt].status = 0`），清 DD 位表示描述符可以重新使用。

4. **环形队列的索引回绕**：永远用 `% TX_RING_SIZE` 或 `% RX_RING_SIZE` 做模运算。

5. **DNS 测试可能因网络环境失败**：国内运营商 DNS 劫持可能干扰测试，可以尝试本地搭建 DNS-over-TCP 或换用其他 DNS 服务器。

---

## 提交

```bash
$ make grade
$ make zipball
```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Network Driver*
