#include "history.h"
#include "db_pool.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>

// 连接池管理句柄的归属，读写锁保护两条连接共享的消息表。
static pthread_rwlock_t table_lock = PTHREAD_RWLOCK_INITIALIZER;

int history_init(void)
{
    char schema[384];
    snprintf(schema, sizeof schema,
             "CREATE TABLE messages(id INTEGER PRIMARY KEY, line TEXT NOT NULL);"
             "CREATE TRIGGER trim AFTER INSERT ON messages BEGIN "
             "DELETE FROM messages WHERE id <= NEW.id - %d; END;", HISTORY_LIMIT);
    sqlite3 *db = pool_acquire();
    int rc = sqlite3_exec(db, schema, NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "create history: %s\n", sqlite3_errmsg(db));
    }
    pool_release(db);
    return rc == SQLITE_OK ? 0 : -1;
}

int history_append(const char *message)
{
    sqlite3 *db = pool_acquire();
    pthread_rwlock_wrlock(&table_lock);
    sqlite3_stmt *stmt = NULL;
    const char *sql = "INSERT INTO messages(line) VALUES(?)";
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc == SQLITE_OK) {
        rc = sqlite3_bind_text(stmt, 1, message, -1, SQLITE_TRANSIENT);
    }
    if (rc == SQLITE_OK) {
        rc = sqlite3_step(stmt);
    }
    sqlite3_finalize(stmt);
    pthread_rwlock_unlock(&table_lock);
    pool_release(db);
    return rc == SQLITE_DONE ? 0 : -1;
}

int history_read(History *result)
{
    sqlite3 *db = pool_acquire();
    pthread_rwlock_rdlock(&table_lock);
    sqlite3_stmt *stmt = NULL;
    size_t used = 0;
    const char *sql = "SELECT line FROM messages ORDER BY id";
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc == SQLITE_OK) {
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            const unsigned char *s = sqlite3_column_text(stmt, 0);
            size_t length = (size_t)sqlite3_column_bytes(stmt, 0);
            if (s == NULL || length >= sizeof result->text - used) {
                rc = SQLITE_ERROR;
                break;
            }
            memcpy(result->text + used, s, length);
            used += length;
        }
    }
    result->text[used] = '\0';
    sqlite3_finalize(stmt);
    pthread_rwlock_unlock(&table_lock);
    pool_release(db);
    return rc == SQLITE_DONE ? 0 : -1;
}
