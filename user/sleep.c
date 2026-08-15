#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

//int pause(int);       暂停n个tick

int main(int argc, char *argv[])//argc代表命令行参数个数，argv是命令行字符串指针数组
{

  if(argc < 2)//由于“sleep”占用一个参数argv[0]，所以参数个数至少为两个，否则说明少参数
  {
    fprintf(2, "sleep后应该至少有一个正整数\n");   // 打印错误到stderr，也就是错误输出。
    exit(1);                              // 异常退出
  }

  int ticks = atoi(argv[1]); // argv[1] 是字符串，用 atoi 转成整数

  pause(ticks); // 调用 pause 系统调用，暂停 ticks 个 tick

  exit(0);  // 正常退出
}