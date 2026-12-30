#include "db_pool.h"
#include "history.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define THREADS 4
#define ROUNDS 50
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); \
    exit(EXIT_FAILURE); \
} } while (0)

static sqlite3 *handles[POOL_SIZE];
static atomic_bool occupied[POOL_SIZE];
static pthread_barrier_t round_start;

static void *borrow_once(void *arg)
{
    sqlite3 *db = pool_acquire();
    CHECK(db == arg);
    pool_release(db);
    return NULL;
}

static void test_wait(void)
{
    pthread_t third;
    handles[0] = pool_acquire();
    handles[1] = pool_acquire();
    CHECK(handles[0] && handles[1] && handles[0] != handles[1]);
    CHECK(pthread_create(&third, NULL, borrow_once, handles[0]) == 0);
    PoolStats s;
    do {
        nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
        s = pool_stats();
    } while (s.waiting == 0);
    CHECK(s.busy == 2 && s.waiting == 1);
    printf("Pool full: busy=%u waiting=%u\n", s.busy, s.waiting);
    pool_release(handles[0]);
    CHECK(pthread_join(third, NULL) == 0);
    pool_release(handles[1]);
    CHECK(pool_stats().borrows == 3);
    puts("PASS: waiter woke up and reused the returned connection");
}

static void test_history(void)
{
    History result;
    char expected[HISTORY_LIMIT * 32 + 1] = "";
    CHECK(history_init() == 0);
    CHECK(history_read(&result) == 0 && result.text[0] == '\0');
    CHECK(history_append("old message\n") == 0);
    for (int i = 1; i <= HISTORY_LIMIT; i++) {
        char line[32];
        snprintf(line, sizeof line, "Lin: it's %d\n", i);
        CHECK(history_append(line) == 0);
        strcat(expected, line);
    }
    // 占住写入时用的第一条连接，让另一条连接读取同一张表。
    sqlite3 *first = pool_acquire();
    CHECK(history_read(&result) == 0 && strcmp(result.text, expected) == 0);
    pool_release(first);
    printf("PASS: both connections share the last %d messages in order\n", HISTORY_LIMIT);
}

static void *query_repeatedly(void *arg)
{
    (void)arg;
    for (int i = 0; i < ROUNDS; i++) {
        int rc = pthread_barrier_wait(&round_start);
        CHECK(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD);
        sqlite3 *db = pool_acquire();
        int slot = db == handles[0] ? 0 : 1;
        CHECK(db == handles[slot]);
        // 独立记录正在使用的句柄，不依赖连接池内部的占用计数。
        CHECK(!atomic_exchange(&occupied[slot], true));
        sqlite3_stmt *stmt = NULL;
        const char *sql = "SELECT count(*) FROM messages";
        CHECK(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK);
        CHECK(sqlite3_step(stmt) == SQLITE_ROW);
        CHECK(sqlite3_column_int(stmt, 0) == HISTORY_LIMIT);
        CHECK(sqlite3_finalize(stmt) == SQLITE_OK);
        CHECK(atomic_exchange(&occupied[slot], false));
        pool_release(db);
    }
    return NULL;
}

int main(void)
{
    alarm(30);
    CHECK(pool_open() == 0);
    test_wait();
    test_history();
    unsigned before = pool_stats().borrows;
    pthread_t threads[THREADS];
    CHECK(pthread_barrier_init(&round_start, NULL, THREADS) == 0);
    for (int i = 0; i < THREADS; i++) {
        CHECK(pthread_create(&threads[i], NULL, query_repeatedly, NULL) == 0);
    }
    for (int i = 0; i < THREADS; i++) {
        CHECK(pthread_join(threads[i], NULL) == 0);
    }
    CHECK(pthread_barrier_destroy(&round_start) == 0);
    PoolStats s = pool_stats();
    CHECK(s.borrows - before == THREADS * ROUNDS);
    CHECK(s.peak == POOL_SIZE && s.busy == 0 && s.waiting == 0);
    printf("PASS: %d threads, %u queries, no duplicate loans\n", THREADS, s.borrows - before);
    printf("Pool idle: peak=%u busy=%u waiting=%u\n", s.peak, s.busy, s.waiting);
    pool_close();
    return 0;
}
