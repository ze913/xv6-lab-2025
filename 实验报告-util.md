# Lab: Xv6 and Unix utilities — 实验报告

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/util.html
> **学生**: 赵恩泽
> **完成时间**: 2026/7/14

---

## 实验概述

本实验包含 5 个需要实现的用户程序（sleep、sixfive、memdump、find、exec），以及 1 个环境搭建练习和 3 个可选挑战题。

| 序号 | 程序                 | 难度     | 状态 |
| ---- | -------------------- | -------- | ---- |
| 0    | Boot xv6             | easy     | ✅    |
| 1    | `sleep`              | easy     | ✅    |
| 2    | `sixfive`            | moderate | ✅    |
| 3    | `memdump`            | easy     | ✅    |
| 4    | `find`               | moderate | ✅    |
| 5    | `exec`（find -exec） | moderate | ✅    |

---

## 0. Boot xv6（easy）— 环境搭建

### 1）实验目的

- 搭建 xv6 开发环境（RISC-V 工具链 + QEMU）
- 学习如何编译和运行 xv6
- 熟悉 Git 版本控制的基本使用
- 了解 xv6 的目录结构和构建流程

### 2）实验步骤

#### 这第一个实验主要的难点就在于环境搭建。

- 首先去微软商店下载安装WSL和Ubantu，配置好linux系统，并且设置好ssh连接

- 然后用Lab Tool里面给的命令安装好RISC-V需要的QEMU 7.2+、GDB 8.3+、GCC 和 Binutils工具集。

- 然后从相应git网址拉下来实验所要求的代码，并建立自己的分支

- 阅读一下代码后尝试用make clean 和 make qemu命令跑通，学习如何编译和运行xv6

  ![image-20260714173748993](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260714173748993.png)

### 3）实验中遇到的问题和解决办法

​       这个搭建环境的步骤虽然有些麻烦但是按照给的过程一步一步走下去其实并不难，但是我在使用make qemu命令尝试跑通时却出现了问题，会卡在这一步：

```c
    qemu-system-riscv64 -machine virt -bios none -kernel kernel/kernel -m 128M -smp 3 -nographic -drive file=fs.img,if=none,format=raw,id=x0 -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0
```

​        我在网上查阅了一些资料，又问了问ai，最后发现问题在于我下载的这一版Ubantu版本太新了，而实验利用到的命令有些现在的版本已经不支持了，因此才会卡在这里。可以换老一些的Ubantu，或者修改代码中的一些配置文件来解决。

### 4）实验心得

（待完成实验后填写）



## 1. sleep(easy）

### 1）实验目的

- 编写第一个 xv6 用户程序，熟悉命令行参数传递方式
- 掌握 `pause()` 系统调用的使用
- 了解 `atoi()` 字符串转整数的用法
- 学会在 Makefile 的 `UPROGS` 中添加新程序

### 2）实验步骤

（参照说明指导中的教程完成，记录你的操作过程）

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260714173716028.png" alt="image-20260714173716028"  />

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260714173645422.png" alt="image-20260714173645422"  />

![image-20260714173451377](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260714173451377.png)

### 3）实验中遇到的问题和解决办法

我在本实验主要遇到了以下问题：

- 首先就是开头要`#include`的文件，我一开始并不知道要引入哪些文件，后来看了看user目录下的其他源码，发现都引入了这三个文件，就去看了看这三个文件是什么。后来得知这三个文件的内容：

  ```c
  #include "kernel/stat.h"    // 文件状态结构体 struct stat
  #include "user/user.h"      // 系统调用声明 + 实用函数声明
  #include "kernel/types.h"   // 基本类型定义（uint, ushort 等）

- 看了看user里面的其他源码后，我发现里面的main函数带有如下两个参数。这和我以前写的main函数不一样，查阅资料后得知argc代表命令行参数个数，argv是命令行字符串指针数组，比如本题的sleep就是一个命令行参数，知道这一点对于解本题很重要因为要求sleep后面必须要有参数。

  ​                                   ```int main(int argc, char* argv[])```

### 4）实验心得

（填写你从中学到了什么）

---

## 2. sixfive（moderate）

### 1）实验目的

- 学习使用 `open()` 和 `read()` 系统调用进行文件读取
- 掌握 C 语言字符串处理和字符分类
- 理解状态机方式逐字符解析输入
- 练习使用 `strchr()` 进行分隔符匹配

### 2）实验步骤

（填写你的操作过程）

![image-20260714193400934](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260714193400934.png)

### 3）实验中遇到的问题和解决办法

我在本实验中主要遇到了两个问题：

- 第一个问题是我一开始没有注意到可以输入多个文件，就只考虑了输入一个文件，导致测试的时候后面的文件要求输出的结果全都miss了，后来注意到就用循环读取文件解决了。
- 第二个问题是我对`*int read(int, void*, int);`函数的使用不够熟练，一开始没弄清楚第一个和最后一个参数指的是什么，后来看了看read函数的源码，得知第一个参数是文件描述符，第三个是读取的最大字节数。

### 4）实验心得

（填写你从中学到了什么）

---

## 3. memdump（easy）

### 1）实验目的

- 深入理解 C 语言指针和内存布局
- 掌握不同数据类型在内存中的表示方式（整数、指针、字符串）
- 练习指针运算和类型转换
- 理解结构体在内存中的排列

### 2）实验步骤

（填写你的操作过程）

| 格式       | 宽度 | 进制             |
| ---------- | ---- | ---------------- |
| %d         | 32位 | 十进制           |
| %ld / %lld | 64位 | 十进制           |
| %u         | 32位 | 无符号十进制     |
| %lu / %llu | 64位 | 无符号十进制     |
| %x         | 32位 | 十六进制         |
| %lx        | 64位 | 十六进制         |
| %p         | 64位 | 十六进制（带0x） |
| %c         | 8位  | 字符             |
| %s         | 略   | 字符串           |

![image-20260714223140339](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260714223140339.png)

### 3）实验中遇到的问题和解决办法

（填写遇到的问题以及你是如何解决的）

我在本实验中主要遇到了两个问题：

- 第一个问题是对于`h：将数据的接下来 2 个字节打印为 16 位十进制整数`的处理，由上图可以知道，xv6的printf是一个简化版的，不支持16位整型的格式化输出，于是我就考虑先强转成32位整型再输出，由于是扩大位数，所以不影响结果。
- 第二个问题是对于`s：接下来的 8 个字节数据包含指向 C 字符串的 64 位指针；打印该字符串`的处理。由于data存储的是指向字符串的指针，而在传参数的时候强转成char*了，因此要输出是应该先强转成char**，再用%s的格式化输出，我一开始没有考虑强转成二级指针直接输出了，结果就报错了。

### 4）实验心得

（填写你从中学到了什么）

---

## 4. find（moderate）

### 1）实验目的

- 理解文件系统的目录结构和 inode 概念
- 掌握 `open()`、`fstat()`、`read()` 进行目录遍历
- 学习递归算法在文件系统中的实际应用
- 理解 `struct dirent` 和 `struct stat` 数据结构
- 学会使用 `strcmp()` 比较字符串

### 2）实验步骤

（填写你的操作过程）

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715131328345.png" alt="image-20260715131328345" style="zoom:50%;" />

### 3）实验中遇到的问题和解决办法

（填写遇到的问题以及你是如何解决的）

### 4）实验心得

（填写你从中学到了什么）

---

## 5. exec — find 的 -exec 功能（moderate）

### 1）实验目的

- 掌握 `fork()`、`exec()`、`wait()` 进程管理三件套的使用
- 理解父子进程的并发执行和同步等待
- 学习命令行参数 `argv` 数组的构造方法
- 了解 `MAXARG` 参数限制

### 2）实验步骤

（填写你的操作过程）

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715175534295.png" alt="image-20260715175534295" style="zoom:50%;" />

### 3）实验中遇到的问题和解决办法

这个实验我认为在代码实现上不难，但是难在理解其中的含义。

- 要实现这个功能，首先要了解以下三个系统函数的作用和用法：

```c
int fork(void);                 //创建子进程，子进程返回0，父进程返回子进程PID
int exec(const char*, char**);  //执行新程序：exec(path, argv) → 替换当前进程的代码，成功不返回
int wait(int*);                 //等待任意子进程结束，*status接收子进程exit值，返回子进程PID
```

​       而本实验需要首先执行find找到相应的文件，然后再根据输入的命令执行相应的操作，这就需要在find这个父进程找到文件后，使用fork函数创建子进程，然后使用exec函数执行要求的程序，父进程wait等待子进程完成后继续执行。要理解清楚这一个流程就是难点。我一开始完全摸不到头脑，然后去搜索了fork、exec函数的解释还有子进程创建执行过程的解释视频，最后理解了。

- **在做的同时我还有一个疑问，就是问什么父进程要创立一个子进程来执行，而不是直接执行或者说写成一个函数，使用函数调用的方式来执行。**
- 查阅资料后我知道了：不能直接用普通函数调用执行外部命令、必须先 fork 创建子进程再调用 exec 的核心原因主要有下面四点：
  - 第一，exec 系统调用会彻底清空并覆盖当前进程全部地址空间，若直接在主线程函数内执行 exec，当前 find 程序的遍历逻辑会直接消失，无法继续处理后续匹配文件，fork 分出独立子进程后仅子进程会被新程序替换，父进程原有代码完整保留；
  - 第二，普通函数调用共享同一份内存、文件描述符、工作目录等全部资源，子命令修改数据、重定向输出或是程序崩溃都会直接污染、终止整个 find 程序，而 fork 生成的子进程拥有独立隔离的运行资源，子进程的任何操作、崩溃都不会影响父进程；
  - 第三，函数调用与主程序生死绑定，只能同步阻塞运行且没有独立执行返回状态，fork 搭配 wait 能让子进程拥有独立生命周期与专属退出码，父进程可单独获取命令执行结果，也能选择同步等待或后台并发运行；
  - 第四，操作系统以进程为 CPU 调度、资源管理的最小单元，每个进程拥有独立 PID 与内核 PCB，exec 的设计初衷是完整加载外部独立二进制可执行程序，仅能作用于完整进程，内部自定义函数只是同程序的代码片段，无法通过 exec 加载运行。

### 4）实验心得

（填写你从中学到了什么）

---

## 实验总结

（对整个实验的整体回顾和收获）

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260715181722526.png" alt="image-20260715181722526" style="zoom:50%;" />

---

*实验报告基于 MIT 6.1810 Fall 2025 Lab: Xv6 and Unix utilities*
