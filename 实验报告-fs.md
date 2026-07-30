# Lab: File System — 实验报告

> **课程**: MIT 6.1810 / 6.828 — Operating System Engineering (Fall 2025)
> **实验网址**: https://pdos.csail.mit.edu/6.828/2025/labs/fs.html
> **学生**: 赵恩泽
> **完成时间**: 2026/7/30

---

## 实验概述

本实验是 xv6 系列的第六个实验，核心任务是扩展 xv6 文件系统，包括**添加双重间接块以支持大文件**和**实现符号链接系统调用**。这是理解文件系统内部实现的关键实验。

| 序号 | 练习                         | 难度     | 状态 |
|------|------------------------------|----------|------|
| 1    | Large files — 双重间接块     | moderate | ✅    |
| 2    | Symbolic links — 符号链接    | moderate | ✅    |

---

## 1. 练习 1：Large Files — 双重间接块

### 1.1 实验目的

- 理解 xv6 文件系统的块映射机制（`bmap()`）
- 扩展 inode 结构支持双重间接块，将文件最大容量从 268 块提升到 65803 块
- 保证磁盘 inode 大小不变的前提下完成扩展
- 通过 `bigfile` 和 `usertests -q` 验证正确性

### 1.2 设计思路

#### 原始限制

xv6 每个 inode 有 12 个直接块号 + 1 个单间接块号（指向一个能容纳 256 个块号的块），总共 12 + 256 = 268 块，约 268 KB。

#### 扩展方案

将直接块数从 12 减到 11，腾出一个指针位置给双间接块。双间接块指向 256 个单间接块，每个单间接块再指向 256 个数据块。

```
新的 addrs[] 布局（仍为 13 个元素）：
  addrs[0]   → 直接数据块 0
  addrs[1]   → 直接数据块 1
  ...
  addrs[10]  → 直接数据块 10                  （11 个直接块）
  addrs[11]  → 单间接块 → 256 个数据块
  addrs[12]  → 双间接块 → 256 个单间接块 → 65536 个数据块

总计：11 + 256 + 65536 = 65803 块 ≈ 67 MB
```

**关键约束**：磁盘 inode 大小不能变。`NDIRECT` 从 12 降到 11，数组声明从 `addrs[NDIRECT+1]` 改为 `addrs[NDIRECT+2]`，`12+1 = 11+2 = 13`，大小完全不变。

#### 块号索引映射

给定逻辑块号 `bn`（文件内部的块编号），按区间映射到磁盘块号：

| 区间 | bn 范围 | 查找路径 |
|------|---------|---------|
| 直接 | 0 ~ 10 | `addrs[bn]` |
| 单间接 | 11 ~ 266 | `addrs[11]` → 块内第 `bn-11` 项 |
| 双间接 | 267 ~ 65802 | `addrs[12]` → 第 `(bn-267)/256` 个单间接块 → 第 `(bn-267)%256` 个数据块 |

### 1.3 实现步骤

#### 步骤 1：修改常量（kernel/fs.h、kernel/file.h）

将 `NDIRECT` 从 12 改为 11，新增 `NDOUBLYINDIRECT = 256×256 = 65536`，`MAXFILE` 更新为三者之和 65803。`struct dinode` 和 `struct inode` 中的 `addrs[]` 统一从 `[NDIRECT+1]` 改为 `[NDIRECT+2]`，保持 13 个元素不变。

#### 步骤 2：修改 bmap()（kernel/fs.c）

在原有直接块和单间接块逻辑后，新增双间接块分支：

```
bmap(ip, bn):
  ① 直接块: 若 bn < 11，从 addrs[bn] 取（不存在则分配）
  ② 单间接块: 若 bn < 11+256，从 addrs[11]→块内[bn-11] 取（按需分配）
  ③ 双间接块: 若 bn < 11+256+65536：
     outer_idx = (bn-267) / 256      -- 第几个外层单间接块
     inner_idx = (bn-267) % 256      -- 该块内第几个数据块   
     若 addrs[12] 不存在 → balloc() 分配双间接块
     bread(addrs[12]) → 读取双间接块
     若 a[outer_idx] 不存在 → balloc() 分配外层单间接块 → log_write()
     brelse(双间接块) 
     bread(a[outer_idx]) → 读取外层单间接块
     若 a[inner_idx] 不存在 → balloc() 分配数据块 → log_write()
     brelse(外层单间接块)
     return a[inner_idx]
```

#### 步骤 3：修改 itrunc()（kernel/fs.c）

文件删除时需释放所有块。新增双间接块的释放逻辑：

```
itrunc(ip):
  ① 释放 11 个直接块: 遍历 addrs[0..10]，逐个 bfree()
  ② 释放单间接块: bread(addrs[11]) → 遍历 256 项 bfree() → bfree(addrs[11])
  ③ 释放双间接块:
     bread(addrs[12]) → 遍历 256 个外层指针：
       对每个非零指针:
         bread(外层[i]) → 遍历 256 个数据块指针 bfree()
         bfree(外层[i] 本身)    -- 释放单间接块
     bfree(addrs[12] 本身)       -- 释放双间接块
  ④ ip->size = 0; iupdate(ip)
```

先释放最里层的数据块，再释放中间的间接块，最后释放最外层的双间接块。

### 1.4 测试结果

![image-20260730213244273](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260730213244273.png)

### 1.5 遇到的问题和解决办法

**问题 1：`addrs[]` 数组大小不一致导致 panic**

`struct dinode`（fs.h）和 `struct inode`（file.h）的 `addrs[]` 大小不一致时，`ilock()` 用 `sizeof(ip->addrs)` 复制数据会导致 inode 字段读取错位，触发 `panic: ilock: no type`。解决：确保两个结构体都用 `NDIRECT+2`。

**问题 2：`brelse()` 忘记释放**

在双间接块分配失败的错误路径上忘记 `brelse(bp)`，buffer cache 引用泄漏导致磁盘块无法回收，最终 `panic: balloc: out of blocks`。解决：仔细检查每个 `bread()` 的错误返回路径，确保都有对应的 `brelse()`。

---

## 2. 练习 2：Symbolic Links — 符号链接

### 2.1 实验目的

- 理解硬链接与符号链接的本质区别
- 实现 `symlink(target, path)` 系统调用
- 修改 `sys_open()` 支持符号链接的递归解析
- 实现循环检测和 `O_NOFOLLOW` 标志

### 2.2 设计思路

#### 符号链接的存储

创建一个类型为 `T_SYMLINK` 的新 inode，将目标路径字符串通过 `writei()` 写入 inode 的数据块。路径长度存在 `ip->size` 中，短路径通常一个直接块就够（≤1024 字节）。

#### sys_open() 中的符号链接解析

```
open("b", O_RDWR):           # 假设 b 是符号链接，指向 a
  namei("b") → inode_b       # 获取符号链接的 inode
  ilock(inode_b)
  inode_b->type == T_SYMLINK → 进入跟随循环：
    readi() 读取目标路径 → "a"
    iunlockput(inode_b)
    namei("a") → inode_a     # 解析目标
    ilock(inode_a)
  inode_a->type == T_FILE → 退出循环
  返回文件描述符
```

### 2.3 实现步骤

#### 步骤 1：注册系统调用

- `kernel/syscall.h`：添加 `#define SYS_symlink 22`
- `kernel/syscall.c`：在 `syscalls[]` 数组中添加 `[SYS_symlink] sys_symlink`
- `user/usys.pl`：添加 `entry("symlink")`
- `user/user.h`：添加 `int symlink(const char*, const char*);`

#### 步骤 2：添加类型和标志（kernel/stat.h、kernel/fcntl.h）

- `stat.h`：添加 `#define T_SYMLINK 4`
- `fcntl.h`：添加 `#define O_NOFOLLOW 0x800`

#### 步骤 3：实现 sys_symlink()（kernel/sysfile.c）

```
sys_symlink():
  ① argstr(0) → target, argstr(1) → path  （获取两个路径参数）
  ② begin_op()
  ③ create(path, T_SYMLINK, 0, 0) → ip   （创建 T_SYMLINK 类型的 inode）
  ④ 若 ip == 0：end_op()，返回 -1
  ⑤ writei(ip, 0, target, 0, strlen(target))  （将目标路径写入 inode 数据块）
  ⑥ 若写入失败：iunlockput(ip), end_op()，返回 -1
  ⑦ iunlockput(ip), end_op()，返回 0
```

#### 步骤 4：修改 sys_open()（kernel/sysfile.c）

在 `O_CREATE` 未设置的分支中，`namei()` + `ilock()` 之后，添加符号链接解析循环：

```
sys_open(path, omode):
  ① 获取参数
  ② begin_op()
  ③ 若 omode & O_CREATE：create(path, T_FILE) → 跳至 ⑥
  ④ 否则：namei(path) → ip；若 ip==0 → end_op()，返回 -1
  ⑤ ilock(ip)
  ⑥ ★ 符号链接跟随循环：
     depth = 0
     while ip->type == T_SYMLINK 且 (omode & O_NOFOLLOW) == 0:
       若 depth >= 10 → iunlockput(ip), end_op()，返回 -1   // 循环检测
       readi(ip, 0, target, 0, ip->size) → 读取目标路径
       若读取失败 → iunlockput(ip), end_op()，返回 -1
       iunlockput(ip)
       namei(target) → ip
       若 ip == 0 → end_op()，返回 -1   // 目标不存在
       ilock(ip)
       depth++
  ⑦ 验证 inode 类型（目录不可写等）
  ⑧ filealloc() + fdalloc()
  ⑨ end_op()，返回 fd
```

### 2.4 测试结果

![image-20260730221402772](C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260730221402772.png)

### 2.5 遇到的问题和解决办法

**问题 1：符号链接指向的目标文件被删除后，`open()` 触发 `panic: ilock`**

**原因**：`namei()` 对不存在的路径返回空指针，代码未检查就直接 `ilock(ip)`。

**解决**：在 `namei()` 调用后检查返回值，若为 0 则 `end_op()` 并返回 -1。

**问题 2：`iunlockput()` 后悬空指针**

**原因**：循环中 `iunlockput(ip)` 后旧 ip 已释放，但若后续操作（`namei()` 等）失败，可能误用已释放的指针。

**解决**：确保 `iunlockput(ip)` 后立即用 `ip = namei(target)` 覆盖，中间不引用旧 ip。


## 3. 测试结果

<img src="C:\Users\LENOVO\AppData\Roaming\Typora\typora-user-images\image-20260730222332641.png" alt="image-20260730222332641" style="zoom:50%;" />

---

## 4. 实验心得

### 1. 间接块设计的精妙之处

双重间接块本质上是对块地址空间的层级索引：直接块 O(1)、单间接块 O(1)+1 次磁盘读、双间接块 O(1)+2 次磁盘读。每一层都是按需分配的——`balloc()` 只在数据真正需要写入时才调用。文件系统不会为稀疏文件预分配不必要的块。

### 2. 符号链接的惰性解析

符号链接遵循"写入时不做任何检查，打开时才解析"的哲学。`symlink("nonexistent", "link")` 成功，`open("link")` 才失败。这简化了 `symlink()` 的实现——只需创建 inode 和写入路径字符串，所有复杂度集中在 `open()` 的路径查找中。

### 3. 完整调用链

**大文件写入**：

```
write(fd, buf, n)
 → sys_write() → filewrite() → writei()
   → bmap(ip, bn):
       bn < 11:        ip->addrs[bn]                    -- 直接块
       bn < 267:       ip->addrs[11] → [bn-11]          -- 单间接块
       bn < 65803:     ip->addrs[12] → [(bn-267)/256] → [(bn-267)%256]  -- 双间接块
   → bread(dev, addr) → memmove()
```

**符号链接打开**：

```
open("b", O_RDWR)       # b → a → c（a 是 symlink，c 是普通文件）
 → namei("b")           # T_SYMLINK inode
 → while (ip->type == T_SYMLINK && !O_NOFOLLOW):
     readi() → "a"
     namei("a")         # 也是 T_SYMLINK
     readi() → "c"
     namei("c")         # T_FILE，退出循环
 → filealloc() → fdalloc() → return fd
```

---

## 实验总结

通过本次 Lab: File System，我获得了以下关键收获：

1. **层级索引的扩展性**：牺牲一个直接块引入双间接块，在 inode 大小不变的前提下实现 240 倍容量提升——体现了"添加一层间接"的普适威力。

2. **文件系统布局的严格性**：磁盘 inode 结构一旦确定就不能轻易修改，`addrs[]` 大小改变会影响整个磁盘布局。这让我深刻理解了文件系统格式设计需要前瞻性。

3. **符号链接的简洁之美**：符号链接只是"一个特殊 inode 存储一个路径字符串"——不需要维护目标的引用计数，不需要处理跨文件系统的复杂性，只是 `open()` 时多走一次路径查找。

4. **按需分配的哲学**：`bmap()` 只在需要时才分配间接块——如果文件很小，永远不会分配双间接块。与 COW 的"写时才拷贝"、lazy allocation 的"访问时才分配"一脉相承。

---

*实验报告基于 MIT 6.1810 Fall 2025 Lab: File System*
