# Lab: File System — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/fs.html
> **实验目的**: 深入理解文件系统的内部结构，扩展 xv6 的 inode 支持大文件（二级间接块），以及实现符号链接（软链接）。

---

## 实验概述

本实验包含 **2 个任务**：

| 序号 | 任务 | 难度 | 涉及的知识点 |
|------|------|------|-------------|
| 1 | Large Files（大文件支持） | moderate | 混合索引、二级间接块、bmap/itrunc |
| 2 | Symbolic Links（符号链接） | moderate | inode 创建、readi/writei、路径跟随、循环检测 |

---

## 实验准备

```bash
$ git checkout fs
$ make clean && make qemu   # ← 注意！改了 inode 结构需要 make clean
$ ./grade-lab-fs bigfile
$ ./grade-lab-fs symlinktest
$ make grade
```

---

## 前置知识速成（两个练习通用）

---

#### 📦 概念 1：xv6 的 inode 怎么存文件数据？

xv6 使用**混合索引**。一个 inode 有一个固定大小的 `addrs[]` 数组存放块号：

```
原始 xv6（最多 268 个数据块 ≈ 268 KB）：
addrs[0]    → 直接指向数据块 0
addrs[1]    → 直接指向数据块 1
...
addrs[11]   → 直接指向数据块 11
addrs[12]   → 间接块 → [256 个数据块指针]   （1 个 512B 块存 256 个 uint）

总计：12 + 256 = 268 个数据块
每个数据块 = BSIZE = 1024 字节（xv6 中是 1KB，不是 4KB！）
```

看一眼 `kernel/fs.h` 中的原始定义：

```c
#define NDIRECT 12
#define NINDIRECT (BSIZE / sizeof(uint))   // 1024/4 = 256
#define MAXFILE (NDIRECT + NINDIRECT)       // 12 + 256 = 268

// 磁盘上 inode 结构
struct dinode {
  short type;
  short major;
  short minor;
  short nlink;
  uint size;
  uint addrs[NDIRECT + 1];    // 12 直接 + 1 间接
};
```

**问题**：268 KB 太小了！我们需要支持更大的文件。

---

#### 📦 概念 2：二级间接块 — 指针套指针

```
本实验改造后（最多 65803 个数据块 ≈ 65 MB）：

addrs[0]    → 直接数据块       （11 个直接块）
...
addrs[10]   → 直接数据块
addrs[11]   → 一级间接块       （256 个数据块指针）
addrs[12]   → 二级间接块
                   ↓
              [256 个一级间接块指针]
                   ↓
              每个 → [256 个数据块指针]
              
总计：11 + 256 + 256×256 = 11 + 256 + 65536 = 65803 个数据块 ≈ 65 MB
```

**一张图理解三者的区别**：

```
直接块：        addrs[i] ─────────────→ [数据]
一级间接块：    addrs[i] → [ptr0, ptr1, ..., ptr255] → [数据]
二级间接块：    addrs[i] → [间接块0, ..., 间接块255]
                             │              │
                             ↓              ↓
                          [256 ptr]     [256 ptr]
                             ↓              ↓
                          [数据]         [数据]
```

---

#### 📦 概念 3：`bmap()` 和 `itrunc()` — inode 的核心操作

| 函数 | 文件 | 作用 |
|------|------|------|
| `bmap(ip, bn)` | `kernel/fs.c` | 把**逻辑块号**（文件内的第 bn 个块）翻译成**磁盘块号**。如果需要就分配新块 |
| `itrunc(ip)` | `kernel/fs.c` | 释放 inode 的所有数据块，把文件截断为 0 字节 |

**我们就是要在这两个函数中加入二级间接块的处理逻辑。**

---

## 1. Large Files（moderate）— 🔰 入门详解

> 给 inode 加一个二级间接块指针，把最大文件从 268KB 提升到 65MB。

---

### 🏗️ 动手写代码

> **需求**：修改 `addrs[]` 数组，减少 1 个直接块，增加 1 个二级间接块。然后修改 `bmap()` 和 `itrunc()` 来处理新结构。

---

#### 步骤 1：修改常量定义

编辑 `kernel/fs.h`：

```c
#define NDIRECT 11          // 原来 12 → 改为 11（腾一个位置）
#define NINDIRECT (BSIZE / sizeof(uint))   // 1024 / 4 = 256
#define NNINDIRECT (NINDIRECT * NINDIRECT)  // 256 × 256 = 65536
#define MAXFILE (NDIRECT + NINDIRECT + NNINDIRECT)  // 11+256+65536 = 65803

// struct dinode 中：
uint addrs[NDIRECT + 2];    // 11 直接 + 1 间接 + 1 双重间接
```

编辑 `kernel/file.h`，`struct inode` 中同样改成：

```c
uint addrs[NDIRECT + 2];    // 必须和 dinode 一致！
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `NDIRECT 11` | 减少 1 个直接块指针（少 1KB 直接寻址） |
| `NNINDIRECT 65536` | 二级间接块能指向的块数 |
| `MAXFILE 65803` | 文件最大块数 |
| `addrs[NDIRECT + 2]` | 原来 `+1`（一个间接），现在 `+2`（一个间接 + 一个双重间接） |

> ⚠️ **改了 inode 结构必须 `make clean`！** 旧的 `fs.img` 中的 inode 布局和新代码不兼容。

---

#### 步骤 2：修改 `bmap()` — 添加二级间接块遍历

编辑 `kernel/fs.c`，在原 `bmap()` 的间接块逻辑后面添加：

```c
static uint
bmap(struct inode *ip, uint bn)
{
  uint addr, *a;
  struct buf *bp;

  // === 直接块（保持不变）===
  if(bn < NDIRECT){
    if((addr = ip->addrs[bn]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0) return 0;
      ip->addrs[bn] = addr;
    }
    return addr;
  }
  bn -= NDIRECT;

  // === 一级间接块（保持不变）===
  if(bn < NINDIRECT){
    if((addr = ip->addrs[NDIRECT]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0) return 0;
      ip->addrs[NDIRECT] = addr;
    }
    bp = bread(ip->dev, addr);
    a = (uint*)bp->data;
    if((addr = a[bn]) == 0){
      addr = balloc(ip->dev);
      if(addr){
        a[bn] = addr;
        log_write(bp);      // 修改了间接块内容，记日志
      }
    }
    brelse(bp);
    return addr;
  }
  bn -= NINDIRECT;

  // === 二级间接块（新增！）===
  if(bn < NNINDIRECT){
    uint d_idx = bn / NINDIRECT;    // 第一层：哪个间接块
    uint i_idx = bn % NINDIRECT;    // 第二层：间接块中的哪个数据块

    // 1. 确保二级间接块存在
    if((addr = ip->addrs[NDIRECT + 1]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0) return 0;
      ip->addrs[NDIRECT + 1] = addr;
    }

    // 2. 读取二级间接块
    bp = bread(ip->dev, addr);
    a = (uint*)bp->data;

    // 3. 确保第一层间接块存在
    if((addr = a[d_idx]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0){ brelse(bp); return 0; }
      a[d_idx] = addr;
      log_write(bp);       // 修改了二级间接块内容
    }
    brelse(bp);

    // 4. 读取第一层间接块
    bp = bread(ip->dev, addr);
    a = (uint*)bp->data;

    // 5. 确保数据块存在
    if((addr = a[i_idx]) == 0){
      addr = balloc(ip->dev);
      if(addr){
        a[i_idx] = addr;
        log_write(bp);   // 修改了间接块内容
      }
    }
    brelse(bp);
    return addr;
  }

  panic("bmap: out of range");
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `bn -= NINDIRECT` | 减去跳过直接块和一级间接块的基数 |
| `d_idx = bn / 256` | 在二级间接块 256 个条目中的索引（第一层） |
| `i_idx = bn % 256` | 在最终间接块 256 个条目中的索引（第二层） |
| `ip->addrs[NDIRECT+1]` | 二级间接块指针在 addrs 数组中的位置 |
| `log_write(bp)` | **重要！** 修改了块内容后要记日志，不然崩溃后文件系统不一致 |

**两层遍历**：
```
addrs[12] (二级间接块)
  → [0]=间接块A, [1]=间接块B, ..., [255]
        ↓                    ↓
    间接块A              间接块B
    → [0]=数据,          → [0]=数据,
      [1]=数据,            [1]=数据,
      ...                  ...
```

---

#### 步骤 3：修改 `itrunc()` — 释放二级间接块

编辑 `kernel/fs.c`，在原 `itrunc()` 的间接块释放后面添加：

```c
void
itrunc(struct inode *ip)
{
  int i, j;
  struct buf *bp;
  uint *a;

  // === 释放直接块（不变）===
  for(i = 0; i < NDIRECT; i++){
    if(ip->addrs[i]){
      bfree(ip->dev, ip->addrs[i]);
      ip->addrs[i] = 0;
    }
  }

  // === 释放一级间接块（不变）===
  if(ip->addrs[NDIRECT]){
    bp = bread(ip->dev, ip->addrs[NDIRECT]);
    a = (uint*)bp->data;
    for(i = 0; i < NINDIRECT; i++){
      if(a[i])
        bfree(ip->dev, a[i]);    // 释放数据块
    }
    brelse(bp);
    bfree(ip->dev, ip->addrs[NDIRECT]);  // 释放间接块本身
    ip->addrs[NDIRECT] = 0;
  }

  // === 释放二级间接块（新增！）===
  if(ip->addrs[NDIRECT + 1]){
    bp = bread(ip->dev, ip->addrs[NDIRECT + 1]);
    a = (uint*)bp->data;

    for(i = 0; i < NINDIRECT; i++){
      if(a[i]){
        // 释放每个间接块内的数据块
        struct buf *bp2 = bread(ip->dev, a[i]);
        uint *b = (uint*)bp2->data;
        for(j = 0; j < NINDIRECT; j++){
          if(b[j])
            bfree(ip->dev, b[j]);     // 释放数据块
        }
        brelse(bp2);
        bfree(ip->dev, a[i]);          // 释放一级间接块本身
      }
    }

    brelse(bp);
    bfree(ip->dev, ip->addrs[NDIRECT + 1]);  // 释放二级间接块本身
    ip->addrs[NDIRECT + 1] = 0;
  }

  ip->size = 0;
  iupdate(ip);
}
```

**逐行解释释放顺序**：

```
释放顺序（从内到外！）：
1. 先释放数据块（最内层）
2. 再释放一级间接块
3. 最后释放二级间接块本身
→ 反过来会丢失对数据块的引用（内存泄漏）
```

---

#### 步骤 4：编译运行

```bash
$ make clean && make qemu   # ← 必须 make clean
```

在 xv6 shell 中：

```
$ bigfile
...
wrote 65803 blocks
bigfile done; ok
```

每个 `.` 是一个写入的块。写满 65803 个块后成功结束。

---

#### 步骤 5：评分测试

```bash
$ ./grade-lab-fs bigfile
```

| 测试 | 说明 |
|------|------|
| bigfile | 写入 65803 个块，验证二级间接块正确工作 |

---

## 2. Symbolic Links（moderate）— 🔰 入门详解

> 实现 `symlink(target, linkpath)`，创建一个"快捷方式"文件。打开这个文件时，内核跟着路径找到真正的目标文件。

---

### 前置知识速成

---

#### 📦 概念：符号链接 vs 硬链接

| | 硬链接（link） | 符号链接（symlink） |
|------|------|------|
| 本质 | 同一个 inode 的别名 | 指向路径的独立文件 |
| 能否跨设备 | ❌ | ✅ |
| 删了目标后 | 还能用（inode 还在） | 变成"死链接" |
| 实现方式 | dir entry 指向同一 inode | 新 inode type=T_SYMLINK，内容=目标路径 |

---

### 🏗️ 动手写代码

> **需求**：实现 `symlink(target, path)`，创建软链接；修改 `open()` 跟随链接打开目标文件。

---

#### 步骤 1：添加新类型和标志

编辑 `kernel/stat.h`：

```c
#define T_DIR     1
#define T_FILE    2
#define T_DEVICE  3
#define T_SYMLINK 4   // ← 添加符号链接文件类型
```

编辑 `kernel/fcntl.h`：

```c
#define O_RDONLY   0x000
#define O_WRONLY   0x001
#define O_RDWR     0x002
#define O_CREATE   0x200
#define O_TRUNC    0x400
#define O_NOFOLLOW 0x800   // ← 添加：打开时不跟随符号链接
```

---

#### 步骤 2：注册系统调用

5 个文件的常规修改：

| # | 文件 | 修改 |
|---|------|------|
| 1 | `user/user.h` | `int symlink(char *target, char *path);` |
| 2 | `user/usys.pl` | `entry("symlink");` |
| 3 | `kernel/syscall.h` | `#define SYS_symlink 22` |
| 4 | `kernel/syscall.c` | `syscalls[]` 和 `extern` 声明 |
| 5 | `kernel/sysfile.c` | 实现 `sys_symlink()`（下一步） |

---

#### 步骤 3：实现 `sys_symlink()` — 创建符号链接

编辑 `kernel/sysfile.c`：

```c
uint64
sys_symlink(void)
{
  char target[MAXPATH], path[MAXPATH];
  struct inode *ip;

  // 获取两个参数：target（目标路径）和 path（链接文件路径）
  if(argstr(0, target, MAXPATH) < 0 || argstr(1, path, MAXPATH) < 0)
    return -1;

  begin_op();

  // 创建一个 T_SYMLINK 类型的文件
  ip = create(path, T_SYMLINK, 0, 0);
  if(ip == 0){
    end_op();
    return -1;
  }

  // 把目标路径写入符号链接文件的内容中
  // writei(inode, user_src/dst, src_addr, offset, nbytes)
  if(writei(ip, 0, (uint64)target, 0, strlen(target)) != strlen(target)){
    iunlockput(ip);   // 出错释放
    end_op();
    return -1;
  }

  iunlockput(ip);
  end_op();
  return 0;
}
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `argstr(0, target, MAXPATH)` | 取第 0 个字符串参数——目标路径（可跨设备） |
| `argstr(1, path, MAXPATH)` | 取第 1 个字符串参数——软链接文件的路径 |
| `create(path, T_SYMLINK, 0, 0)` | 创建一个类型为 T_SYMLINK 的新文件（只分配 inode） |
| `writei(ip, 0, ..., 0, strlen(target))` | 将目标路径字符串写入该 inode 的数据区。相当于 `echo "/usr/bin/file" > symlink` |

---

#### 步骤 4：修改 `sys_open()` — 跟随符号链接

编辑 `kernel/sysfile.c`，在 `sys_open()` 中找到文件打开逻辑，添加符号链接跟随：

```c
// sys_open() 中打开已存在文件的路径...
if((ip = namei(path)) == 0){
  end_op();
  return -1;
}
ilock(ip);

// ← 在这里添加：如果打开的是一个符号链接，需要跟随
if(ip->type == T_SYMLINK && !(omode & O_NOFOLLOW)){
  int depth = 0;
  while(ip->type == T_SYMLINK){
    if(++depth > 10){   // 循环检测：最多跟 10 层
      iunlockput(ip);
      end_op();
      return -1;
    }

    // 读取符号链接文件的内容（目标路径）
    if(readi(ip, 0, (uint64)path, 0, MAXPATH) <= 0){
      iunlockput(ip);
      end_op();
      return -1;
    }
    iunlockput(ip);   // 释放旧 inode（先释放锁再解锁）

    // 根据目标路径重新查找
    if((ip = namei(path)) == 0){
      end_op();
      return -1;
    }
    ilock(ip);   // 锁定新 inode
  }
}

// 后续正常打开逻辑...
```

**逐行解释**：

| 代码 | 作用 |
|------|------|
| `ip->type == T_SYMLINK` | 检查打开的 inode 是不是符号链接 |
| `!(omode & O_NOFOLLOW)` | 除非用户明确传了 O_NOFOLLOW，否则跟随链接 |
| `depth > 10` | **循环检测**：a→a 或 a→b→a 导致无限跟随 |
| `readi(ip, 0, path, 0, MAXPATH)` | 从符号链接 inode 读取目标路径到 `path` 缓冲区 |
| `iunlockput(ip)` | **关键！先释放旧 inode 的锁和引用**，再操作新 inode |
| `namei(path)` | 根据目标路径重新查找 inode |

**为什么循环检测很重要？**

```
$ symlink a b    # b 指向 a
$ symlink b a    # a 指向 b
$ cat a
# 如果没有深度检测：a→b→a→b→a→b→... 无限循环，栈溢出 panic！
# 有了 depth>10 检测：a→b→a→b→...→第10层→返回-1
```

---

#### 步骤 5：编译运行

```bash
$ make clean && make qemu
```

在 xv6 shell 中：

```
$ symlinktest
Start: test symlinks
test symlinks: ok
test symlinks: ok
test symlinks: ok
...
ALL TESTS PASSED
```

---

#### 步骤 6：评分测试

```bash
$ ./grade-lab-fs symlinktest
```

| 测试 | 说明 |
|------|------|
| symlink 基本测试 | 创建链接 → 打开 → 读取 → 验证内容 |
| 循环检测 | a→b→a 的循环链接不会导致 panic |
| O_NOFOLLOW | 带此标志打开符号链接时不应跟随 |

---

## 📋 方法论总结

**文件系统扩展的通用模式**：

```
1. 修改磁盘数据结构（dinode/addrs）→ 必须 make clean
2. 修改 bmap() 支持新的块查找方式
3. 修改 itrunc() 支持新的块释放方式
4. 释放顺序 = 从内到外（数据块→间接块→双重间接块）
5. 修改块内容后记得 log_write(bp)
```

**符号链接的实现要点**：

```
1. 用 inode type = T_SYMLINK 区分
2. 内容存储目标路径字符串（writei/readi）
3. open 时递归跟随 + 深度检测防止死循环
4. 锁管理：先 iunlockput 旧 inode，再操作新 inode
```

---

## 提交

```bash
$ make grade
$ make zipball
```

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: File System*
