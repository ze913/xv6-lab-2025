#define SBRK_ERROR ((char *)-1)

struct stat;

// ==================== 系统调用 ====================
// 这些函数通过 ecall 指令进入内核执行，声明在这里是为了用户程序调用

int fork(void);                              // 创建子进程，子进程返回0，父进程返回子进程PID
int exit(int) __attribute__((noreturn));     // 终止当前进程，参数为退出状态码（0=正常）
int wait(int*);                              // 等待任意子进程结束，*status接收子进程exit值，返回子进程PID
int pipe(int*);                              // 创建管道，p[0]=读端fd, p[1]=写端fd，返回0成功
int write(int, const void*, int);            // 写入数据：write(fd, buf, n) → fd=文件描述符, buf=数据地址, n=字节数
int read(int, void*, int);                   // 读取数据：read(fd, buf, n) → 返回实际读取字节数，0表示EOF
int close(int);                              // 关闭文件描述符，释放内核资源
int kill(int);                               // 向进程发送终止信号，参数为PID
int exec(const char*, char**);               // 执行新程序：exec(path, argv) → 替换当前进程的代码，成功不返回
int open(const char*, int);                  // 打开文件：open(path, flags) → 返回文件描述符，失败返回-1
int mknod(const char*, short, short);        // 创建设备文件：mknod(path, major, minor)
int unlink(const char*);                     // 删除文件/硬链接：unlink(path)
int fstat(int fd, struct stat*);             // 获取文件信息：fstat(fd, &st) → st.type: T_DIR/T_FILE/T_DEVICE
int link(const char*, const char*);          // 创建硬链接：link(oldpath, newpath)
int mkdir(const char*);                      // 创建目录：mkdir(path)
int chdir(const char*);                      // 切换当前工作目录：chdir(path)
int dup(int);                                // 复制文件描述符：dup(fd) → 返回新的fd，指向同一文件
int getpid(void);                            // 获取当前进程的PID
char* sys_sbrk(int,int);                     // 扩展/收缩进程内存（底层），通常通过sbrk()间接调用
int pause(int);                              // ★ sleep：暂停n个tick（本实验中叫pause，概念同sleep）
int uptime(void);                            // 返回系统启动以来的tick数

// ==================== ulib.c 实用函数 ====================
// 这些是用户态的普通C函数（不是系统调用），可以直接使用

int stat(const char*, struct stat*);         // 获取文件信息（封装 open+fstat+close）：stat(path, &st)
char* strcpy(char*, const char*);            // 复制字符串：strcpy(dest, src)
void *memmove(void*, const void*, int);      // 内存移动（支持重叠区域）：memmove(dst, src, n)
char* strchr(const char*, char c);           // 在字符串中查找字符：strchr(s, c) → 返回首次出现位置/NULL
int strcmp(const char*, const char*);        // 比较字符串：strcmp(a, b) → 相等返回0
char* gets(char*, int max);                  // 从stdin读取一行：gets(buf, max) → 包含\n或\r
uint strlen(const char*);                    // 计算字符串长度（不含\0）：strlen(s)
void* memset(void*, int, uint);              // 填充内存：memset(ptr, value, n) → 每个字节设为value
int atoi(const char*);                       // ★ 字符串转整数：atoi("123") → 123
int memcmp(const void *, const void *, uint);// 比较内存块：memcmp(a, b, n) → 相等返回0
void *memcpy(void *, const void *, uint);    // 内存拷贝（不支持重叠）：memcpy(dst, src, n)
char* sbrk(int);                             // 扩展进程内存（eager模式）：sbrk(n) → 返回旧边界指针
char* sbrklazy(int);                         // 扩展进程内存（lazy模式）：sbrklazy(n) → 延迟分配

// ==================== printf.c 输出函数 ====================

void fprintf(int, const char*, ...)          // 格式化输出到fd：fprintf(2, "error: %d\n", n)
    __attribute__ ((format (printf, 2, 3)));
void printf(const char*, ...)                // 格式化输出到stdout(fd=1)：printf("hello %s\n", name)
    __attribute__ ((format (printf, 1, 2)));

// ==================== umalloc.c 内存分配 ====================

void* malloc(uint);                          // 分配内存：malloc(n) → 返回n字节内存的指针
void free(void*);                            // 释放malloc分配的内存：free(ptr)
