# Lab: Networking — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/net.html
> **实验目的**: 深入理解网络设备驱动程序的 DMA 模型、环形描述符队列、以及 UDP 网络协议栈的接收路径实现，掌握 E1000 网卡编程。

---

## 实验概述

本实验是 xv6 系列的网络实验，包含 **2 个大任务**：

| 序号 | 任务                       | 难度     | 涉及的知识点                                             |
|------|----------------------------|----------|----------------------------------------------------------|
| 1    | NIC 驱动：发送与接收       | moderate | E1000 设备寄存器、DMA、TX/RX 描述符环形队列、中断处理    |
| 2    | UDP 接收路径               | moderate | UDP/IP 协议头解析、网络字节序、sleep/wakeup、队列管理    |

---

## 实验准备

### 获取代码

```bash
$ git fetch
$ git checkout net
$ make clean
```

### 构建和运行

```bash
$ make qemu
```

### 评分测试

```bash
$ make grade                    # 运行所有测试
```

### 单独测试

```bash
# 测试发送（需要在宿主机运行 python3 nettest.py txone）
$ nettest txone

# 测试接收（需要在宿主机运行 python3 nettest.py rxone / rx / rx2）
$ nettest rx

# 完整验收测试（需要在宿主机运行 python3 nettest.py grade）
$ nettest grade
```

### 查看数据包

```bash
$ tcpdump -XXnr packets.pcap
```

---

## 背景知识

### 网络拓扑

```
┌───────────────────────┐             ┌───────────────────┐
│   xv6 (QEMU guest)    │   模拟LAN   │   Host (宿主机)     │
│   IP: 10.0.2.15       │◄──────────►│   IP: 10.0.2.2     │
│   E1000 网卡 (模拟)    │             │   nettest.py       │
│   MAC: 52:54:00:12:34:56│           │   MAC: 52:55:0a:00:02:02│
└───────────────────────┘             └───────────────────┘
```

### E1000 工作原理：DMA + 描述符环形队列

E1000 使用 **DMA（直接内存访问）** 与系统交互，核心数据结构是 **描述符环形队列**：

```
TX Ring (发送环):                RX Ring (接收环):
┌─────┬──────────────┐          ┌─────┬──────────────┐
│ [0] │ addr, len,   │          │ [0] │ addr, status │
│     │ cmd, status  │          │     │ len, errors  │
├─────┼──────────────┤          ├─────┼──────────────┤
│ [1] │ ...          │          │ [1] │ ...          │
├─────┼──────────────┤          ├─────┼──────────────┤
│ ... │              │          │ ... │              │
├─────┼──────────────┤          ├─────┼──────────────┤
│[15] │              │          │[15] │              │
└─────┴──────────────┘          └─────┴──────────────┘
  ↑ TDH (Head, 硬件读)            ↑ RDH (Head, 硬件写)
  ↑ TDT (Tail, 软件写)            ↑ RDT (Tail, 软件读)
```

**关键寄存器**：

| 寄存器 | TX 含义 | RX 含义 |
|--------|---------|---------|
| Head (TDH/RDH) | 硬件已发送到的位置 | 硬件已 DMA 到的位置 |
| Tail (TDT/RDT) | 软件已准备好待发送的位置 | 软件已处理完的位置 |
| Length | 描述符环总字节数 | 描述符环总字节数 |
| Base Address | 描述符环物理地址 | 描述符环物理地址 |

**发送流程**：驱动将数据包地址写入描述符 → 更新 TDT → 硬件读取并发送 → 硬件设置 DD 位
**接收流程**：硬件 DMA 数据包到描述符地址 → 硬件设置 DD 位 → 中断通知 CPU → 驱动读取数据包 → 补充新缓冲区 → 更新 RDT

### 描述符格式

**TX 描述符**（`struct tx_desc`，Intel 手册 Section 3.3.3）：
```
Byte 0-7:   addr (64位, 数据包物理地址)
Byte 8-9:   length (数据包长度)
Byte 10:    cso (checksum offset)
Byte 11:    cmd (命令: EOP=0x01, RS=0x08)
Byte 12:    status (状态: DD=0x01 表示完成)
Byte 13:    css (checksum start)
Byte 14-15: special
```

**RX 描述符**（`struct rx_desc`，Intel 手册 Section 3.2.3）：
```
Byte 0-7:   addr (64位, 接收缓冲区物理地址)
Byte 8-9:   length (实际收到的数据长度)
Byte 10-11: csum (校验和)
Byte 12:    status (状态: DD=0x01 表示接收到数据)
Byte 13:    errors (错误标志)
Byte 14-15: special
```

---

## Part One: NIC（moderate）

> **目标**：完成 `e1000_transmit()` 和 `e1000_recv()`，使网卡能收发数据包。

### 前置知识速成

#### 关键寄存器

```c
regs[E1000_TDT]    // TX Descriptor Tail — 读取以获知硬件期望的下一个发送槽位
regs[E1000_RDT]    // RX Descriptor Tail — 读取以获知最后一个被处理的接收槽位
regs[E1000_ICR]    // Interrupt Cause Read — 读取后清除中断状态
```

#### 关键标志位

```c
E1000_TXD_STAT_DD   // Descriptor Done — 发送完成（TX 描述符 status 字段）
E1000_RXD_STAT_DD   // Descriptor Done — 接收到数据包（RX 描述符 status 字段）
E1000_TXD_CMD_EOP   // End of Packet — 标记数据包结束（TX 描述符 cmd 字段）
E1000_TXD_CMD_RS    // Report Status — 请求发送完成后设置 DD 位
```

---

### 实现 e1000_transmit()

#### 设计思路

```
e1000_transmit(buf, len):
    1. 读取 regs[E1000_TDT] 获取当前发送环尾指针
    2. 检查该槽位的 DD 位 — 未设置说明前一次发送未完成，返回 -1
    3. 如果该槽位有旧缓冲区，kfree() 释放
    4. 填充描述符：
       - desc->addr = (uint64)buf       // 数据包地址
       - desc->length = len             // 数据包长度
       - desc->cmd = EOP | RS           // 命令标志
    5. 更新尾指针：regs[E1000_TDT] = (tail + 1) % TX_RING_SIZE
    6. 返回 0
```

#### 详细步骤

**步骤 1：获取自旋锁**

由于 xv6 可能从多个进程或中断上下文使用 E1000，需要锁保护：

```c
acquire(&e1000_lock);
```

**步骤 2：读取尾指针**

```c
uint32 tail = regs[E1000_TDT];
struct tx_desc *desc = &tx_ring[tail];
```

`E1000_TDT` 寄存器存储 E1000 期望的下一个发送描述符索引。

**步骤 3：检查是否溢出**

```c
if(!(desc->status & E1000_TXD_STAT_DD)){
  release(&e1000_lock);
  return -1;  // 环已满，无法发送
}
```

如果 `E1000_TXD_STAT_DD` 未设置，说明 E1000 尚未完成该槽位的前一次传输，驱动程序应返回错误。

**步骤 4：释放旧缓冲区**

```c
if(tx_ring[tail].addr != 0)
  kfree((void*)tx_ring[tail].addr);
```

该槽位之前用于传输的缓冲区（由 `net.c` 通过 `kalloc()` 分配）已完成传输，现在可以释放。

**步骤 5：填充描述符**

```c
desc->addr = (uint64)buf;       // 数据包物理地址
desc->length = len;             // 数据包长度
desc->cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS;  // 命令
```

- `E1000_TXD_CMD_EOP`：标记这是数据包的最后一个描述符
- `E1000_TXD_CMD_RS`：请求 E1000 在发送完成后设置 `E1000_TXD_STAT_DD`

**步骤 6：更新尾指针**

```c
regs[E1000_TDT] = (tail + 1) % TX_RING_SIZE;
```

通知硬件有新的数据包需要发送。

**步骤 7：释放锁，返回成功**

```c
release(&e1000_lock);
return 0;
```

> **测试**：在 xv6 中运行 `nettest txone`，在宿主机运行 `python3 nettest.py txone`。宿主机应输出 `txone: OK`。

---

### 实现 e1000_recv()

#### 设计思路

```
e1000_recv():
    1. 读取 regs[E1000_RDT] 获取当前尾指针
    2. 计算下一个要检查的索引：(tail + 1) % RX_RING_SIZE
    3. 检查 DD 位 — 未设置说明没有新数据包，停止
    4. 调用 net_rx(buf, len) 将数据包交给上层协议栈
    5. 分配新缓冲区 kalloc() 替换已被取走的数据包缓冲区
    6. 清除 status 字段 (置 0)
    7. 更新 regs[E1000_RDT] = idx
    8. 循环 (1~7)，直到没有新数据包
```

#### 详细步骤

**步骤 1：获取锁并循环处理**

```c
acquire(&e1000_lock);

while(1){
  int tail = regs[E1000_RDT];
  int idx = (tail + 1) % RX_RING_SIZE;
  struct rx_desc *desc = &rx_ring[idx];
  ...
}
```

E1000 可能同时到达多个数据包，需要用 while 循环全部处理完。

注意：`e1000_init()` 将 RDT 初始化为 `RX_RING_SIZE - 1`（即 15），所以第一次检查的索引是 `(15 + 1) % 16 = 0`。

**步骤 2：检查新数据包**

```c
if(!(desc->status & E1000_RXD_STAT_DD))
  break;  // 没有更多新数据包
```

**步骤 3：取走数据包并分配新缓冲区**

```c
char *buf = (char*)desc->addr;
int len = desc->length;

// 重要：必须分配新缓冲区替换，否则 E1000 下次 DMA 会覆盖已取走的数据
char *new_buf = kalloc();
if(new_buf == 0)
  panic("e1000_recv");
desc->addr = (uint64)new_buf;
desc->status = 0;   // 清除 DD 位，标记可用
```

参考 `e1000_init()` 中 RX Ring 的初始化方式。

**步骤 4：更新尾指针**

```c
regs[E1000_RDT] = idx;
```

**步骤 5：在锁外调用 net_rx()**

```c
release(&e1000_lock);
net_rx(buf, len);
acquire(&e1000_lock);
```

**关键**：`net_rx()` 可能触发 ARP 回复，ARP 回复会调用 `e1000_transmit()`。如果在持有锁的情况下调用，会死锁。因此必须在调用 `net_rx()` 前释放锁。

> **测试**：在宿主机运行 `python3 nettest.py rxone`，在 xv6 中应看到：
> ```
> arp_rx: received an ARP packet
> ip_rx: received an IP packet
> ```

---

### NIC 实现完整代码参考

```c
// === e1000_transmit() ===
int
e1000_transmit(char *buf, int len)
{
  acquire(&e1000_lock);
  
  uint32 tail = regs[E1000_TDT];
  struct tx_desc *desc = &tx_ring[tail];
  
  if(!(desc->status & E1000_TXD_STAT_DD)){
    release(&e1000_lock);
    return -1;
  }
  
  if(tx_ring[tail].addr != 0)
    kfree((void*)tx_ring[tail].addr);
  
  desc->addr = (uint64)buf;
  desc->length = len;
  desc->cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS;
  
  regs[E1000_TDT] = (tail + 1) % TX_RING_SIZE;
  
  release(&e1000_lock);
  return 0;
}

// === e1000_recv() ===
static void
e1000_recv(void)
{
  acquire(&e1000_lock);
  
  while(1){
    int tail = regs[E1000_RDT];
    int idx = (tail + 1) % RX_RING_SIZE;
    struct rx_desc *desc = &rx_ring[idx];
    
    if(!(desc->status & E1000_RXD_STAT_DD))
      break;
    
    char *buf = (char*)desc->addr;
    int len = desc->length;
    
    char *new_buf = kalloc();
    if(new_buf == 0)
      panic("e1000_recv");
    desc->addr = (uint64)new_buf;
    desc->status = 0;
    
    regs[E1000_RDT] = idx;
    
    release(&e1000_lock);
    net_rx(buf, len);
    acquire(&e1000_lock);
  }
  
  release(&e1000_lock);
}
```

---

## Part Two: UDP Receive（moderate）

> **目标**：完成 `ip_rx()`、`sys_bind()`、`sys_recv()`，实现 UDP 接收路径。

### 前置知识速成

#### UDP 网络包结构

```
┌────────────────────────────────────────────────────────┐
│  Ethernet 头 (14B)  │  IP 头 (20B)  │  UDP 头 (8B)  │  Payload │
├─────────────────────┼───────────────┼────────────────┼──────────┤
│ dhost[6]  shost[6]  │  vhl tos ...  │  sport  dport  │  data... │
│ type[2]             │  src[4] dst[4]│  ulen   sum     │          │
└─────────────────────┴───────────────┴────────────────┴──────────┘
```

**各层头部的关键字段**：

| 层 | 结构体 | 需要读取的字段 | 用途 |
|----|--------|---------------|------|
| 以太网 | `struct eth` | `type` | 区分 ARP (0x0806) vs IP (0x0800) |
| IP | `struct ip` | `ip_p`, `ip_src`, `ip_dst` | 区分 TCP/UDP，获取源 IP |
| UDP | `struct udp` | `sport`, `dport`, `ulen` | 获取源/目标端口，负载长度 |

#### 网络字节序 vs 主机字节序

以太网、IP、UDP 头部字段使用**大端序**（网络字节序）。RISC-V CPU 使用**小端序**。提取多字节字段时必须转换：

```c
uint16 dport = ntohs(udp->dport);    // 2 字节：ntohs (network to host short)
uint32 src_ip = ntohl(ip->ip_src);   // 4 字节：ntohl (network to host long)
uint16 ulen = ntohs(udp->ulen);      // UDP 总长度（含 UDP 头）
```

这些转换宏定义在 `kernel/net.h` 中。

#### sleep/wakeup 机制

xv6 提供 `sleep(chan, lock)` 和 `wakeup(chan)` 实现进程的等待/唤醒：

```c
// 等待端
acquire(&lk);
while(condition_not_met)
  sleep(&chan, &lk);    // 原子地释放锁并休眠；唤醒后重新获取锁
// ... 使用共享数据 ...
release(&lk);

// 唤醒端
acquire(&lk);
// ... 修改共享数据（如入队新数据包）...
wakeup(&chan);           // 唤醒所有在该 chan 上等待的进程
release(&lk);
```

---

### 实现步骤

#### 第 1 步：设计数据结构

创建队列管理结构。可以将队列相关结构放在 `kernel/net.c` 的顶部：

```c
#define UDP_MAXPORT     65535
#define UDP_QUEUE_MAX   16    // 每端口最多排队 16 个数据包

struct udp_packet {
  struct udp_packet *next;    // 链表指针
  char  *buf;                 // 整个以太网帧缓冲区（便于释放）
  uint32 ip_src;              // 源 IP（主机字节序）
  uint16 sport;               // 源端口（主机字节序）
  uint8  *data;               // 指向 UDP 负载起始位置
  int    len;                 // 负载长度
};

struct {
  int bound;                  // 端口是否已绑定
  struct spinlock lock;       // 保护此端口的锁
  struct udp_packet *head;    // 队列头
  struct udp_packet *tail;    // 队列尾
  int nqueue;                 // 当前排队数量
} ports[UDP_MAXPORT + 1];
```

**设计要点**：
- 每个端口独立的锁，不同端口之间互不阻塞
- 链表实现 FIFO 队列，保证 `recv()` 按到达顺序返回
- 每端口最多 16 个等待数据包——防止恶意发送方耗尽内存

#### 第 2 步：实现 sys_bind()

```c
uint64
sys_bind(void)
{
  int port;
  argint(0, &port);
  
  if(port < 0 || port > UDP_MAXPORT)
    return -1;
  
  acquire(&ports[port].lock);
  ports[port].bound = 1;
  release(&ports[port].lock);
  
  return 0;
}
```

#### 第 3 步：实现 ip_rx() — UDP 数据包入队

`ip_rx()` 被 `net_rx()` 调用，传入以太网帧缓冲区。需要解析 IP/UDP 头、检查端口绑定状态、将数据包入队。

**处理流程**：

```
ip_rx(buf, len):
    ip = (struct ip*)((struct eth*)buf + 1)         // 跳过以太网头
    if ip->ip_p != IPPROTO_UDP: return               // 只处理 UDP
    
    udp = (struct udp*)(ip + 1)                      // 跳过 IP 头
    dport = ntohs(udp->dport)                         // 网络→主机字节序
    
    if !ports[dport].bound: 丢弃                      // 端口未绑定
    
    if ports[dport].nqueue >= UDP_QUEUE_MAX: 丢弃     // 队列已满
    
    分配 udp_packet 结构
    保存 ip_src, sport, data, len, buf
    追加到 ports[dport] 链表尾部 (FIFO)
    ports[dport].nqueue++
    
    wakeup(&ports[dport])                             // 唤醒等待进程
```

**关键代码**：

```c
void
ip_rx(char *buf, int len)
{
  static int seen_ip = 0;
  if(seen_ip == 0)
    printf("ip_rx: received an IP packet\n");
  seen_ip = 1;

  struct eth *eth = (struct eth *)buf;
  struct ip *ip = (struct ip *)(eth + 1);
  
  // 只处理 UDP 协议
  if(ip->ip_p != IPPROTO_UDP){
    kfree(buf);
    return;
  }
  
  struct udp *udp = (struct udp *)(ip + 1);
  
  // 网络字节序转换
  uint16 dport = ntohs(udp->dport);
  
  if(dport > UDP_MAXPORT){
    kfree(buf);
    return;
  }
  
  acquire(&ports[dport].lock);
  
  if(!ports[dport].bound){
    release(&ports[dport].lock);
    kfree(buf);
    return;
  }
  
  // 队列已满，丢弃
  if(ports[dport].nqueue >= UDP_QUEUE_MAX){
    release(&ports[dport].lock);
    kfree(buf);
    return;
  }
  
  // 分配队列节点
  struct udp_packet *pkt = kalloc();
  if(pkt == 0){
    release(&ports[dport].lock);
    kfree(buf);
    return;
  }
  
  pkt->buf = buf;                    // 保存以便后续释放
  pkt->ip_src = ntohl(ip->ip_src);
  pkt->sport = ntohs(udp->sport);
  pkt->data = (uint8 *)(udp + 1);   // 指向 UDP 负载
  pkt->len = ntohs(udp->ulen) - sizeof(struct udp);
  pkt->next = 0;
  
  // 追加到队尾 (FIFO)
  if(ports[dport].tail)
    ports[dport].tail->next = pkt;
  else
    ports[dport].head = pkt;
  ports[dport].tail = pkt;
  ports[dport].nqueue++;
  
  wakeup(&ports[dport]);
  release(&ports[dport].lock);
}
```

#### 第 4 步：实现 sys_recv() — 等待并返回数据包

```c
uint64
sys_recv(void)
{
  int dport;
  uint64 src_addr, sport_addr, buf_addr;
  int maxlen;
  struct proc *p = myproc();
  
  argint(0, &dport);
  argaddr(1, &src_addr);
  argaddr(2, &sport_addr);
  argaddr(3, &buf_addr);
  argint(4, &maxlen);
  
  if(dport < 0 || dport > UDP_MAXPORT)
    return -1;
  
  acquire(&ports[dport].lock);
  
  // 等待直到有数据包到达
  while(ports[dport].head == 0)
    sleep(&ports[dport], &ports[dport].lock);
  
  // 取出队首
  struct udp_packet *pkt = ports[dport].head;
  ports[dport].head = pkt->next;
  if(ports[dport].head == 0)
    ports[dport].tail = 0;
  ports[dport].nqueue--;
  
  release(&ports[dport].lock);
  
  // 拷贝数据到用户空间
  int n = pkt->len;
  if(n > maxlen) n = maxlen;
  
  if(copyout(p->pagetable, buf_addr, pkt->data, n) < 0){
    kfree(pkt->buf);
    kfree(pkt);
    return -1;
  }
  
  // 写回源 IP 和源端口
  uint32 src = pkt->ip_src;
  uint16 sport = pkt->sport;
  if(copyout(p->pagetable, src_addr, (char*)&src, sizeof(src)) < 0 ||
     copyout(p->pagetable, sport_addr, (char*)&sport, sizeof(sport)) < 0){
    kfree(pkt->buf);
    kfree(pkt);
    return -1;
  }
  
  kfree(pkt->buf);   // 释放以太网帧缓冲区
  kfree(pkt);        // 释放队列节点
  
  return n;
}
```

**关键细节**：
- `sleep()` 必须在持有 `ports[dport].lock` 时调用，它会原子地释放锁并让出 CPU
- 被 `wakeup()` 唤醒后 `sleep()` 会重新获取锁
- 必须用 `copyout()` 将内核数据拷贝到用户空间
- 记得释放 `pkt->buf`（以太网帧）和 `pkt`（队列节点），否则会内存泄漏

---

### 完整调用链

```
发送路径                            接收路径
════════                            ════════
用户: send(sport, dst, dport,      用户: recv(dport, ...)
          buf, len)                          │
  │                                        │ sys_recv() ← sleep/wakeup
  │ sys_send()                             │   ↑
  │   → 构建 ETH+IP+UDP 头               │   │
  │   → e1000_transmit()                  │   │
  │       → 填充 TX 描述符                │ ip_rx() ← 入队 + wakeup
  │       → 更新 TDT                       │   ↑
  │                                        │ net_rx() ← 以太网类型分派
  │                                        │   ↑
  ▼                                        │ e1000_recv() ← 中断处理
E1000 硬件 → DMA 发送                      │   ↑
                                          E1000 硬件 → DMA 接收 → 中断
```

---

## 测试

### 运行完整验收

```bash
# 终端 1 — 启动测试服务（宿主机）
$ python3 nettest.py grade

# 终端 2 — 启动 xv6 并运行测试
$ make qemu
$ nettest grade
```

### 预期输出

**宿主机**：
```
txone: OK
rxone: sending one UDP packet
```

**xv6**：
```
txone: sending one packet
arp_rx: received an ARP packet
ip_rx: received an IP packet
ping0: starting
ping0: OK
ping1: starting
ping1: OK
ping2: starting
ping2: OK
ping3: starting
ping3: OK
dns: starting
DNS arecord for pdos.csail.mit.edu. is 128.52.129.126
dns: OK
free: OK
```

### 各测试含义

| 测试 | 含义 |
|------|------|
| `txone` | 发送单个 UDP 包，验证 e1000_transmit() |
| `rxone` | 接收单个 UDP 包（含 ARP），验证 e1000_recv() + ARP 回复 |
| `ping0` | 单次收发：发送一个包并等待回复 |
| `ping1` | 连续 20 次收发：验证环形队列回绕 |
| `ping2` | 双端口交替收发：验证端口隔离 |
| `ping3` | 压力测试 + 队列限制：验证每端口 16 个限制 + 端口间隔离 |
| `dns` | 向 Google DNS (8.8.8.8:53) 发送查询，验证完整网络栈 |
| `free` | 内存泄漏检测：测试前后空闲页数对比 |

---

## 容易遇到的陷阱

1. **字节序忘记转换**：`sport`、`dport`、`ulen`、`ip_src`、`ip_dst` 等字段都必须用 `ntohs()`/`ntohl()` 转换。不转换会导致端口号不匹配、长度错误。

2. **RX 缓冲区未替换**：取走数据包后必须用 `kalloc()` 分配新缓冲区，否则 E1000 后续 DMA 会覆盖已取走的数据或造成缓冲区耗尽。

3. **net_rx() 在锁内调用导致死锁**：ARP 回复会调用 `e1000_transmit()`。如果 `e1000_recv()` 持有 `e1000_lock` 然后调用 `net_rx()` → `arp_rx()` → `e1000_transmit()`，会死锁。解决方案：在调用 `net_rx()` 前释放锁，调用后重新获取。

4. **copyout() 的用户地址**：`sys_recv()` 中 `*src` 和 `*sport` 是用户空间的指针，必须用 `copyout()` 写入，不能直接解引用。

5. **内存泄漏**：每个丢弃的数据包（端口未绑定、队列满）都需要 `kfree(buf)`。每个被 `recv()` 取走的数据包都需要 `kfree(buf)` + `kfree(pkt)`。`free: OK` 测试验证无泄漏。

6. **sleep/wakeup 的锁语义**：`sleep()` 的第二个参数必须与保护等待条件的锁一致。`sleep()` 原子地释放锁并阻塞；被唤醒后重新获取锁。

7. **TX Ring 的 DD 位**：首次调用 `e1000_transmit()` 时所有槽位的 DD 位必须已置位，否则会被误判为环满。`e1000_init()` 已正确初始化。

---

## 修改文件汇总

| # | 文件 | 修改内容 |
|---|------|---------|
| 1 | `kernel/e1000.c` | 实现 `e1000_transmit()` 和 `e1000_recv()` |
| 2 | `kernel/net.c` | 实现 `sys_bind()`、`sys_recv()`、`ip_rx()` + 添加队列管理数据结构 |
| 3 | `kernel/proc.c` | （可选）添加 `netinit()` 调用 |

---

## 核心概念回顾

```
┌──────────────────────────────────────────────────────────────────┐
│                       网卡驱动 (e1000.c)                          │
│                                                                  │
│  发送：                           接收：                          │
│  ┌─────────────────┐             ┌─────────────────┐              │
│  │ TX Ring (16槽)   │             │ RX Ring (16槽)   │              │
│  │  驱动 → 填描述符  │             │  硬件 → DMA 写入 │              │
│  │  硬件 → 读并发送  │             │  驱动 → 取走处理 │              │
│  │  硬件 → 置 DD 位  │             │  驱动 → 补新缓冲 │              │
│  └─────────────────┘             └─────────────────┘              │
│                                                                  │
├───────────────────────────────────────────────────────────────────┤
│                       网络栈 (net.c)                               │
│                                                                  │
│  发送路径：                      接收路径：                        │
│  send()                           net_rx()                       │
│    → 构建 ETH+IP+UDP 头             → ETH type → ARP? IP?         │
│    → e1000_transmit()               → arp_rx() 或 ip_rx()        │
│                                     → ip_rx(): UDP入队+wakeup    │
│  recv() ← sleep/wakeup ← ports[]  │
│    → 队首出队                       │
│    → copyout() 到用户空间          │
└───────────────────────────────────────────────────────────────────┘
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

4. 提交清单：
   - `time.txt` — 实验花费时间
   - `kernel/e1000.c` — E1000 驱动实现
   - `kernel/net.c` — UDP 协议栈实现
   - 所有修改过的源文件

运行 `make zipball` 前请确保：
- 所有修改已 `git commit`
- `make grade` 全部测试通过
- `git status` 中没有以 `??` 开头的未跟踪文件

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Networking*
