#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "user/user.h"
#include "kernel/riscv.h"

#define DATASIZE (8*4096)

int
main(int argc, char *argv[])
{
  if(argc != 2){
    printf("Usage: secret the-secret\n");
    exit(1);
  }

  // 在堆上分配 8 页内存，data 指向堆虚拟地址
  char *data = sbrk(DATASIZE);
  if(data == (char*)-1){
    printf("sbrk fail\n");
    exit(1);
  }

  strcpy(data, "This may help.");
  strcpy(data + 16, argv[1]);

  // 进程退出前主动缩堆，把堆物理页释放进内核空闲链表
  sbrk(-DATASIZE);
  exit(0);
}