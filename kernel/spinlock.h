// Mutual exclusion lock.
struct spinlock {
  uint locked;       // Is the lock held?

  // For debugging:
  char *name;        // Name of lock.
  struct cpu *cpu;   // The cpu holding the lock.
#ifdef LAB_LOCK
  int nts;
  int n;
#endif
};

#ifdef LAB_LOCK
// Reader-writer lock.
struct rwspinlock {
  // Replace this with your implementation.
  struct spinlock l;         // 保护内部状态的低级互斥锁
  int readers;               // 当前活跃的读者数量（或 -1 表示写者持有）
  int waiting_writers;       // 等待中的写者数量
};
#endif
