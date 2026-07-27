#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "e1000_dev.h"

#define TX_RING_SIZE 16
static struct tx_desc tx_ring[TX_RING_SIZE] __attribute__((aligned(16)));

#define RX_RING_SIZE 16
static struct rx_desc rx_ring[RX_RING_SIZE] __attribute__((aligned(16)));

// remember where the e1000's registers live.
static volatile uint32 *regs;

struct spinlock e1000_lock;

// called by pci_init().
// xregs is the memory address at which the
// e1000's registers are mapped.
// this code loosely follows the initialization directions
// in Chapter 14 of Intel's Software Developer's Manual.
void
e1000_init(uint32 *xregs)
{
  int i;

  initlock(&e1000_lock, "e1000");

  regs = xregs;

  // Reset the device
  regs[E1000_IMS] = 0; // disable interrupts
  regs[E1000_CTL] |= E1000_CTL_RST;
  regs[E1000_IMS] = 0; // redisable interrupts
  __sync_synchronize();

  // [E1000 14.5] Transmit initialization
  memset(tx_ring, 0, sizeof(tx_ring));
  for (i = 0; i < TX_RING_SIZE; i++) {
    tx_ring[i].status = E1000_TXD_STAT_DD;
    tx_ring[i].addr = 0;
  }
  regs[E1000_TDBAL] = (uint64) tx_ring;
  if(sizeof(tx_ring) % 128 != 0)
    panic("e1000");
  regs[E1000_TDLEN] = sizeof(tx_ring);
  regs[E1000_TDH] = regs[E1000_TDT] = 0;
  
  // [E1000 14.4] Receive initialization
  memset(rx_ring, 0, sizeof(rx_ring));
  for (i = 0; i < RX_RING_SIZE; i++) {
    rx_ring[i].addr = (uint64) kalloc();
    if (!rx_ring[i].addr)
      panic("e1000");
  }
  regs[E1000_RDBAL] = (uint64) rx_ring;
  if(sizeof(rx_ring) % 128 != 0)
    panic("e1000");
  regs[E1000_RDH] = 0;
  regs[E1000_RDT] = RX_RING_SIZE - 1;
  regs[E1000_RDLEN] = sizeof(rx_ring);

  // filter by qemu's MAC address, 52:54:00:12:34:56
  regs[E1000_RA] = 0x12005452;
  regs[E1000_RA+1] = 0x5634 | (1<<31);
  // multicast table
  for (int i = 0; i < 4096/32; i++)
    regs[E1000_MTA + i] = 0;

  // transmitter control bits.
  regs[E1000_TCTL] = E1000_TCTL_EN |  // enable
    E1000_TCTL_PSP |                  // pad short packets
    (0x10 << E1000_TCTL_CT_SHIFT) |   // collision stuff
    (0x40 << E1000_TCTL_COLD_SHIFT);
  regs[E1000_TIPG] = 10 | (8<<10) | (6<<20); // inter-pkt gap

  // receiver control bits.
  regs[E1000_RCTL] = E1000_RCTL_EN | // enable receiver
    E1000_RCTL_BAM |                 // enable broadcast
    E1000_RCTL_SZ_2048 |             // 2048-byte rx buffers
    E1000_RCTL_SECRC;                // strip CRC
  
  // ask e1000 for receive interrupts.
  regs[E1000_RDTR] = 0; // interrupt after every received packet (no timer)
  regs[E1000_RADV] = 0; // interrupt after every packet (no timer)
  regs[E1000_IMS] = (1 << 7); // RXDW -- Receiver Descriptor Write Back
}

int
e1000_transmit(char *buf, int len)
{
  //
  // Your code here.
  //
  // buf contains an ethernet frame; program it into
  // the TX descriptor ring so that the e1000 sends it. Stash
  // a pointer so that it can be freed after send completes.
  //
  // return 0 on success.
  // return -1 on failure (e.g., there is no descriptor available)
  // so that the caller knows to free buf.
  //
  acquire(&e1000_lock); // 加锁，独占操作TX环形队列
  
  uint32 tail = regs[E1000_TDT]; // 获取CPU发送指针TDT
  struct tx_desc *desc = &tx_ring[tail]; // 取出当前空闲槽位描述符
  
  // 判断槽位是否空闲：DD位=1 代表网卡已经发送完该槽位旧数据包，可以复用
  if(!(desc->status & E1000_TXD_STAT_DD)){
    release(&e1000_lock);
    return -1; // TX队列满，无空闲描述符，发送失败
  }
  
  // 如果该槽位上次发送的缓冲区还存在，释放旧内存（避免内存泄漏）
  if(tx_ring[tail].addr != 0)
    kfree((void*)tx_ring[tail].addr);
  
  // 填充发送描述符，告知网卡待发送数据包信息
  desc->addr = (uint64)buf;    // DMA缓冲区物理地址：上层传入的帧数据
  desc->length = len;           // 以太网帧有效长度
  desc->cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS;
  // EOP：End Of Packet，标记该描述符是一个完整数据包（单描述符发包）
  // RS：Report Status，发送完成后硬件置DD状态位，通知CPU发送完毕
  
  // TDT指针自增模16，移动到下一个槽位，通知网卡新数据包就绪
  regs[E1000_TDT] = (tail + 1) % TX_RING_SIZE;
  
  release(&e1000_lock); // 释放自旋锁
  return 0; // 发送入队成功
}





static void
e1000_recv(void)
{
  //
  // Your code here.
  //
  // Check for packets that have arrived from the e1000
  // Create and deliver a buf for each packet (using net_rx()).
  //
  acquire(&e1000_lock); // 加锁保护RX环形队列
  
  while(1){ // 循环处理所有已经到达的数据包
    int tail = regs[E1000_RDT]; // 获取CPU接收指针RDT
    int idx = (tail + 1) % RX_RING_SIZE; // 下一个待检查的描述符下标
    struct rx_desc *desc = &rx_ring[idx];
    
    // DD位=0：网卡还未完成该槽位DMA写入，没有新包，退出循环
    if(!(desc->status & E1000_RXD_STAT_DD))
      break;
    
    // 取出网卡DMA写入完成的数据包缓冲区与长度
    char *buf = (char*)desc->addr;
    int len = desc->length;
    
    // 分配一块新内核缓冲区替换旧缓冲区
    char *new_buf = kalloc();
    if(new_buf == 0) panic("e1000_recv");
    desc->addr = (uint64)new_buf; // 更新描述符缓冲区为新内存
    desc->status = 0; // 清空DD位，等待网卡下次写入数据
    
    regs[E1000_RDT] = idx; // 更新RDT指针，告知网卡该槽位可重新用于接收
    
    release(&e1000_lock); // 解锁，递交数据包给上层网络栈
    net_rx(buf, len); // net_rx：xv6网络栈入口，处理以太网帧（解析IP/TCP）
    acquire(&e1000_lock); // 重新加锁，继续循环处理下一个数据包
  }
  
  release(&e1000_lock);
}

void
e1000_intr(void)
{
  // tell the e1000 we've seen this interrupt;
  // without this the e1000 won't raise any
  // further interrupts.
  regs[E1000_ICR] = 0xffffffff;

  e1000_recv();
}
