#include "kernel/types.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{
  char *mem;
  int sz = 4096 * 64;  // 申请 64 页

  mem = sbrk(sz);
  if(mem == (char*)-1){
    fprintf(2, "sbrk failed\n");
    exit(1);
  }

  // 扫描所有已分配的内存
  for(int i = 0; i < sz; i++){
    // 找到可打印字符串的开头
    if((mem[i] >= 'a' && mem[i] <= 'z') ||
       (mem[i] >= 'A' && mem[i] <= 'Z')){
      int j = i;
      while(j < sz && mem[j] != 0 &&
            ((mem[j] >= 'a' && mem[j] <= 'z') ||
             (mem[j] >= 'A' && mem[j] <= 'Z'))){
        j++;
      }
      if(j > i && mem[j] == 0){  // 找到 null 结尾的可打印字符串
        printf("%s\n", &mem[i]);
        exit(0);
      }
      i = j;
    }
  }
  exit(0);
}