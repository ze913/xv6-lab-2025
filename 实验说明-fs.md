# Lab: File System — 实验说明指导

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/fs.html
> **实验目的**: 深入理解 xv6 文件系统的内部实现，通过添加大文件支持（doubly-indirect block）和符号链接（symbolic link）来掌握磁盘 inode 结构、块映射、路径查找等核心文件系统概念。

---

## 实验概述

本实验包含 **2 个练习**：

| 序号 | 练习                     | 难度     | 涉及的知识点                                     |
| ---- | ------------------------ | -------- | ------------------------------------------------ |
| 1    | Large files              | moderate | 双重间接块、bmap() 块映射、磁盘布局、inode 结构   |
| 2    | Symbolic links           | moderate | 符号链接语义、路径查找、递归链接解析、系统调用实现 |

**实验核心目标**：
- 扩展 xv6 的单间接块为双重间接块，使最大文件从 268 块提升到 65803 块
- 实现 `symlink(target, path)` 系统调用，支持符号链接的创建和打开（含循环检测）

---

## 实验准备

### 获取代码

```bash
$ git fetch
$ git checkout fs
$ make clean
```

### 构建和运行

```bash
$ make qemu
```

### 评分测试

```bash
$ make grade                    # 运行所有测试
$ ./grade-lab-fs bigfile        # 只测试大文件
$ ./grade-lab-fs symlinktest    # 只测试符号链接
```

---

## 背景知识：xv6 文件系统基础

### 磁盘布局

```
[ boot block | super block | log | inode blocks | free bit map | data blocks ]
```

### 核心常量

```c
#define NDIRECT    12       // 直接块数量
#define NINDIRECT  (BSIZE / sizeof(uint))  // 每个间接块可容纳的块号数 = 256
#define MAXFILE    (NDIRECT + NINDIRECT)   // 最大文件块数 = 12 + 256 = 268
```

### 原始 inode 结构

```c
// On-disk inode (fs.h)
struct dinode {
  short type;
  short major;
  short minor;
  short nlink;
  uint size;
  uint addrs[NDIRECT+1];   // 12 个直接块 + 1 个间接块 = 13 个元素
};

// In-memory inode (file.h)
struct inode {
  // ...
  uint addrs[NDIRECT+1];   // 同上，必须保持一致！
};
```

### 块映射图示

```
原始设计（12 直接 + 1 单间接 = 268 块）:
  addrs[0]  ───→ data block 0
  addrs[1]  ───→ data block 1
  ...
  addrs[11] ───→ data block 11
  addrs[12] ───→ indirect block ───→ [0] data block 12
                                    [1] data block 13
                                    ...
                                    [255] data block 267

新设计（11 直接 + 1 单间接 + 1 双间接 = 65803 块）:
  addrs[0]  ───→ data block 0
  ...
  addrs[10] ───→ data block 10
  addrs[11] ───→ indirect block ───→ [0] data block 11
                                    ...
                                    [255] data block 266
  addrs[12] ───→ doubly-indirect block
                    ├──→ singly-indirect[0] ───→ 256 data blocks
                    ├──→ singly-indirect[1] ───→ 256 data blocks
                    ...
                    └──→ singly-indirect[255] ───→ 256 data blocks
                                  总计 = 11 + 256 + 256×256 = 65803
```

---

## 练习 1：Large Files（moderate）— 双重间接块

### 1.1 前置知识

#### bmap() — 逻辑块号到磁盘块号的映射

```c
// fs.c: bmap(ip, bn) 的核心逻辑
if(bn < NDIRECT) {
  // 直接块：直接从 ip->addrs[bn] 获取
  return ip->addrs[bn];
}
bn -= NDIRECT;
if(bn < NINDIRECT) {
  // 单间接块：从 ip->addrs[NDIRECT] 指向的块中，读取第 bn 个地址
  bp = bread(ip->dev, ip->addrs[NDIRECT]);
  a = (uint*)bp->data;
  return a[bn];
}
```

`bmap()` 处理两种块号：
- **bn（逻辑块号）**：文件内部的块编号，从 0 开始，相对于文件起始位置
- **磁盘块号**：物理磁盘上的块编号，存储在 `ip->addrs[]` 中，传给 `bread()`

`bmap()` 的本质是**将文件逻辑块号映射为磁盘块号**。

#### 为什么是 65803 块？

- 256 × 256 个双间接数据块
- + 256 个单间接数据块
- + 11 个直接块（原来是 12，现在牺牲 1 个给双间接块指针）
- = 65803 块 ≈ 67 MB

---

### 1.2 实现步骤

#### 步骤 1：修改常量定义（kernel/fs.h）

```c
#define NDIRECT 11             // 从 12 改为 11
#define NINDIRECT (BSIZE / sizeof(uint))    // 256，不变
#define NDOUBLYINDIRECT (NINDIRECT * NINDIRECT)  // 256 * 256 = 65536
#define MAXFILE (NDIRECT + NINDIRECT + NDOUBLYINDIRECT)  // 65803
```

**addrs[] 数组大小**：原来 `addrs[NDIRECT+1] = addrs[13]` 已经是 13 个元素，现在 `NDIRECT=11` 后，`NDIRECT+1 = 12` 不够了。需要改为 `NDIRECT+2`（11 个直接块 + 1 个间接块 + 1 个双间接块 = 13 个），大小保持不变！

```c
// struct dinode in fs.h
uint addrs[NDIRECT+2];   // 11 + 2 = 13（大小不变！）

// struct inode in file.h
uint addrs[NDIRECT+2];   // 必须与 dinode 保持一致！
```

> **关键细节**：`NDIRECT` 从 12 降到 11，减少 1 个元素；`NDIRECT+1` 改成 `NDIRECT+2`，增加 1 个元素。总数不变，所以磁盘 inode 大小不变！

#### 步骤 2：修改 bmap()（kernel/fs.c）

在原有的两个 `if` 分支后添加双间接块的逻辑：

```c
static uint
bmap(struct inode *ip, uint bn)
{
  uint addr, *a;
  struct buf *bp;

  // Case 1: 直接块
  if(bn < NDIRECT){
    if((addr = ip->addrs[bn]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0) return 0;
      ip->addrs[bn] = addr;
    }
    return addr;
  }
  bn -= NDIRECT;

  // Case 2: 单间接块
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
        log_write(bp);
      }
    }
    brelse(bp);
    return addr;
  }
  bn -= NINDIRECT;

  // Case 3: 双间接块（新增）
  if(bn < NDOUBLYINDIRECT){
    // 第几层：外层的单间接块索引
    uint outer = bn / NINDIRECT;        // 第几个单间接块
    uint inner = bn % NINDIRECT;        // 该单间接块内的第几个数据块

    // 分配或加载双间接块
    if((addr = ip->addrs[NDIRECT+1]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0) return 0;
      ip->addrs[NDIRECT+1] = addr;
    }
    bp = bread(ip->dev, addr);
    a = (uint*)bp->data;

    // 分配或加载外层的单间接块
    if((addr = a[outer]) == 0){
      addr = balloc(ip->dev);
      if(addr == 0){
        brelse(bp);
        return 0;
      }
      a[outer] = addr;
      log_write(bp);
    }
    brelse(bp);

    // 从单间接块中找到数据块
    bp = bread(ip->dev, addr);
    a = (uint*)bp->data;
    if((addr = a[inner]) == 0){
      addr = balloc(ip->dev);
      if(addr){
        a[inner] = addr;
        log_write(bp);
      }
    }
    brelse(bp);
    return addr;
  }

  panic("bmap: out of range");
}
```

#### 步骤 3：修改 itrunc()（kernel/fs.c）

释放文件时，需要释放双间接块中的所有数据块：

```c
void
itrunc(struct inode *ip)
{
  int i, j, k;
  struct buf *bp, *bp2;
  uint *a, *a2;

  // 释放直接块
  for(i = 0; i < NDIRECT; i++){
    if(ip->addrs[i]){
      bfree(ip->dev, ip->addrs[i]);
      ip->addrs[i] = 0;
    }
  }

  // 释放单间接块
  if(ip->addrs[NDIRECT]){
    bp = bread(ip->dev, ip->addrs[NDIRECT]);
    a = (uint*)bp->data;
    for(j = 0; j < NINDIRECT; j++){
      if(a[j])
        bfree(ip->dev, a[j]);
    }
    brelse(bp);
    bfree(ip->dev, ip->addrs[NDIRECT]);
    ip->addrs[NDIRECT] = 0;
  }

  // 释放双间接块（新增）
  if(ip->addrs[NDIRECT+1]){
    bp = bread(ip->dev, ip->addrs[NDIRECT+1]);
    a = (uint*)bp->data;
    for(i = 0; i < NINDIRECT; i++){
      if(a[i]){
        // 释放每个单间接块中的数据块
        bp2 = bread(ip->dev, a[i]);
        a2 = (uint*)bp2->data;
        for(j = 0; j < NINDIRECT; j++){
          if(a2[j])
            bfree(ip->dev, a2[j]);
        }
        brelse(bp2);
        // 释放单间接块本身
        bfree(ip->dev, a[i]);
      }
    }
    brelse(bp);
    // 释放双间接块本身
    bfree(ip->dev, ip->addrs[NDIRECT+1]);
    ip->addrs[NDIRECT+1] = 0;
  }

  ip->size = 0;
  iupdate(ip);
}
```

#### 步骤 4：修改 mkfs/mkfs.c

`mkfs` 在创建初始文件系统镜像时将用户程序写入磁盘。它的 `iappend()` 也需要支持双间接块：

在 `iappend()` 中，在原有的直接块和单间接块分支后添加双间接块的逻辑。逻辑与 `bmap()` 类似，计算 `fbn` 落在哪个区段，然后分配相应的块。

#### 步骤 5：编译测试

```bash
$ make clean
$ make qemu
$ bigfile
```

预期输出：打印大量 `.`，最后输出 `wrote 65803 blocks` 和 `bigfile done; ok`。

---

### 1.3 常见问题与陷阱

1. **`NDIRECT` 改变后，`addrs[]` 数组大小不变**：`NDIRECT` 从 12 降到 11 腾出一个位置给双间接块指针。`addrs[NDIRECT+2]` 保证了 13 个元素，与原来的 `addrs[NDIRECT+1]`（`12+1=13`）大小完全相同。磁盘上 inode 的字节大小不变。

2. **必须创建新的 `fs.img`**：`mkfs` 在编译时使用 `NDIRECT` 构建文件系统。修改 `NDIRECT` 后执行 `make clean` 强制重建 `fs.img`。

3. **`brelse()` 每一个 `bread()`**：每次 `bread()` 都要对应一个 `brelse()`，否则 buffer cache 会泄漏。特别是在返回错误路径上也要记得释放。

4. **双间接块中的 `log_write()`**：修改间接块的内容（添加新块号）后必须调用 `log_write(bp)` 以确保一致性。

5. **`iappend()` 的索引计算**：`mkfs` 使用主机的字节序，调用 `xint()` 转换。注意在比较块号时使用 `xint()`，赋值时也用 `xint()`。

---

## 练习 2：Symbolic Links（moderate）— 符号链接

### 2.1 前置知识

#### 硬链接 vs 符号链接

| 特性         | 硬链接                       | 符号链接                     |
|--------------|------------------------------|------------------------------|
| 本质         | 指向同一 inode               | 存储目标路径的字符串         |
| 磁盘使用     | 只占目录项                   | 占用一个新 inode + 数据块    |
| 跨文件系统   | ❌ 不能                       | ✅ 能                        |
| 指向目录     | ❌ 不能（xv6 不允许）         | ✅ 能（本实验仅要求 open 处理）|
| 目标删除后   | 链接仍然有效（同一 inode）    | 链接"断掉"（open 失败）      |
| 系统调用     | `link(old, new)`             | `symlink(target, path)`      |

#### 符号链接的数据存储

符号链接需要一个 inode 来存储元数据（类型 `T_SYMLINK`），inode 的数据块中存储目标路径的字符串。短路径（≤128 字节）可以放在 inode 的 `addrs[]` 直接块中。

如果目标路径较短，可以直接写在 inode 的数据块中，大小存储在 `ip->size` 中。

---

### 2.2 实现步骤

#### 步骤 1：添加系统调用号（kernel/syscall.h）

```c
#define SYS_symlink 22   // 新增，放在已有编号之后
```

#### 步骤 2：注册用户态入口（user/usys.pl、user/user.h）

在 `user/usys.pl` 中添加：
```perl
entry("symlink");
```

在 `user/user.h` 中添加：
```c
int symlink(const char *target, const char *path);
```

#### 步骤 3：添加文件类型和标志（kernel/stat.h、kernel/fcntl.h）

在 `kernel/stat.h` 中添加：
```c
#define T_SYMLINK  4   // Symbolic link
```

在 `kernel/fcntl.h` 中添加（不能与已有标志重叠）：
```c
#define O_NOFOLLOW  0x800   // Open symlink itself, don't follow
```

> 已有标志：`O_RDONLY=0x000`, `O_WRONLY=0x001`, `O_RDWR=0x002`, `O_CREATE=0x200`, `O_TRUNC=0x400`，`O_NOFOLLOW=0x800` 不会冲突。

#### 步骤 4：实现 sys_symlink()（kernel/sysfile.c）

```c
uint64
sys_symlink(void)
{
  char target[MAXPATH], path[MAXPATH];
  struct inode *ip;

  // 获取参数
  if(argstr(0, target, MAXPATH) < 0 || argstr(1, path, MAXPATH) < 0)
    return -1;

  begin_op();

  // 创建符号链接 inode
  if((ip = create(path, T_SYMLINK, 0, 0)) == 0){
    end_op();
    return -1;
  }

  // 将目标路径写入 inode 的数据块
  int len = strlen(target);
  if(writei(ip, 0, (uint64)target, 0, len) != len){
    iunlockput(ip);
    end_op();
    return -1;
  }

  iunlockput(ip);
  end_op();
  return 0;
}
```

> **关键**：`target` 不需要存在——`symlink("nonexistent", "link")` 应该成功，只有 `open()` 时才会因为目标不存在而失败。

#### 步骤 5：修改 sys_open() 支持符号链接跟踪（kernel/sysfile.c）

在 `sys_open()` 中，非 `O_CREATE` 路径找到 inode 后，如果发现 inode 类型是 `T_SYMLINK` 且未设置 `O_NOFOLLOW`，则递归跟踪：

```c
// 在 sys_open() 中找到 inode 后，添加符号链接解析逻辑
int depth = 0;
while(ip->type == T_SYMLINK && !(omode & O_NOFOLLOW)){
  if(depth >= 10){  // 循环检测
    iunlockput(ip);
    end_op();
    return -1;
  }

  // 读取符号链接的目标路径
  char target[MAXPATH];
  memset(target, 0, sizeof(target));
  if(readi(ip, 0, (uint64)target, 0, ip->size) < 0){
    iunlockput(ip);
    end_op();
    return -1;
  }
  iunlockput(ip);

  // 解析目标路径
  if((ip = namei(target)) == 0){
    end_op();
    return -1;
  }
  ilock(ip);
  depth++;
}
```

完整的 `sys_open()` 代码结构：

```
sys_open():
  ① 解析参数 (path, omode)
  ② begin_op()
  ③ O_CREATE? → create() → goto ⑥
  ④ 否则 → namei() → ilock()
  ⑤ ★ 符号链接跟踪循环（新增）：
       while (ip->type == T_SYMLINK && !O_NOFOLLOW):
         - depth >= 10? → 返回 -1 (循环检测)
         - readi() 读取目标路径
         - iunlockput(ip)
         - namei(target) 查找目标
         - ilock()
  ⑥ 验证 inode 类型
  ⑦ 分配文件描述符
  ⑧ end_op()
  ⑨ 返回 fd
```

#### 步骤 6：确保其他系统调用不跟随符号链接

`link`、`unlink` 等系统调用内部使用 `nameiparent()` → `dirlookup()` → `iget()`，它们直接操作目录项指向的 inode，不会主动跟随符号链接。**不需要额外修改**。

`create()` 和 `dirlookup()` 也操作的是符号链接本身，不会跟随。

---

### 2.3 正确性保证

#### 循环检测

```
a → b → c → d → a  （循环）

open("a"):
  depth=0: a→b
  depth=1: b→c  
  depth=2: c→d
  depth=3: d→a
  ...循环...
  depth=10: 返回 -1 (ELOOP)
```

阈值通常设置为 10 或 `MAXPATH/2`。这里使用 10。

#### 符号链接删除后

```
$ echo "hello" > /a
$ symlink("/a", "/b")     # b → a
$ cat /b                  # 输出 "hello"
$ rm /a
$ cat /b                  # open 失败（目标不存在）
```

这是符号链接的预期行为：open 时才解析路径，如果目标已删除则失败。

---

## 修改文件汇总

| # | 文件 | 修改内容 |
|---|------|---------|
| 1 | `kernel/fs.h` | 修改 `NDIRECT` 11、添加 `NDOUBLYINDIRECT`、修改 `MAXFILE`、修改 `addrs[NDIRECT+2]` |
| 2 | `kernel/fs.c` | 修改 `bmap()` 添加双间接块逻辑、修改 `itrunc()` 释放双间接块 |
| 3 | `kernel/file.h` | 修改 `addrs[NDIRECT+2]` |
| 4 | `mkfs/mkfs.c` | 修改 `iappend()` 支持双间接块 |
| 5 | `kernel/syscall.h` | 添加 `#define SYS_symlink 22` |
| 6 | `kernel/syscall.c` | 添加 `sys_symlink` 到 syscall 表 |
| 7 | `kernel/sysfile.c` | 实现 `sys_symlink()`、修改 `sys_open()` 支持符号链接跟踪 |
| 8 | `kernel/stat.h` | 添加 `#define T_SYMLINK 4` |
| 9 | `kernel/fcntl.h` | 添加 `#define O_NOFOLLOW 0x800` |
| 10 | `user/usys.pl` | 添加 `entry("symlink")` |
| 11 | `user/user.h` | 添加 `int symlink(const char*, const char*)` |
| 12 | `kernel/defs.h` | 可选：如添加辅助函数则需声明 |

---

## 测试与验证

### 运行 bigfile

```bash
$ make qemu
$ bigfile
```

预期：打印大量 `.`，最终输出：

```
wrote 65803 blocks
bigfile done; ok
```

**注意**：`bigfile` 会运行约一分半钟。

### 运行 symlinktest

```bash
$ symlinktest
```

预期输出：

```
Start: test symlinks
test symlinks: ok
Start: test concurrent symlinks
test concurrent symlinks: ok
```

### 运行 usertests

```bash
$ usertests -q
```

预期输出：

```
ALL TESTS PASSED
```

### 测试项含义

| 测试 | 含义 |
|------|------|
| `bigfile` | 写入并读取 65803 块文件，验证大文件读写正确性 |
| `symlinktest: test symlinks` | 创建/读取符号链接、断链检测、循环检测、多链接共存 |
| `symlinktest: concurrent symlinks` | 并发创建/删除符号链接，验证竞态正确性 |
| `usertests -q` | 全部用户态测试，验证修改未破坏已有功能 |

---

## 核心概念回顾

```
练习 1 — 双重间接块：
  ┌──────────────────────────────────────────────────────────┐
  │  原始：12 直接 + 1 单间接 = 268 块                        │
  │  优化：11 直接 + 1 单间接 + 1 双间接 = 65803 块           │
  │                                                          │
  │  addrs[0..10]  → 直接指向数据块                           │
  │  addrs[11]     → 单间接块 → 256 个数据块                  │
  │  addrs[12]     → 双间接块 → 256 个单间接块 → 65536 个数据块│
  │                                                          │
  │  磁盘 inode 大小不变（addrs[13] → addrs[13]）！            │
  └──────────────────────────────────────────────────────────┘

练习 2 — 符号链接：
  ┌──────────────────────────────────────────────────────────┐
  │  symlink(target, path):                                  │
  │    ① create(path, T_SYMLINK) → 创建新的 symlink inode    │
  │    ② writei() → 将 target 路径写入 inode 数据块           │
  │                                                          │
  │  open(path, ...) 遇到符号链接时：                         │
  │    ③ readi() → 从 inode 数据块读取 target 路径            │
  │    ④ namei(target) → 递归查找 target                     │
  │    ⑤ 如果 target 也是 symlink → 回到 ③（最多 10 次）     │
  │                                                          │
  │  O_NOFOLLOW: 不跟随链接，直接返回 symlink inode           │
  └──────────────────────────────────────────────────────────┘
```

---

## 提交

1. 创建 `time.txt`，写入完成实验花费的小时数（一个整数）。

2. 运行全部测试确保通过：
   ```bash
   $ make grade
   ```

3. 生成提交文件：
   ```bash
   $ make zipball
   ```

运行 `make zipball` 前请确保：
- 所有修改已 `git commit`
- `make grade` 全部测试通过
- `git status` 中没有以 `??` 开头的未跟踪文件（不会被提交）

---

*实验说明基于 MIT 6.1810 Fall 2025 Lab: File System*
