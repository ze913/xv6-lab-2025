# Lab: Xv6 and Unix utilities — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/util.html
> **实验目的**: 熟悉 xv6 操作系统及其系统调用，通过编写多个 Unix 实用程序来掌握用户态编程、进程管理、管道通信、文件系统操作等基本概念。

---

## 实验概述

本实验是 xv6 系列的第一个实验，包含 **5 个需要实现的功能**（以及 1 个启动练习和 3 个可选挑战）。你将编写以下用户程序：

| 序号 | 程序 | 难度 | 涉及的系统调用 / 知识点 |
|------|------|------|--------------------------|
| 0 | Boot xv6 | easy | 环境搭建、编译运行 |
| 1 | `sleep` | easy | `pause()`、`atoi()`、命令行参数 |
| 2 | `sixfive` | moderate | `open()`、`read()`、字符串处理、文件 I/O |
| 3 | `memdump` | easy | C 指针、内存布局、格式化输出 |
| 4 | `find` | moderate | `open()`、`fstat()`、目录遍历、递归 |
| 5 | `exec`（find -exec） | moderate | `fork()`、`exec()`、`wait()`、进程管理 |

---

## 实验准备

### 获取代码

```bash
$ git clone git://g.csail.mit.edu/xv6-labs-2025
$ cd xv6-labs-2025
$ git checkout util   # 切换到 util 分支
```

### 构建和运行

```bash
$ make qemu
```

退出 qemu：按 `Ctrl-a` 然后按 `x`。

### 查看进程信息

在 xv6 shell 中按 `Ctrl-p`，内核会打印所有进程信息。

### 评分测试

```bash
$ make grade                    # 运行所有测试
$ ./grade-lab-util sleep        # 只运行 sleep 相关测试
$ make GRADEFLAGS=sleep grade   # 同上
```

### 提交

```bash
$ make zipball   # 生成 lab.zip，上传到 Gradescope
```

---

## 系统调用速查表

本实验涉及的主要系统调用（定义在 `user/user.h`）：

```c
int    pause(void);                // 暂停当前进程若干 tick（sleep 系统调用）
int    open(const char *file, int flags);  // 打开文件
int    read(int fd, char *buf, int n);     // 从文件描述符读取
int    write(int fd, char *buf, int n);    // 写入文件描述符
int    close(int fd);              // 关闭文件描述符
int    fork(void);                 // 创建子进程
int    exec(char *file, char *argv[]);     // 执行程序
int    wait(int *status);          // 等待子进程结束
int    fstat(int fd, struct stat *st);     // 获取文件信息
```

**常用用户函数**（定义在 `user/ulib.c`）：

```c
int    atoi(const char *s);       // 字符串转整数
int    strcmp(const char *p, const char *q);  // 字符串比较
char*  strchr(const char *s, char c);         // 在字符串中查找字符
```

---

## 0. Boot xv6（easy）— 环境搭建

### 任务说明

- 搭建 xv6 开发环境（RISC-V 工具链 + QEMU）
- 学习如何编译和运行 xv6
- 熟悉 Git 版本控制的基本使用
- 了解 xv6 的目录结构和构建流程

> 详细实验目的、步骤、问题记录和心得请写到「实验报告」中。

---

## 1. sleep（easy）— 🔰 入门详解

> 这是你的第一个 xv6 程序，下面会用「手把手」的方式带你走完整个流程。
> 把 sleep 做出来之后，其他几个练习的方法论是一样的，只是逻辑不同。

---

### 前置知识速成

在动手写代码之前，先花 5 分钟理解下面几个概念，不然看代码会一头雾水。

---

#### 📦 概念 1：xv6 用户程序长什么样？

每个 xv6 用户程序都是一个独立的 `.c` 文件，放在 `user/` 目录下。程序的结构就是标准的 C 语言：

```c
#include "kernel/types.h"   // 基本类型定义（uint, ushort 等）
#include "kernel/stat.h"    // 文件状态结构体 struct stat
#include "user/user.h"      // 系统调用声明 + 实用函数声明

int main(int argc, char *argv[])   // argc=参数个数, argv=参数数组
{
    // 你的代码

    exit(0);   // 程序结束，0 表示正常退出
}
```

**看一眼 `user/echo.c`（最简单的参考程序）**：

```c
#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{
  int i;

  for(i = 1; i < argc; i++){          // 遍历每个命令行参数
    write(1, argv[i], strlen(argv[i])); // 写到 fd=1（标准输出）
    if(i + 1 < argc){
      write(1, " ", 1);                // 参数之间加空格
    } else {
      write(1, "\n", 1);               // 最后加换行
    }
  }
  exit(0);                              // 正常退出
}
```

看到没？就是普通 C 语言。`argc` 和 `argv` 就是命令行参数的个数和内容，跟普通 C 程序的 `main` 完全一样。

---

#### 📦 概念 2：系统调用是怎么工作的？

当你调用 `pause()` 时，发生了什么？整个链路是这样的：

```
你的程序 sleep.c
  → 调用 pause()            （你在代码里写的）
  → user/usys.S 中的汇编    （自动生成的胶水代码）
  → ecall 指令              （CPU 指令，切换到内核态）
  → kernel/sysproc.c 的 sys_pause()  （内核真正执行功能）
  → 返回你的程序
```

**你不需要完全理解这个链路**，只需要知道：`pause()` 是一个系统调用，它在 `user/user.h` 中声明，你在代码中调用它即可。

看一眼 `user/user.h` 中相关的声明：
```c
int pause(int);    // 暂停 n 个 tick 的系统调用（注意：旧的 xv6 版本叫 sleep）
int uptime(void);  // 返回系统启动以来的 tick 数
```

看一眼 `kernel/sysproc.c` 中 `sys_pause()` 的实现（你不用改它，但看看能理解它在做什么）：
```c
uint64
sys_pause(void)
{
  int n;
  uint ticks0;

  argint(0, &n);                    // 从用户程序获取参数 n
  if(n < 0) n = 0;                 // 负数改成 0
  acquire(&tickslock);
  ticks0 = ticks;
  while(ticks - ticks0 < n){       // 循环等待，直到经过了 n 个 tick
    if(killed(myproc())){          // 如果进程被 kill 了，提前退出
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);     // 让出 CPU，等待下一个 tick 中断
  }
  release(&tickslock);
  return 0;
}
```

核心逻辑：记录当前 tick 数，然后循环等待，直到经过了 n 个 tick。每次循环调用 `sleep()` 让出 CPU（这是内核内部的 sleep 函数，不是用户态的 pause）。

---

#### 📦 概念 3：`pause(n)` — 唯一需要用的系统调用

```c
pause(n);   // 暂停 n 个 tick（约 n 个 10ms），之后程序继续执行
```

- `n` 是一个整数，表示暂停的 tick 数
- 一个 tick ≈ 定时器芯片发出一次中断的时间（在 xv6 中大约是 10ms，但别依赖这个具体值）
- 调用 `pause(10)` 大约暂停 0.1 秒

---

#### 📦 概念 4：`atoi()` — 把字符串变成整数

命令行参数 `argv[1]` 是字符串 `"10"`，不是整数 `10`。你需要用 `atoi()` 转换：

```c
int n = atoi("10");   // n = 10
int m = atoi("42");   // m = 42
```

这个函数在 `user/ulib.c` 中实现，声明在 `user/user.h` 中，你直接拿来用就行，不需要自己写。

看一眼源码（不需要深究）：
```c
int atoi(const char *s)
{
  int n;
  n = 0;
  while('0' <= *s && *s <= '9')    // 逐字符读取，碰到非数字就停
    n = n*10 + *s++ - '0';         // 经典字符串转整数算法
  return n;
}
```

---

#### 📦 概念 5：`fprintf()` — 打印错误信息到屏幕

当你需要输出错误提示时，用 `fprintf`：

```c
fprintf(2, "usage: sleep time\n");  // fd=2 是标准错误输出（stderr）
```

- 第一个参数 `2` 是文件描述符：`0`=stdin, `1`=stdout, `2`=stderr
- 第二个参数是格式字符串，跟 C 标准库的 `fprintf` 类似
- 这个函数在 `user/printf.c` 中实现

---

#### 📦 概念 6：`exit()` — 结束程序

```c
exit(0);   // 正常退出，返回码 0
exit(1);   // 异常退出，返回码 1（通常表示出错）
```

每个 xv6 用户程序结束前都要调用 `exit()`。

---

### 🏗️ 动手写代码

好了，概念讲完了。现在来写 `user/sleep.c`。我们需要做的事：

> **需求**：`sleep 10` → 暂停 10 个 tick；`sleep`（无参数）→ 打印错误提示并退出。

---

#### 步骤 1：编写 `user/sleep.c`

创建文件 `user/sleep.c`，写入以下内容：

```c
#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{
  // 检查参数个数：程序名本身占 argv[0]，所以有效参数从 argv[1] 开始
  // argc=1 表示用户只输入了 "sleep"，没有给时间参数
  if(argc < 2){
    fprintf(2, "usage: sleep time\n");   // 打印错误到 stderr
    exit(1);                              // 异常退出
  }

  // argv[1] 是字符串，用 atoi 转成整数
  int ticks = atoi(argv[1]);

  // 调用 pause 系统调用，暂停 ticks 个 tick
  pause(ticks);

  // 正常退出
  exit(0);
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `if(argc < 2)` | 检查用户是否给了参数。`argc` 至少为 1（程序名本身） |
| `fprintf(2, "...")` | 向 stderr 输出错误提示，`2` 代表标准错误 |
| `exit(1)` | 异常退出，返回值 1 表示出错 |
| `int ticks = atoi(argv[1])` | `argv[1]` 是 `"10"` 这样的字符串，`atoi` 转成整数 `10` |
| `pause(ticks)` | 调用内核的 pause 系统调用，暂停指定 tick 数 |
| `exit(0)` | 正常退出，返回值 0 表示成功 |

是不是很简单？核心代码就 **3 行**：检查参数 → 转换参数 → 调用系统调用。

---

#### 步骤 2：修改 Makefile

程序写好了，但 xv6 还不知道要编译它。你需要把它加到 Makefile 的 `UPROGS` 列表中。

编辑 `Makefile`，在 `UPROGS=\` 下面添加一行 `$U/_sleep\`：

```makefile
UPROGS=\
	$U/_cat\
	$U/_echo\
	$U/_forktest\
	$U/_grep\
	$U/_init\
	$U/_kill\
	$U/_ln\
	$U/_ls\
	$U/_mkdir\
	$U/_rm\
	$U/_sh\
	$U/_stressfs\
	$U/_usertests\
	$U/_grind\
	$U/_wc\
	$U/_zombie\
	$U/_logstress\
	$U/_forphan\
	$U/_dorphan\
	$U/_sleep\          # ← 添加这一行！
```

`$U` 在 Makefile 开头定义为 `user`，所以 `$U/_sleep` 展开后就是 `user/_sleep`，对应源文件 `user/sleep.c`。

---

#### 步骤 3：编译运行

```bash
$ make qemu
```

编译完成后，xv6 会启动。在 xv6 shell 中输入：

```
$ sleep 10
（等待一小会...）
$
```

如果没有报错、程序正常暂停并返回，说明 sleep 成功了！试试不带参数的情况：

```
$ sleep
usage: sleep time
$
```

---

#### 步骤 4：评分测试

退出 qemu（`Ctrl-a` 然后 `x`），运行评分脚本：

```bash
$ ./grade-lab-util sleep
```

如果看到 `PASS`，说明你的实现通过了测试！如果看到 `FAIL`，看错误信息来调试。

一共有 3 个 sleep 测试：
| 测试 | 分值 | 内容 |
|------|------|------|
| sleep, no arguments | 5 | 不带参数，不崩溃且打印错误 |
| sleep, returns | 5 | `sleep` 后跟 `echo OK`，检查是否正常返回 |
| sleep, makes syscall | 10 | `sleep 10`，检查是否真的调用了 pause 系统调用 |

---

### 📋 方法论总结

做这个实验的通用流程：

```
1. 阅读题目要求，理解程序要做什么
2. 创建 user/xxx.c，参考 user/ 目录下已有的程序写法
3. 在 Makefile 的 UPROGS 中添加 $U/_xxx\
4. make qemu 编译运行
5. 在 xv6 shell 中手动测试
6. ./grade-lab-util xxx 跑评分测试
7. 不通过 → 修改 → 重复
```

**其他 4 个练习（sixfive、memdump、find、exec）的套路完全一样**，只是业务逻辑不同。你现在已经掌握了方法，可以直接去做了。

---

## 2. sixfive（moderate）— 🔰 入门详解

> 这个练习教你如何用 `open()` 和 `read()` 读文件，然后用状态机思想逐字符解析内容。
> 套路和 sleep 完全一样：写 .c 文件 → 加 UPROGS → make qemu → 测试。

---

### 前置知识速成

在动手写代码之前，先理解几个新概念。

---

#### 📦 概念 1：`open()` — 打开文件，拿到"文件描述符"

xv6 中打开文件的函数和 Linux 几乎一样：

```c
int open(const char *path, int flags);
```

| 参数 | 含义 | 示例 |
|------|------|------|
| `path` | 文件路径 | `"sixfive.txt"` |
| `flags` | 打开模式 | `0` = 只读（`O_RDONLY`） |
| 返回值 | 文件描述符（0/1/2/3...），失败返回 `-1` | `fd = 3` |

看一眼声明（`user/user.h`）：
```c
int open(const char*, int);
```

**文件描述符是什么？** 就是一个整数编号。`0`=stdin, `1`=stdout, `2`=stderr，你打开的文件从 `3` 开始编号。之后所有的读写操作都用这个编号指代文件。

---

#### 📦 概念 2：`read()` — 从文件读数据

```c
int read(int fd, char *buf, int n);
```

| 参数 | 含义 |
|------|------|
| `fd` | 文件描述符 |
| `buf` | 存放读到的数据的缓冲区 |
| `n` | 最多读多少字节 |
| 返回值 | 实际读到的字节数，0 表示读到文件末尾（EOF），-1 表示出错 |

**重要**：`read()` 不保证每次读满 `n` 字节！文件只剩 10 字节时，`read(fd, buf, 100)` 只会返回 10。循环读取直到返回 0 才是读完整个文件。

---

#### 📦 概念 3：状态机解析 — 本实验的核心技巧

任务要求找出文件中由特定分隔符包围的数字，类似 "xv6" 中的 "6" 不算数字（因为它紧挨 'v'）。这需要一个简单的「状态机」：

```
逐字符扫描文件内容：

状态 1：在分隔符之后（可以开始一个新数字）
  → 遇到数字 → 进入状态 2，开始累积数字
  → 遇到字母 → 进入状态 3（不在分隔符后，碰到数字也不算）
  → 遇到分隔符 → 保持状态 1

状态 2：正在读一个数字
  → 继续遇到数字 → 继续累积（num = num*10 + digit）
  → 遇到分隔符 → 数字结束！检查是不是 5 或 6 的倍数 → 回到状态 1
  → 遇到字母 → 这个数字被"污染"了（如 xv6 中的 6），丢弃 → 回到状态 3

状态 3：后面跟着非分隔字符（字母等）
  → 遇到分隔符 → 回到状态 1
  → 遇到其他 → 保持状态 3
```

**说白了就是**：只有前后都是分隔符（或文件开头/结尾）的数字才算"独立数字"。

---

#### 📦 概念 4：`strchr()` — 查找字符

```c
char *strchr(const char *s, char c);
```

在字符串 `s` 中查找字符 `c`，找到返回指向它的指针，没找到返回 `NULL`。

看一眼 `user/ulib.c` 中的实现：
```c
char*
strchr(const char *s, char c)
{
  for(; *s; s++)
    if(*s == c)
      return (char*)s;
  return 0;
}
```

---

### 🏗️ 动手写代码

> **需求**：`sixfive <文件名>` → 打开文件，逐字符解析，打印出所有被分隔符包围的、是 5 或 6 的倍数的数字。一行一个。

---

#### 步骤 1：编写 `user/sixfive.c`

创建 `user/sixfive.c`：

```c
#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

// 判断一个字符是不是分隔符
int is_separator(char c)
{
  // 分隔符列表：" -\r\t\n./,"
  if(c == ' ' || c == '-' || c == '\r' || c == '\t'
     || c == '\n' || c == '.' || c == '/' || c == ','
     || c == '"')
    return 1;
  return 0;
}

int
main(int argc, char *argv[])
{
  if(argc != 2){
    fprintf(2, "usage: sixfive <filename>\n");
    exit(1);
  }

  int fd;
  char buf[128];
  int n;

  fd = open(argv[1], 0);            // 只读打开
  if(fd < 0){
    fprintf(2, "sixfive: cannot open %s\n", argv[1]);
    exit(1);
  }

  while((n = read(fd, buf, sizeof(buf) - 1)) > 0){
    buf[n] = '\0';                   // 末尾加 null 方便用字符串函数

    int in_number = 0;               // 状态标记：是否正在读数字
    int num = 0;                     // 当前正在累积的数字

    for(int i = 0; i < n; i++){
      char c = buf[i];

      if(c >= '0' && c <= '9'){
        // 是数字字符
        if(in_number || (i == 0) || is_separator(buf[i-1])){
          // 在分隔符之后（或文件开头）开始一个新数字
          in_number = 1;
          num = c - '0';
          // 继续读后续的数字位
          while(i+1 < n && buf[i+1] >= '0' && buf[i+1] <= '9'){
            i++;
            num = num * 10 + (buf[i] - '0');
          }
          // 检查数字后面是不是分隔符（或文件末尾）
          if(i+1 >= n || is_separator(buf[i+1])){
            if(num % 5 == 0 || num % 6 == 0)
              printf("%d\n", num);
          }
          in_number = 0;
        }
        // 如果数字前面不是分隔符（如 xv6 中的 6），跳过，继续扫描
      } else if(is_separator(c)){
        in_number = 0;   // 遇到分隔符，重置状态
      } else {
        in_number = 0;   // 遇到其他字符（字母等），也不在数字状态
      }
    }
  }

  close(fd);
  exit(0);
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `fd = open(argv[1], 0)` | 以只读模式打开命令行指定的文件。`0` = `O_RDONLY` |
| `read(fd, buf, sizeof(buf)-1)` | 每次最多读 127 字节到 `buf`，留 1 字节给 `\0` |
| `buf[n] = '\0'` | 读完加 null 终止符，方便用字符串函数 |
| `in_number` | 状态标记：1 = 正在累积一个数字 |
| `num = c - '0'` | 字符 '5' → 整数 5。ASCII 码相减 |
| `num = num * 10 + (buf[i] - '0')` | 累积数字：读到 '3','5' → 0×10+3=3 → 3×10+5=35 |
| `buf[i-1]` 是分隔符检查 | 确保数字前面是分隔符（或文件开头 i==0） |
| `buf[i+1]` 是分隔符检查 | 确保数字后面是分隔符（或 buffer 末尾） |
| `num % 5 == 0 \|\| num % 6 == 0` | 是 5 或 6 的倍数就打印 |

**核心逻辑**：不是简单地找数字，而是找「被分隔符包围的数字序列」。通过检查数字前后的字符是否是分隔符（或边界）来判断。

---

#### 步骤 2：在 Makefile 中添加

在 `Makefile` 的 `UPROGS=\` 列表中添加：`$U/_sixfive\`

---

#### 步骤 3：编译运行

```bash
$ make qemu
```

在 xv6 shell 中测试：

```
$ sixfive sixfive.txt
5
100
18
6
$
```

---

#### 步骤 4：评分测试

```bash
$ ./grade-lab-util sixfive
```

---

### 📋 方法论总结

**文件处理类程序的通用模式**：

```
1. open 打开文件 → 检查 fd 是否为 -1
2. while(read > 0) 循环读取 → read 返回 0 表示读完
3. 处理 buffer 内容（逐字符/逐行）
4. close 关闭文件
5. exit(0) 正常退出
```

**状态机解析**：用一个变量（`in_number`）跟踪"当前在什么状态"，根据当前字符和状态决定动作。这个方法在后续实验（如 shell、grep 等）中也会用到。

---

## 3. memdump（easy）— 🔰 入门详解

> 这个练习不涉及系统调用，纯 C 语言——用指针遍历内存，按格式字符串的指令解释并打印数据。
> 核心就一句话：**指针 + 强制类型转换 = 把内存解释成任意类型**。

---

### 前置知识速成

---

#### 📦 概念 1：C 语言中不同类型的大小

在 64 位 RISC-V 上（和 xv6 一样）：

| 类型 | 大小 | 对应格式字符 |
|------|------|-------------|
| `char` | 1 字节 | `c` |
| `short` | 2 字节 | `h` |
| `int` | 4 字节 | `i` |
| `long/指针` | 8 字节 | `p`, `s` |

**为什么知道大小很重要？** 因为 `memdump` 每次打印后，`data` 指针要前进对应的字节数。用错大小，后面的数据全错位。

---

#### 📦 概念 2：指针强制转换 — 把一块内存"看成"某种类型

```c
char data[] = {0x64, 0x00, 0x00, 0x00, 0xe9, 0x07, 0x00, 0x00};
// 把这 8 个字节当成两个 int 来解释：

int *p = (int*)data;
printf("%d\n", p[0]);   // 输出 100（0x64 = 100）
printf("%d\n", p[1]);   // 输出 2025（0x07e9 = 2025）

// 把同样的 8 个字节当成一个 64 位整数：
uint64 *q = (uint64*)data;
printf("%p\n", *q);     // 输出整个 8 字节的十六进制值
```

这就是 `memdump` 的核心操作：同一块内存，用不同的指针类型去看，看到的值不同。

---

#### 📦 概念 3：`s` 格式 — 指针的指针

`s` 格式要求解引用：`data` 指向的是一个指针（8 字节），你需要先读出这个指针的值，再把它当成字符串来打印：

```
内存布局：     data → [ptr_byte0][ptr_byte1]...[ptr_byte7][其他数据...]
                        │
                        └── 这 8 个字节是一个地址 → 指向真正的字符串
```

---

### 🏗️ 动手写代码

> **需求**：实现 `memdump(char *fmt, char *data)`。遍历 `fmt` 中的每个字符，按对应的类型打印 `data` 指向的内容，每打印一个就推进 `data` 指针。

---

#### 步骤 1：编辑 `user/memdump.c`

文件已有 `main()` 框架和空的 `memdump()`。在文件末尾的 `memdump()` 函数体内填写实现：

```c
void
memdump(char *fmt, char *data)
{
  for(int i = 0; fmt[i] != '\0'; i++){
    char f = fmt[i];

    switch(f){
    case 'i':   // 32 位整数（4 字节）— 十进制输出
      {
        int val = *(int*)data;
        printf("%d\n", val);
        data += 4;
      }
      break;

    case 'p':   // 64 位整数（8 字节）— 十六进制输出
      {
        uint64 val = *(uint64*)data;
        printf("%p\n", val);    // %p 按十六进制打印
        data += 8;
      }
      break;

    case 'h':   // 16 位整数（2 字节）— 十进制输出
      {
        short val = *(short*)data;
        printf("%d\n", val);
        data += 2;
      }
      break;

    case 'c':   // 8 位字符（1 字节）— 打印 ASCII 字符
      {
        printf("%c\n", *data);
        data += 1;
      }
      break;

    case 's':   // 64 位指针（8 字节）— 解引用后打印字符串
      {
        // data 指向的是一个 char* 指针（8 字节）
        // 先读出指针的值，再打印指向的字符串
        char *str = *(char**)data;
        printf("%s\n", str);
        data += 8;
      }
      break;

    case 'S':   // 剩余数据 — 直接当字符串打印
      {
        printf("%s\n", data);
        data += strlen(data) + 1;  // +1 跳过 '\0'
      }
      break;

    default:
      // 未知格式字符 — 忽略或报错
      break;
    }
  }
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `for(int i = 0; fmt[i] != '\0'; i++)` | 遍历格式字符串中每一个字符 |
| `*(int*)data` | **核心技巧**：把 `data`（`char*`）强制转成 `int*`，再解引用。这样就按 4 字节整数来读内存 |
| `data += 4` | 指针前进 4 字节（`int` 的大小），下次从这个位置继续解析 |
| `*(char**)data` | `s` 格式最绕的一步：`data` 是 `char*`，先转成 `char**`（指向指针的指针），解引用得到一个 `char*`（真正的字符串地址） |
| `printf("%p\n", val)` | `%p` 自动按十六进制打印 64 位值 |
| `data += strlen(data) + 1` | `S` 格式读走剩余全部数据，`+1` 跳过末尾的 `\0` |

**`s` 格式的图解**：

```
data → [0x00][0x10][0x87][0x65]...[0x00]   ← 内存中的 8 字节指针值
        └──────────地址──────────┘

*(char**)data = 读这 8 字节 → 0x0000000087651000
                              ↓
                         这个地址处 → "hello\0"   ← 真正的字符串
```

---

#### 步骤 2：编译运行

```bash
$ make qemu
```

在 xv6 shell 中测试内置示例：

```
$ memdump
Example 1:
61810
2025
Example 2:
a string
Example 3:
another
Example 4:
BD0
1819438967
100
z
xyzzy
Example 5:
hello
w
o
r
l
d
$
```

测试标准输入管道：

```
$ echo deadc0de | memdump hhcccc
25956
25697
c
0
d
e
$ echo deadc0de | memdump p
64616564
$
```

**理解输出**：`deadc0de` 这 8 个 ASCII 字符在内存中是 `0x64, 0x65, 0x61, 0x64, 0x63, 0x30, 0x64, 0x65`：
- `hh`：两个 short = `0x6564`=25956, `0x6461`=？（小端序）
- `p`：一个 64 位 = `0x6461656465633064`（小端字节序反转显示）

---

#### 步骤 3：评分测试

```bash
$ ./grade-lab-util memdump
```

---

### 📋 方法论总结

**内存解析的通用模式**：

```
1. 用 char* 指针指向原始数据
2. 根据格式要求，强制转换成对应类型指针（int*/short*/...）
3. 解引用读取值 → 打印
4. 指针 += sizeof(类型) → 前进到下一个数据
```

这个练习帮你建立"内存就是一堆字节，类型只是解读方式"的思维模型——这是理解 C 语言底层和操作系统内存管理的基础。

---

## 4. find（moderate）— 🔰 入门详解

> 这个练习教你遍历文件系统目录树——是 shell、ls 等工具的核心技术。
> **参考 `user/ls.c` 是关键**——find 和 ls 的目录遍历代码几乎一样。

---

### 前置知识速成

---

#### 📦 概念 1：目录也是文件，但内容是"目录项"数组

在 xv6 中，目录是一种特殊类型的文件（`T_DIR`）。它的内容不是文本，而是一个个 `struct dirent` 结构体排在一起：

```c
// kernel/fs.h
struct dirent {
  ushort inum;           // inode 编号（0 = 空闲槽位）
  char name[DIRSIZ];     // 文件名（最多 14 字符）
};
```

读目录 = 用 `read()` 读取 `sizeof(struct dirent)` 的倍数。

看一眼 `user/ls.c` 中读目录的代码：
```c
while(read(fd, &de, sizeof(de)) == sizeof(de)){
  if(de.inum == 0)        // inum=0 表示这个目录项是空的（文件已删除）
    continue;
  // de.name 就是文件名！
}
```

---

#### 📦 概念 2：`fstat()` — 获取文件"是什么类型"

```c
int fstat(int fd, struct stat *st);
```

填充 `struct stat` 结构体，`st.type` 告诉你文件类型：

| st.type 值 | 含义 |
|-----------|------|
| `T_FILE` (2) | 普通文件 |
| `T_DIR` (1) | 目录 |
| `T_DEVICE` (3) | 设备文件 |

---

#### 📦 概念 3：`.` 和 `..` — 必须跳过

每个目录都有两个特殊条目：
- `.` — 当前目录（指向自己）
- `..` — 父目录

递归遍历时如果不跳过它们，会陷入无限循环：`.` 指向自己，你又会进去，又看到 `.`，又进去……

---

#### 📦 概念 4：`strcmp()` — C 语言比较字符串不能用 `==`

```c
// ❌ 错误！
if(de.name == "b")    // 这是在比较指针地址，不是字符串内容！

// ✅ 正确！
if(strcmp(de.name, "b") == 0)   // strcmp 返回 0 表示相等
```

---

### 🏗️ 动手写代码

> **需求**：`find <目录> <文件名>` → 递归搜索目录树，打印所有匹配文件的完整路径。

这个练习强烈建议对照 `user/ls.c` 来写，因为目录遍历部分基本是复制 ls 的代码然后修改。

---

#### 步骤 1：编写 `user/find.c`

```c
#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "kernel/fs.h"
#include "kernel/fcntl.h"

// 递归搜索函数
void
find(char *path, char *target)
{
  char buf[512], *p;
  int fd;
  struct dirent de;
  struct stat st;

  // 打开目录（或文件）
  if((fd = open(path, O_RDONLY)) < 0){
    fprintf(2, "find: cannot open %s\n", path);
    return;
  }

  if(fstat(fd, &st) < 0){
    fprintf(2, "find: cannot stat %s\n", path);
    close(fd);
    return;
  }

  switch(st.type){
  case T_FILE:
    // 是文件 → 检查文件名是否匹配
    // 从路径末尾提取文件名（最后一个 '/' 之后的部分）
    p = path + strlen(path);
    while(p > path && *(p-1) != '/')
      p--;
    if(strcmp(p, target) == 0)
      printf("%s\n", path);
    break;

  case T_DIR:
    // 是目录 → 遍历目录项，递归搜索子目录
    if(strlen(path) + 1 + DIRSIZ + 1 > sizeof buf){
      printf("find: path too long\n");
      break;
    }
    strcpy(buf, path);           // 构建子路径的缓冲区
    p = buf + strlen(buf);
    *p++ = '/';                  // path/子文件名

    while(read(fd, &de, sizeof(de)) == sizeof(de)){
      if(de.inum == 0)           // 跳过已删除的文件
        continue;

      // 跳过 . 和 ..（防止无限递归！）
      if(strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0)
        continue;

      // 把子文件名拼接到路径后
      memmove(p, de.name, DIRSIZ);
      p[DIRSIZ] = 0;            // 确保字符串终止

      // 递归进入子目录/文件
      find(buf, target);
    }
    break;
  }
  close(fd);
}

int
main(int argc, char *argv[])
{
  if(argc != 3){
    fprintf(2, "usage: find <path> <name>\n");
    exit(1);
  }

  find(argv[1], argv[2]);
  exit(0);
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `p = path + strlen(path)` | 找到路径字符串末尾 |
| `while(p > path && *(p-1) != '/') p--` | 从末尾往回到最后一个 `/` 之后，就是单纯的文件名 |
| `strcmp(p, target) == 0` | 比较提取出的文件名和目标是否一样 |
| `strcpy(buf, path); *p++ = '/'` | 构建 "目录/" 前缀 |
| `memmove(p, de.name, DIRSIZ)` | 把子文件/子目录名拼到 `/` 后面，形成完整路径 |
| `strcmp(de.name, ".") == 0` | **必须跳过 `.`**，否则 `find . b` 打开 `.` 又发现 `.`，无限递归 |
| `find(buf, target)` | 递归进入子目录（或检查子文件） |

**递归过程图解**：

```
find(".", "b")
  │
  ├─ "." 是目录 → 遍历目录项
  │   ├─ ".." → 跳过
  │   ├─ "a"  → T_DIR → 递归 find("./a", "b")
  │   │              ├─ "./a" 是目录 → 遍历
  │   │              ├─ ".." → 跳过
  │   │              ├─ "b"  → T_FILE → 匹配! 打印 ./a/b
  │   │              └─ "aa" → T_DIR → 递归 find("./a/aa", "b")
  │   │                      └─ 发现./a/aa/b → 匹配! 打印 ./a/aa/b
  │   └─ "b"  → T_FILE → 匹配! 打印 ./b
  └─ 结束
```

---

#### 步骤 2：在 Makefile 中添加

在 `Makefile` 的 `UPROGS=` 列表中添加：`$U/_find\`

---

#### 步骤 3：编译运行

```bash
$ make qemu
```

在 xv6 shell 中手动创建测试文件并测试：

```
$ echo > b
$ mkdir a
$ echo > a/b
$ mkdir a/aa
$ echo > a/aa/b
$ find . b
./b
./a/b
./a/aa/b
$
```

---

#### 步骤 4：评分测试

```bash
$ ./grade-lab-util find
```

---

### 📋 方法论总结

**文件系统遍历的通用模式**：

```
1. open(path) → fstat(fd, &st)
2. switch(st.type):
     T_FILE → 直接处理
     T_DIR  → while(read(fd, &de, sizeof(de))) 遍历目录项
              → 跳过 "." 和 ".."
              → 跳过 de.inum == 0
              → 拼接 path + "/" + de.name → 递归
3. close(fd)
```

把这个模式记住，之后的 shell、符号链接等实验都会用到。

---

## 5. exec — find 的 -exec 功能（moderate）— 🔰 入门详解

> 这个练习让你掌握 Unix 最核心的三个系统调用：`fork()` + `exec()` + `wait()`。
> 它们是 shell 和其他所有能"运行另一个程序"的工具的基础。

---

### 前置知识速成

---

#### 📦 概念 1：`fork()` — 克隆自己

```c
int fork(void);
```

`fork()` 创建当前进程的副本。调用一次，返回两次：
- 在**父进程**中返回子进程的 PID（> 0）
- 在**子进程**中返回 0

```c
int pid = fork();
if(pid == 0){
  // 我是子进程！
} else if(pid > 0){
  // 我是父进程，pid = 子进程的 ID
} else {
  // fork 失败了
}
```

---

#### 📦 概念 2：`exec()` — 变身成另一个程序

```c
int exec(char *file, char *argv[]);
```

`exec()` 用新程序替换当前进程的地址空间。**成功后不返回**（因为旧代码已经被替换了），失败返回 -1。

```c
char *argv[] = {"echo", "hello", "world", 0};
exec("echo", argv);
// 如果执行到这里，说明 exec 失败了
fprintf(2, "exec failed\n");
exit(1);
```

---

#### 📦 概念 3：`fork + exec + wait` 三件套 — shell 的核心

这是 Unix 中运行一个程序的完整流程：

```
1. fork() → 创建子进程
2. 在子进程中 exec() → 执行目标程序
3. 在父进程中 wait(&status) → 等待子进程结束
```

看一眼 `user/sh.c` 中的做法（不需要完全理解）：
```c
// 简化版 shell 执行命令的代码
if(fork() == 0){
  exec("echo", argv);   // 子进程：执行命令
  exit(1);              // 只有 exec 失败才会到这里
}
wait(0);                // 父进程：等待子进程结束
```

---

#### 📦 概念 4：`wait()` — 等孩子结束

```c
int wait(int *status);
```

父进程调用 `wait()` 会阻塞，直到一个子进程结束。返回结束的子进程的 PID。`status` 可以传 `0`（不关心中止状态）。

**为什么需要 wait？** 如果父进程不 `wait`，子进程结束后会变成僵尸进程（zombie），占着进程表的槽位。

---

### 🏗️ 动手写代码

> **需求**：在 find.c 的基础上，支持 `find <path> <name> -exec <cmd> [args...]`。
> 不在打印匹配的文件名，而是对每个匹配文件执行 `cmd [args...] <文件名>`。

---

#### 步骤 1：修改 `main()` — 解析 `-exec` 参数

在之前的 `find.c` 基础上修改 `main()`：

```c
int
main(int argc, char *argv[])
{
  // 至少需要 3 个参数：find <path> <name>
  if(argc < 3){
    fprintf(2, "usage: find <path> <name> [-exec cmd args...]\n");
    exit(1);
  }

  if(argc >= 4 && strcmp(argv[3], "-exec") == 0){
    // 模式 2：find ... -exec cmd args...
    // argv[4] = cmd, argv[5...] = 额外参数，匹配的文件名会加到最后
    // 检查 argc 是否有足够的参数
    if(argc < 5){
      fprintf(2, "find: -exec requires a command\n");
      exit(1);
    }
    find_exec(argv[1], argv[2], argv[4], &argv[4]);
  } else {
    // 模式 1：不带 -exec（原来的 find 逻辑）
    find(argv[1], argv[2]);
  }
  exit(0);
}
```

---

#### 步骤 2：实现 `find_exec()` 函数

```c
// 找到匹配文件后执行命令
void
find_exec(char *path, char *target, char *cmd, char *cmd_args[])
{
  char buf[512], *p;
  int fd;
  struct dirent de;
  struct stat st;

  if((fd = open(path, O_RDONLY)) < 0){
    fprintf(2, "find: cannot open %s\n", path);
    return;
  }

  if(fstat(fd, &st) < 0){
    fprintf(2, "find: cannot stat %s\n", path);
    close(fd);
    return;
  }

  switch(st.type){
  case T_FILE:
    p = path + strlen(path);
    while(p > path && *(p-1) != '/') p--;
    if(strcmp(p, target) == 0){
      // ★ 和 find 不同的地方：不是打印，而是 fork+exec
      if(fork() == 0){
        // 子进程：构建参数并执行命令

        // 计算有多少个参数
        int nargs = 0;
        while(cmd_args[nargs] != 0)
          nargs++;

        // 构建新的 argv 数组
        char *argv[MAXARG];
        for(int i = 0; i < nargs; i++)
          argv[i] = cmd_args[i];
        argv[nargs] = path;     // ★ 文件名作为最后一个参数
        argv[nargs + 1] = 0;    // NULL 终止

        exec(cmd, argv);
        fprintf(2, "find: exec %s failed\n", cmd);
        exit(1);
      }
      wait(0);   // 父进程等待子进程完成
    }
    break;

  case T_DIR:
    if(strlen(path) + 1 + DIRSIZ + 1 > sizeof buf){
      printf("find: path too long\n");
      break;
    }
    strcpy(buf, path);
    p = buf + strlen(buf);
    *p++ = '/';

    while(read(fd, &de, sizeof(de)) == sizeof(de)){
      if(de.inum == 0) continue;
      if(strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0)
        continue;
      memmove(p, de.name, DIRSIZ);
      p[DIRSIZ] = 0;
      find_exec(buf, target, cmd, cmd_args);
    }
    break;
  }
  close(fd);
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `if(fork() == 0)` | 创建子进程。子进程执行 `exec`，父进程执行 `wait` |
| `cmd_args` | 从 `argv[4]` 开始的参数数组，最后一个非 NULL 元素是最后一个参数 |
| `argv[nargs] = path` | **关键！** 匹配到的文件路径作为命令的最后一个参数 |
| `argv[nargs+1] = 0` | `exec` 的 argv 数组必须以 NULL 结尾 |
| `exec(cmd, argv)` | 执行命令。成功后不返回，失败才执行下一行 |
| `wait(0)` | 父进程等待子进程结束，避免僵尸进程 |

**一个具体的执行流程**：

```
输入：find . b -exec grep hello

解析后的参数：
  cmd_args = {"grep", "hello", NULL}
  cmd = "grep"

找到匹配文件 ./a/b 时：
  fork() → 子进程
    → argv = {"grep", "hello", "./a/b", NULL}
    → exec("grep", argv)
    → 等价于运行 "grep hello ./a/b"

父进程：
  → wait(0)  ← 等子进程的 grep 执行完毕
  → 继续搜索下一个匹配文件
```

---

#### 步骤 3：编译运行

```bash
$ make qemu
```

在 xv6 shell 中测试：

```
$ find . wc -exec echo hi
hi ./wc
$
```

测试更复杂的场景：

```
$ echo > b
$ mkdir a
$ echo hello > a/b
$ mkdir c
$ echo hello > c/b
$ echo hello > b
$ find . b -exec grep hello
hello           ← 来自 ./b
hello           ← 来自 ./a/b
hello           ← 来自 ./c/b
$
```

---

#### 步骤 4：评分测试

```bash
$ ./grade-lab-util exec
```

---

### 📋 方法论总结

**fork+exec+wait 三件套的使用公式**：

```
1. fork() 创建子进程
2. 在子进程中：
   a. 构建 argv 数组（最后一个元素是 NULL）
   b. exec(程序名, argv)
   c. 只有 exec 失败才继续（打印错误 + exit(1)）
3. 在父进程中：
   wait(0) 等待子进程结束（可选但推荐）

记忆口诀：fork 分身，exec 变身，wait 善后
```

**`-exec` 模式的通用套路**：

```
1. 在 main 中解析参数，识别 "-exec"
2. 找到匹配文件时创建子进程（fork）
3. 子进程构建 argv = [cmd, args..., 匹配文件路径, NULL]
4. 子进程 exec 执行命令
5. 父进程 wait 等待
```

---

## 可选挑战题

以下为可选题目，不纳入评分：

1. **uptime**（easy）：使用 `uptime` 系统调用，编写一个打印系统运行时间的程序。

2. **正则表达式支持**（easy）：为 `find` 的名字匹配添加正则表达式支持。可参考 `grep.c` 中的正则表达式基础实现。

3. **Shell 改进**：改进 xv6 shell（`user/sh.c`）：
   - 从文件读取命令时不打印 `$` 提示符（moderate）
   - 支持 `wait` 命令（easy）
   - 支持 Tab 补全（easy）
   - 支持命令历史记录（moderate）

---

## 提交

1. 创建 `time.txt`，写入完成实验花费的小时数：
   ```bash
   $ echo 10 > time.txt
   $ git add time.txt
   $ git commit -m "time spent"
   ```

2. 运行全部测试确保通过：
   ```bash
   $ make grade
   ```

3. 生成提交文件：
   ```bash
   $ make zipball
   ```
   将生成的 `lab.zip` 上传到 Gradescope。

---

## 附录：关键数据结构

### struct dirent（目录项）
```c
// kernel/fs.h
struct dirent {
  ushort inum;           // inode 编号
  char name[DIRSIZ];     // 文件名
};
```

### struct stat（文件信息）
```c
// kernel/stat.h
struct stat {
  int dev;      // 设备号
  uint ino;     // inode 编号
  short type;   // 文件类型：T_DIR（目录）、T_FILE（普通文件）、T_DEVICE（设备）
  short nlink;  // 硬链接数
  uint64 size;  // 文件大小（字节）
};
```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: Xv6 and Unix utilities*
