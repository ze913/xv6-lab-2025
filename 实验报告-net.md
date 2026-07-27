# Lab: Networking — 实验报告

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/net.html
> **学生**: 赵恩泽
> **完成时间**: 2026/7/26

---

## 实验概述

本实验是 xv6 系列的网络实验，核心任务是实现 **E1000 网卡驱动程序** 和 **UDP 协议栈接收路径**。通过本实验，你将理解网络设备驱动的工作原理、DMA 环形缓冲区机制、以及用户数据报协议 (UDP) 的基本实现。

| 序号 | 任务                            | 难度     | 状态 |
|------|---------------------------------|----------|------|
| 1    | e1000_transmit() — 发送数据包   | moderate | ✅    |
| 2    | e1000_recv() — 接收数据包       | moderate | ✅    |
| 3    | UDP 接收路径 — ip_rx() / sys_recv() / sys_bind() | moderate | ✅    |

---

## 1. Part One: NIC — e1000_transmit()（moderate）

### 1）实验目的

- 理解 E1000 DMA 发送环形缓冲区的工作原理
- 掌握 `struct tx_desc` 描述符格式（Intel 手册 Section 3.3.3）
- 学会使用 E1000 内存映射控制寄存器（E1000_TDT）
- 正确处理发送完成后的缓冲区释放

### 2）实验步骤

#### 设计思路

`e1000_transmit()` 被 `net.c` 中的网络栈调用，传入一个含有完整以太网帧的 `kalloc()` 分配的缓冲区。驱动程序需要：

1. 读取 `E1000_TDT` 寄存器，获取 E1000 期望的下一个 TX 描述符索引
2. 检查该描述符的 `E1000_TXD_STAT_DD` 位——如果未设置，说明 E1000 尚未完成该槽位的前一次传输，返回 -1（环形队列满）
3. 如果前一次传输已完成，`kfree()` 释放该槽位上一次使用的缓冲区
4. 填充描述符：设置 `addr` 指向数据包、`length` 为数据包长度、`cmd` 设置 `E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS`
5. 更新 `E1000_TDT` = `(索引 + 1) % TX_RING_SIZE`

#### 核心流程

```
e1000_transmit(buf, len):
    获取自旋锁 e1000_lock
    tail = regs[E1000_TDT]                  // 读尾指针
    desc = &tx_ring[tail]                    // 获取当前描述符
    if (!(desc->status & E1000_TXD_STAT_DD)) // 检查是否完成
        释放锁，返回 -1                      // 环形队列满
    if (tx_ring[tail].addr != 0)
        kfree((void*)tx_ring[tail].addr)    // 释放旧缓冲区
    desc->addr = (uint64)buf                // 设置数据包地址
    desc->length = len                      // 设置长度
    desc->cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS  // 设置命令标志
    regs[E1000_TDT] = (tail + 1) % TX_RING_SIZE  // 更新尾指针
    释放自旋锁，返回 0
```

#### 测试

在 xv6 中运行 `nettest txone`，在宿主机运行 `python3 nettest.py txone`：

![image-20260727165655764](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260727165655764.png)

宿主机端输出 `txone: OK`。同时可用 `tcpdump -XXnr packets.pcap` 查看捕获的数据包：

![image-20260727165719121](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260727165719121.png)

![image-20260727170725617](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260727170725617.png)

### 3）实验中遇到的问题和解决办法

- **TX 描述符未初始化**：初始化时 `tx_ring[i].status` 必须设为 `E1000_TXD_STAT_DD`，否则第一次调用 `e1000_transmit()` 会因检查 DD 位失败而返回 -1。`e1000_init()` 中已正确设置。
- **忘记释放旧缓冲区**：每次成功发送后需要 `kfree()` 释放该槽位上一次使用的缓冲区。如果跳过这一步，会逐渐消耗掉所有物理页，最终导致系统无内存可用。

### 4）实验心得

​       通过实现 `e1000_transmit()`，我第一次理解了 NIC 驱动的 DMA 工作模型。驱动程序并不直接操作网络硬件发送比特流，而是将数据包描述符放入共享内存中的环形队列，由硬件自主读取和发送。这种"生产者-消费者"模型高效且解耦——CPU 只需维护内存中的描述符，I/O 操作完全由 DMA 引擎完成。

---

## 2. Part One: NIC — e1000_recv()（moderate）

### 1）实验目的

- 理解 E1000 DMA 接收环形缓冲区的工作原理
- 掌握 `struct rx_desc` 描述符格式（Intel 手册 Section 3.2.3）
- 学会检测新到达的数据包（E1000_RXD_STAT_DD 标志）
- 正确处理缓冲区替换和尾指针更新

### 2）实验步骤

#### 设计思路

`e1000_recv()` 由中断处理程序 `e1000_intr()` 调用，也可以在内核线程中轮询调用。驱动程序需要：

1. 从 `regs[E1000_RDT]` 获取当前尾指针，计算下一个待检查的索引 `(tail + 1) % RX_RING_SIZE`
2. 检查该描述符的 `E1000_RXD_STAT_DD` 位——如果未设置，说明没有新数据包，停止
3. 如果 DD 位被设置，说明 E1000 已 DMA 了一个新数据包到此缓冲区
4. 调用 `net_rx()` 将数据包（`rx_desc.addr` 指向的缓冲区 + `rx_desc.length` 字节）交给上层网络栈
5. 使用 `kalloc()` 分配一个新缓冲区替换已被取走的缓冲区
6. 清除描述符的 `status` 字段
7. 更新 `regs[E1000_RDT]` 为刚处理完的描述符索引
8. 循环处理（可能同时到达多个数据包）

#### 核心流程

```
e1000_recv():
    获取自旋锁 e1000_lock   
    while (true):
        tail = regs[E1000_RDT]
        idx = (tail + 1) % RX_RING_SIZE
        desc = &rx_ring[idx]
        if (!(desc->status & E1000_RXD_STAT_DD))
            break;                          // 没有更多新数据包  
        buf = (char*)desc->addr            // 取走数据包
        len = desc->length     
        // 分配新缓冲区替换
        new_buf = kalloc()
        desc->addr = (uint64)new_buf
        desc->status = 0                   // 清除 DD 位 
        regs[E1000_RDT] = idx              // 更新尾指针       
        // 解锁后调用 net_rx（可能触发 e1000_transmit）
        释放自旋锁
        net_rx(buf, len)
        获取自旋锁   
    释放自旋锁
```

#### 测试

在 xv6 中运行，在宿主机运行 `python3 nettest.py rxone`。正确时 xv6 输出：

![image-20260727170902409](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260727170902409.png)

同时 `tcpdump -XXnr packets.pcap` 应显示 ARP Request、ARP Reply 和 UDP 数据包。

![image-20260727170945738](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260727170945738.png)

### 3）实验中遇到的问题和解决办法

- **忘记分配新缓冲区**：最初实现时直接使用了缓冲区而没有分配新的，导致 E1000 后续收到的数据包 DMA 到了已被 `net_rx()` 取走的缓冲区。`e1000_init()` 展示了正确的模式——先 `kalloc()` 再设置 `addr`。
- **net_rx() 在锁内调用导致死锁**：ARP 回复会调用 `e1000_transmit()`，如果两个函数使用同一把自旋锁并且 `net_rx()` 在持有锁时被调用，就会死锁。解决方案是在调用 `net_rx()` 前释放锁，调用后重新获取。
- **RX Ring 环绕处理**：当收包总数超过 `RX_RING_SIZE (16)` 时，描述符索引会自动环绕。while 循环中的 `idx = (tail + 1) % RX_RING_SIZE` 保证了正确性。

### 4）实验心得

​      接收路径比发送路径更复杂，因为它涉及异步事件——数据包随时可能到达。接收驱动需要在以下关注点之间取得平衡：
- **及时性**：及时检查并取走新数据包，防止 DMA 覆盖未处理的缓冲区
- **内存管理**：每个数据包被取走后必须立即补充新缓冲区，保持 RX Ring 始终有可用槽位
- **并发安全**：中断处理程序可能与内核线程并发访问 E1000，需要自旋锁保护（但调用 `net_rx()` 前必须释放锁）

---

## 3. Part Two: UDP Receive — ip_rx() / sys_bind() / sys_recv()（moderate）

### 1）实验目的

- 理解 UDP 协议的数据包格式（以太网头 → IP 头 → UDP 头 → 负载）
- 掌握网络字节序与主机字节序的转换（`ntohs`, `ntohl`）
- 实现用户进程等待 UDP 数据包的睡眠/唤醒机制
- 实现每个端口最多 16 个数据包的队列限制

### 2）实验步骤

#### 数据结构设计

需要设计一个结构体来管理绑定的端口及其数据包队列：

```c
#define UDP_MAXPORT  65535
#define UDP_QUEUE_MAX 16       // 每个端口最多排队 16 个数据包

struct udp_packet {
  struct udp_packet *next;     // 链表指针
  uint32 ip_src;               // 源 IP 地址
  uint16 sport;                // 源端口号
  uint8 *data;                 // UDP 负载
  int len;                     // 负载长度
};

struct udp_port {
  int bound;                   // 是否已绑定
  struct spinlock lock;        // 保护此端口队列的锁
  struct udp_packet *head;     // 队列头（最早到达的）
  struct udp_packet *tail;     // 队列尾（用于入队）
  int nqueue;                  // 当前队列长度
};

struct udp_port ports[UDP_MAXPORT + 1];
```

**设计要点**：
- 用固定数组（或哈希表）管理端口，端口号直接作为索引
- 每个端口维护一个 FIFO 队列（链表实现），保证 `recv()` 按到达顺序返回数据包
- 每端口最多 16 个等待数据包，超出则丢弃
- `recv()` 在队列为空时调用 `sleep()` 等待，`ip_rx()` 中调用 `wakeup()` 唤醒

#### 第 1 步：实现 sys_bind()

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

#### 第 2 步：实现 ip_rx() — UDP 数据包入队

**数据包结构**（来自 E1000 DMA 缓冲区）：

```
┌──────────────┬──────────────┬──────────────┬──────────────┐
│  Ethernet头  │    IP头      │   UDP头      │   UDP负载    │
│  (14 bytes)  │  (20 bytes)  │  (8 bytes)   │  (ulen-8 B)  │
└──────────────┴──────────────┴──────────────┴──────────────┘
```

需要从 IP/UDP 头部提取 `ip_src`、`sport`、`dport`、`ulen`，注意使用 `ntohs()`/`ntohl()` 进行网络字节序→主机字节序转换。

`ip_rx()` 的处理流程：

```
ip_rx(buf, len):
    // 1. 解析协议头
    eth = (struct eth *)buf
    ip  = (struct ip *)(eth + 1)              // 跳过 14 字节以太网头
    if ip->ip_p != IPPROTO_UDP:               // 仅处理 UDP
        kfree(buf); return
    udp = (struct udp *)(ip + 1)              // 跳过 20 字节 IP 头
    dport = ntohs(udp->dport)                 // 网络字节序 → 主机序
    sport = ntohs(udp->sport)
    src_ip = ntohl(ip->ip_src)
    ulen = ntohs(udp->ulen)
    // 2. 校验与过滤
    if dport > UDP_MAXPORT: kfree(buf); return    // 非法端口号
    acquire(&ports[dport].lock)
    if !ports[dport].bound:                       // 端口未绑定
        release(...); kfree(buf); return
    if ports[dport].nqueue >= 16:                 // 队列满，丢弃
        release(...); kfree(buf); return
    // 3. 构造队列节点并入队
    pkt = kalloc()                                // 分配 udp_packet 节点
    pkt->data = (uint8 *)(udp + 1)               // 跳过 8 字节 UDP 头，指向负载
    pkt->len = ulen - sizeof(struct udp)
    pkt->ip_src = src_ip
    pkt->sport = sport
    pkt->next = 0
    // FIFO 入队：追加到链表尾部
    if ports[dport].tail:
        ports[dport].tail->next = pkt
    else:
        ports[dport].head = pkt
    ports[dport].tail = pkt
    ports[dport].nqueue++
    // 4. 唤醒等待进程
    wakeup(&ports[dport])
    release(&ports[dport].lock)
```

`sys_recv()` 的处理流程：

```
sys_recv(dport, &src_ip, &sport, buf, maxlen):
    // 1. 参数校验
    if dport < 0 || dport > UDP_MAXPORT: return -1
    p = myproc()
    // 2. 等待数据包到达
    acquire(&ports[dport].lock)
    while ports[dport].head == 0:                // 队列为空则睡眠
        sleep(&ports[dport], &ports[dport].lock) // sleep() 内原子地释放锁并让出 CPU
                                                 // 被唤醒后重新获取锁，再次检查条件
    // 3. 取出队首数据包（FIFO 出队）
    pkt = ports[dport].head
    ports[dport].head = pkt->next
    if ports[dport].head == 0:                   // 队列变空，tail 也置空
        ports[dport].tail = 0
    ports[dport].nqueue--
    release(&ports[dport].lock)
    // 4. 拷贝数据到用户空间
    n = min(pkt->len, maxlen)
    copyout(p->pagetable, buf, pkt->data, n)     // 拷贝 UDP 负载
    copyout(p->pagetable, &src_ip, &pkt->ip_src, 4) // 写回"谁发给我的"
    copyout(p->pagetable, &sport, &pkt->sport, 2)    // 写回源端口
    // 5. 清理与返回
    kfree(pkt)                                   // 释放队列节点（注意：原始 mbuf 由调用方管理）
    return n                                     // 返回实际拷贝的字节数
```

**关键细节**：
- `sleep(&ports[dport], &ports[dport].lock)` — 第二个参数传入锁，`sleep()` 在让出 CPU 前会释放锁，被唤醒后会重新获取锁。这保证了等待条件（队列是否为空）的原子性
- 必须用 `copyout()` 将内核态数据拷贝到用户空间，不能直接访问用户态地址
- 源 IP（`*src`）是 32 位整数，源端口（`*sport`）是 16 位整数

#### 测试

运行完整验收（先启动 `python3 nettest.py grade`，再在 xv6 中运行 `nettest grade`）：

**宿主机输出**：

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260727181310098.png" alt="image-20260727181310098" style="zoom:50%;" />

**xv6 输出**：

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260727181324299.png" alt="image-20260727181324299" style="zoom:50%;" />

### 3）实验中遇到的问题和解决办法

- **字节序问题**：以太网、IP、UDP 头部使用大端序（网络字节序），而 RISC-V CPU 使用小端序。从包中提取 `sport`、`dport`、`ulen`、`ip_src` 等多字节字段时必须使用 `ntohs()`/`ntohl()` 转换。忘记转换会导致端口号/长度完全不匹配，数据包被静默丢弃。
- **队列满时的丢弃策略**：每个端口最多排队 16 个数据包。`ping3` 测试通过大量发包（257+ 个）来验证这一限制——某些端口的数据包会被丢弃，但不影响其他端口的正常收发。实现时需要注意：丢弃一个端口的数据包不能影响其他端口。
- **内存泄漏**：每个被丢弃的数据包、每个被 `recv()` 取走的数据包，其 `buf`（以太网帧缓冲区）和 `pkt`（队列节点）都需要 `kfree()`。可以使用 `free: OK` 测试（比较操作前后的空闲物理页数）来检测内存泄漏。

### 4）实验心得

实现 UDP 接收路径让我深刻理解了网络协议栈的分层架构：

```
应用层      nettest.c       ← recv()/send() 系统调用
       ═══════════════════════  系统调用边界
传输层      net.c:socket     ← UDP 端口绑定/排队/分发
网络层      net.c:ip_rx()    ← IP 协议解析（检查 ip_p、提取 src/dst）
链路层      net.c:net_rx()   ← 以太网类型解析（分派 ARP vs IP）
       ═══════════════════════  硬件抽象边界
驱动层      e1000.c          ← DMA 环形缓冲区管理
硬件        E1000 网卡        ← DMA 引擎、中断、寄存器
```

每一层只关注自己的协议头，将负载递交给上一层。`ip_rx()` 只看 IP 头中的 `ip_p`（协议字段），判断是 UDP 后就提取 IP 负载（UDP 包）交给队列管理代码。这种分层解耦是网络栈设计的精髓。

---

## 实验总结

通过本次 Lab: Networking，我获得了以下关键收获：

1. **设备驱动编程模型**：DMA + 描述符环形队列是现代网络设备驱动的基础模式。CPU 不直接参与数据传输，只负责维护共享内存中的描述符，硬件自主完成 I/O。这种模型使高速网络（10Gbps+）成为可能。

2. **中断处理与并发**：网络驱动在中断上下文和进程上下文之间共享描述符环，必须小心处理锁。特别是 `net_rx()` 可能回调 `e1000_transmit()`（ARP 回复），如果两者使用同一把锁就会死锁。

3. **协议栈的分层解耦**：以太网帧 → IP 包 → UDP 数据报 → 应用层数据，每一层独立处理自己的头部，将负载向上传递。`net_rx()` 根据以太网类型分派，`ip_rx()` 根据 IP 协议号分派，清晰且可扩展。

   <img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260727182243016.png" alt="image-20260727182243016" style="zoom:50%;" />

---

*实验报告基于 MIT 6.1810 Fall 2025 Lab: Networking*
