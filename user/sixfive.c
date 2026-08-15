#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "kernel/fcntl.h"  
// int read(int, void*, int);   读取数据：read(fd, buf, n) → 返回实际读取字节数，0表示EOF
// int open(const char*, int);  打开文件：open(path, flags) → 返回文件描述符，失败返回-1
// char* strchr(const char*, char c);  在字符串中查找字符：strchr(s, c) → 返回首次出现位置/NULL

int issep(char c)
{
    if (c == '-' || c == '\r' || c == '\t' || c == '.' || c == '/' || c == ',' || c == '"' || c == ' ' || c == '\n')
        return 1;
    return 0;
}

int isdigit(char c)
{
    if (c >= '0' && c <= '9')
        return 1;
    return 0;
}

int main(int argc, char *argv[])
{
    if (argc < 2)//输入参数不够
    {
        fprintf(2, "请至少输入一个文件");
        exit(1);
    }

    for(int j = 1; j < argc; j++)//循环读取每一个文件
    {
        int fd;//文件描述符
        char buf[128];//缓冲区
        int n;//读取字节数
        
        fd = open(argv[j], 0);//尝试打开文件
        if (fd == -1)//打开失败
        {
            fprintf(2, "文件%s 打开失败\n", argv[1]);
            exit(1);
        }

        int flag = 1;//标志是否以分隔符开始
        while ((n = read(fd, buf, sizeof(buf) - 1)) > 0)//循环读取一个文件，每次最多读127个字节
        {
            buf[n] = '\0';
            for (int i = 0; i < n; i++)
            {
                if (issep(buf[i]))//以分隔符开始，flag=1
                {
                    flag = 1;
                    continue;
                }
                if (!isdigit(buf[i]))//以非分隔符非数字开始，flag=0
                {
                    flag = 0;
                    continue;
                }
                if (flag)//如果flag=1则开始看是不是数字
                {
                    int num = 0;
                    while (i < n && isdigit(buf[i]))
                    {
                        num = num * 10 + buf[i] - '0';
                        i++;
                    }
                    if (i >= n || issep(buf[i]))
                    {
                        if (num % 5 == 0 || num % 6 == 0)
                            printf("%d\n", num);
                    }
                    i--;
                }
            }
        }
        close(fd);
    }
    exit(0);
}