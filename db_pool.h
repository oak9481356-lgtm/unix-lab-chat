#ifndef DB_POOL_H
#define DB_POOL_H

#include <sqlite3.h>

#define POOL_SIZE 2

typedef struct {
    unsigned busy;
    unsigned waiting;
    unsigned borrows;
    unsigned peak;
} PoolStats;

// 初始化和关闭只在没有工作线程使用连接池时调用。
int pool_open(void);
void pool_close(void);
sqlite3 *pool_acquire(void);
void pool_release(sqlite3 *db);
PoolStats pool_stats(void);

#endif
