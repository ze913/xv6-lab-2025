#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "kernel/fs.h"
#include "kernel/fcntl.h"

char *
fmtname(char *path)
{
  static char buf[DIRSIZ + 1];
  char *p;

  for (p = path + strlen(path); p >= path && *p != '/'; p--)
    ;
  p++;

  if (strlen(p) >= DIRSIZ)
    return p;
  strcpy(buf, p);
  return buf;
}

void find(char *path, char *target)
{
  char buf[512], *p;
  int fd;
  struct dirent de;
  struct stat st;

  if ((fd = open(path, O_RDONLY)) < 0)
  {
    fprintf(2, "find: cannot open %s\n", path);
    return;
  }

  if (fstat(fd, &st) < 0)
  {
    fprintf(2, "find: cannot stat %s\n", path);
    close(fd);
    return;
  }

  switch (st.type)
  {
  case T_DEVICE:
  case T_FILE:
    if (strcmp(fmtname(path), target) == 0)
      printf("%s\n", path);
    break;

  case T_DIR:
    if (strlen(path) + 1 + DIRSIZ + 1 > sizeof buf)
    {
      printf("find: path too long\n");
      break;
    }
    strcpy(buf, path);
    p = buf + strlen(buf);
    *p++ = '/';

    while (read(fd, &de, sizeof(de)) == sizeof(de))
    {
      if (de.inum == 0)
        continue;
      if (strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0)
        continue;

      memmove(p, de.name, DIRSIZ);
      p[DIRSIZ] = 0;
      find(buf, target);
    }
    break;
  }
  close(fd);
}

void find_exec(char *path, char *target, char *cmd, char *cmd_args[])
{
  char buf[512], *p;
  int fd;
  struct dirent de;
  struct stat st;

  if ((fd = open(path, O_RDONLY)) < 0)
  {
    fprintf(2, "find: cannot open %s\n", path);
    return;
  }

  if (fstat(fd, &st) < 0)
  {
    fprintf(2, "find: cannot stat %s\n", path);
    close(fd);
    return;
  }

  switch (st.type)
  {
  case T_DEVICE:
  case T_FILE:
    if (strcmp(fmtname(path), target) == 0)
    {
      if (fork() == 0)
      {
        int cnt = 0;
        while (cmd_args[cnt] != 0)
          cnt++;
        char *argv[cnt + 1];
        for (int i = 0; i < cnt; i++)
        {
          argv[i] = cmd_args[i];
        }
        argv[cnt] = path;
        argv[cnt + 1] = 0;
        exec(cmd, argv);
      }
      wait(0);
    }
    break;

  case T_DIR:
    if (strlen(path) + 1 + DIRSIZ + 1 > sizeof buf)
    {
      printf("find: path too long\n");
      break;
    }
    strcpy(buf, path);
    p = buf + strlen(buf);
    *p++ = '/';

    while (read(fd, &de, sizeof(de)) == sizeof(de))
    {
      if (de.inum == 0)
        continue;
      if (strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0)
        continue;

      memmove(p, de.name, DIRSIZ);
      p[DIRSIZ] = 0;
     find_exec(buf, target, cmd, cmd_args);
    }
    break;
  }
  close(fd);
}

int main(int argc, char *argv[])
{
  // 至少需要 3 个参数：find <path> <name>
  if (argc < 3)
  {
    fprintf(2, "usage: find <path> <name> [-exec cmd args...]\n");
    exit(1);
  }

  if (argc >= 4 && strcmp(argv[3], "-exec") == 0)
  {
    // 模式 2：find ... -exec cmd args...
    // argv[4] = cmd, argv[5...] = 额外参数，匹配的文件名会加到最后
    // 检查 argc 是否有足够的参数
    if (argc < 5)
    {
      fprintf(2, "find: -exec requires a command\n");
      exit(1);
    }
    find_exec(argv[1], argv[2], argv[4], &argv[4]);
  }
  else
  {
    // 模式 1：不带 -exec（原来的 find 逻辑）
    find(argv[1], argv[2]);
  }
  exit(0);
}