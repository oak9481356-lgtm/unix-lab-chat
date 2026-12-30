#include "db_pool.h"

#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>

static sqlite3 *connections[POOL_SIZE];
static bool in_use[POOL_SIZE];
static PoolStats stats;
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t available = PTHREAD_COND_INITIALIZER;

void pool_close(void)
{
    assert(stats.busy == 0 && stats.waiting == 0);
    for (int i = 0; i < POOL_SIZE; i++) {
        sqlite3_close(connections[i]);
        connections[i] = NULL;
    }
}

int pool_open(void)
{
    // 同名的内存数据库在本进程内共享，最后一条连接关闭时释放。
    const char *uri = "file:labchat?mode=memory&cache=shared";
    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI;
    stats = (PoolStats){0};
    if (!sqlite3_threadsafe() || sqlite3_compileoption_used("OMIT_SHARED_CACHE")) {
        fprintf(stderr, "SQLite needs thread safety and shared cache.\n");
        return -1;
    }
    for (int i = 0; i < POOL_SIZE; i++) {
        if (sqlite3_open_v2(uri, &connections[i], flags, NULL) != SQLITE_OK) {
            fprintf(stderr, "open history: %s\n", sqlite3_errmsg(connections[i]));
            pool_close();
            return -1;
        }
    }
    return 0;
}

sqlite3 *pool_acquire(void)
{
    pthread_mutex_lock(&pool_lock);
    while (stats.busy == POOL_SIZE) {
        stats.waiting++;
        pthread_cond_wait(&available, &pool_lock);
        stats.waiting--;
    }
    // 选中空闲连接和标记占用在同一个临界区完成。
    int i = 0;
    while (in_use[i]) {
        i++;
    }
    in_use[i] = true;
    stats.busy++;
    stats.borrows++;
    if (stats.busy > stats.peak) {
        stats.peak = stats.busy;
    }
    pthread_mutex_unlock(&pool_lock);
    return connections[i];
}

void pool_release(sqlite3 *db)
{
    pthread_mutex_lock(&pool_lock);
    for (int i = 0; i < POOL_SIZE; i++) {
        if (connections[i] == db && in_use[i]) {
            in_use[i] = false;
            stats.busy--;
            pthread_cond_signal(&available);
            pthread_mutex_unlock(&pool_lock);
            return;
        }
    }
    pthread_mutex_unlock(&pool_lock);
    assert(0 && "invalid connection returned");
}

PoolStats pool_stats(void)
{
    pthread_mutex_lock(&pool_lock);
    PoolStats current = stats;
    pthread_mutex_unlock(&pool_lock);
    return current;
}
