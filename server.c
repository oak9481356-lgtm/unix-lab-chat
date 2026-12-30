#include "chat_io.h"
#include "db_pool.h"
#include "history.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <unistd.h>

#define WORKER_COUNT 4
#define NOTE_LIMIT 20

typedef struct {
    int fd;
    bool online;
    char name[CHAT_NAME_MAX + 1];
} User;

static User users[WORKER_COUNT];
static pthread_mutex_t room_mutex = PTHREAD_MUTEX_INITIALIZER;
static FILE *notebook;
static size_t note_count;

static int pending_fds[WORKER_COUNT];
static size_t queue_head;
static size_t queue_count;
static size_t reserved_workers;
static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t queue_ready = PTHREAD_COND_INITIALIZER;

// 每条连接预留一个工作线程，排队中的连接也占名额。
static bool enqueue_client(int fd)
{
    pthread_mutex_lock(&queue_mutex);
    bool has_space = reserved_workers < WORKER_COUNT;
    if (has_space) {
        pending_fds[(queue_head + queue_count) % WORKER_COUNT] = fd;
        queue_count++;
        reserved_workers++;
        pthread_cond_signal(&queue_ready);
    }
    pthread_mutex_unlock(&queue_mutex);
    return has_space;
}

static int dequeue_client(void)
{
    pthread_mutex_lock(&queue_mutex);
    while (queue_count == 0) {
        pthread_cond_wait(&queue_ready, &queue_mutex);
    }
    int fd = pending_fds[queue_head];
    queue_head = (queue_head + 1) % WORKER_COUNT;
    queue_count--;
    pthread_mutex_unlock(&queue_mutex);
    return fd;
}

// 调用方持有房间锁，防止多个工作线程同时往同一客户端写字节。
static void broadcast_locked(const char *text)
{
    for (size_t i = 0; i < WORKER_COUNT; i++) {
        if (users[i].online && send_text(users[i].fd, text) == -1) {
            shutdown(users[i].fd, SHUT_RDWR);
        }
    }
}

// 每次读取都从偏移量 0 开始，保留笔记文件的写入位置。
static int send_notes(int fd)
{
    if (note_count == 0) {
        return send_text(fd, "* No notes yet. Use /pin text to add one.\n");
    }

    off_t size = ftello(notebook);
    if (size < 0 || send_text(fd, "--- Room notes ---\n") < 0) {
        return -1;
    }
    off_t offset = 0;
    while (offset < size) {
        ssize_t n = sendfile(fd, fileno(notebook), &offset, (size_t)(size - offset));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
    }
    printf("[sendfile] %zu notes, %lld bytes\n", note_count, (long long)size);
    return send_text(fd, "--- End of notes ---\n");
}

static int pin_note(const User *user, const char *text)
{
    if (note_count == NOTE_LIMIT) {
        return send_text(user->fd, "* Notebook full (20 notes per session).\n");
    }
    off_t start = ftello(notebook);
    if (start < 0) {
        return send_text(user->fd, "* Notebook unavailable.\n");
    }
    if (fprintf(notebook, "%zu. %s: %s\n", note_count + 1, user->name, text) < 0 ||
        fflush(notebook) != 0) {
        clearerr(notebook);
        fseeko(notebook, start, SEEK_SET);
        return send_text(user->fd, "* Could not save the note.\n");
    }
    note_count++;
    char notice[128];
    snprintf(notice, sizeof notice, "* %s pinned note #%zu. Read with /notes\n",
             user->name, note_count);
    broadcast_locked(notice);
    return 0;
}

// 调用者持有 room_mutex，单次 /notes 的多行输出不会被别人的聊天插断。
static int handle_message(size_t worker, const char *text)
{
    const User *user = &users[worker];
    if (strcmp(text, "/pool") == 0) {
        PoolStats s = pool_stats();
        char reply[160];
        snprintf(reply, sizeof reply,
                 "* SQLite pool: size=%d busy=%u waiting=%u borrows=%u peak=%u\n",
                 POOL_SIZE, s.busy, s.waiting, s.borrows, s.peak);
        return send_text(user->fd, reply);
    }
    if (strcmp(text, "/notes") == 0) {
        return send_notes(user->fd);
    }
    if (strcmp(text, "/pin") == 0 || strncmp(text, "/pin ", 5) == 0) {
        const char *body = text + 4;
        body += strspn(body, " \t");
        if (*body == '\0') {
            return send_text(user->fd, "* Usage: /pin text\n");
        }
        return pin_note(user, body);
    }
    if (strcmp(text, "/who") == 0) {
        char online[sizeof("* Online:\n") + WORKER_COUNT * (CHAT_NAME_MAX + 1)] = "* Online:";
        for (size_t i = 0; i < WORKER_COUNT; i++) {
            if (users[i].online) {
                strcat(online, " ");
                strcat(online, users[i].name);
            }
        }
        strcat(online, "\n");
        return send_text(user->fd, online);
    }
    char message[CHAT_LINE_CAPACITY];
    snprintf(message, sizeof message, "%s: %.*s\n", user->name, CHAT_MESSAGE_MAX, text);
    // 使用广播的顺序记下聊天内容，命令和上下线通知不入库。
    if (history_append(message) != 0) {
        fprintf(stderr, "Could not save chat history.\n");
    }
    broadcast_locked(message);
    return 0;
}

static int show_history(int fd)
{
    // 查完先归还连接，再持有房间锁发送整段记录。不同用户可以同时查询。
    History recent;
    int result = history_read(&recent);
    pthread_mutex_lock(&room_mutex);
    if (result != 0) {
        result = send_text(fd, "* History unavailable.\n");
    } else if (recent.text[0] == '\0') {
        result = send_text(fd, "* No messages yet.\n");
    } else if (send_text(fd, "--- Recent messages ---\n") < 0 ||
               send_text(fd, recent.text) < 0 ||
               send_text(fd, "--- End of history ---\n") < 0) {
        result = -1;
    }
    pthread_mutex_unlock(&room_mutex);
    return result;
}

static bool join_room(size_t worker, int fd, const char *name)
{
    pthread_mutex_lock(&room_mutex);
    for (size_t i = 0; i < WORKER_COUNT; i++) {
        if (users[i].online && strcmp(users[i].name, name) == 0) {
            pthread_mutex_unlock(&room_mutex);
            return false;
        }
    }

    User *user = &users[worker];
    user->fd = fd;
    user->online = true;
    strcpy(user->name, name);

    char notice[CHAT_LINE_CAPACITY];
    snprintf(notice, sizeof notice, "* %.*s joined\n", CHAT_NAME_MAX, user->name);
    broadcast_locked(notice);
    pthread_mutex_unlock(&room_mutex);
    return true;
}

static void leave_room(size_t worker)
{
    pthread_mutex_lock(&room_mutex);
    User *user = &users[worker];
    user->online = false;

    char notice[CHAT_LINE_CAPACITY];
    snprintf(notice, sizeof notice, "* %s left\n", user->name);
    broadcast_locked(notice);
    pthread_mutex_unlock(&room_mutex);
}

static void chat_session(size_t worker, int fd)
{
    LineBuffer input = {0};
    char name[CHAT_NAME_MAX + 1] = {0};
    int64_t deadline = monotonic_ms() + CHAT_HEARTBEAT_TIMEOUT_MS;
    bool timed_out = false;
    struct pollfd connection = {.fd = fd, .events = POLLIN};

    for (;;) {
        int64_t remaining = deadline - monotonic_ms();
        if (remaining <= 0) {
            timed_out = true;
            break;
        }

        int ready = poll(&connection, 1, (int)remaining);
        if (ready == 0) {
            timed_out = true;
            break;
        }
        if (ready == -1 && errno == EINTR) {
            continue;
        }
        if (ready == -1 || read_into_buffer(fd, &input) <= 0) {
            break;
        }

        char line[CHAT_LINE_CAPACITY];
        while (next_line(&input, line)) {
            if (name[0] == '\0') {
                if (strncmp(line, "NAME ", 5) != 0 || !valid_name(line + 5)) {
                    send_text(fd, "* Enter a valid nickname before chatting.\n");
                    return;
                }
                if (!join_room(worker, fd, line + 5)) {
                    send_text(fd, "* Nickname is already in use.\n");
                    return;
                }

                strcpy(name, line + 5);
                deadline = monotonic_ms() + CHAT_HEARTBEAT_TIMEOUT_MS;
                printf("[worker %zu] %s joined\n", worker + 1, name);
            } else if (strcmp(line, "PING") == 0) {
                deadline = monotonic_ms() + CHAT_HEARTBEAT_TIMEOUT_MS;
            } else if (strncmp(line, "MSG ", 4) == 0 &&
                       line[4] != '\0' && strlen(line + 4) <= CHAT_MESSAGE_MAX) {
                int result;
                if (strcmp(line + 4, "/history") == 0) {
                    result = show_history(fd);
                } else {
                    pthread_mutex_lock(&room_mutex);
                    result = handle_message(worker, line + 4);
                    pthread_mutex_unlock(&room_mutex);
                }
                if (result < 0) {
                    leave_room(worker);
                    return;
                }
            }
        }
    }

    if (name[0] != '\0') {
        if (timed_out) {
            printf("[worker %zu] %s heartbeat timeout\n", worker + 1, name);
        }
        leave_room(worker);
        printf("[worker %zu] %s left\n", worker + 1, name);
    }
}

static void *worker_main(void *argument)
{
    size_t worker = *(const size_t *)argument;
    for (;;) {
        int fd = dequeue_client();
        chat_session(worker, fd);
        close(fd);

        pthread_mutex_lock(&queue_mutex);
        reserved_workers--;
        pthread_mutex_unlock(&queue_mutex);
    }
    return NULL;
}

int main(int argc, char *argv[])
{
    uint16_t port = CHAT_DEFAULT_PORT;
    if (argc > 2 || (argc == 2 && !parse_port(argv[1], &port))) {
        fprintf(stderr, "Usage: %s [port]\n", argv[0]);
        return EXIT_FAILURE;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    if (pool_open() != 0 || history_init() != 0) {
        pool_close();
        return EXIT_FAILURE;
    }
    printf("SQLite %s: %d connections, last %d messages\n",
           sqlite3_libversion(), POOL_SIZE, HISTORY_LIMIT);
    notebook = tmpfile();
    if (notebook == NULL) {
        perror("tmpfile");
        return EXIT_FAILURE;
    }
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener == -1) {
        perror("socket");
        return EXIT_FAILURE;
    }

    const int reuse = 1;
    const struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    if (setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse) == -1 ||
        bind(listener, (const struct sockaddr *)&address, sizeof address) == -1 ||
        listen(listener, WORKER_COUNT) == -1) {
        perror("prepare listener");
        close(listener);
        return EXIT_FAILURE;
    }

    pthread_t workers[WORKER_COUNT];
    size_t worker_ids[WORKER_COUNT];
    for (size_t i = 0; i < WORKER_COUNT; i++) {
        worker_ids[i] = i;
        int error = pthread_create(&workers[i], NULL, worker_main, &worker_ids[i]);
        if (error != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(error));
            exit(EXIT_FAILURE);
        }
    }
    printf("Listening on 127.0.0.1:%u with %d workers\n",
           (unsigned int)port, WORKER_COUNT);

    for (;;) {
        int client = accept(listener, NULL, NULL);
        if (client == -1 && errno == EINTR) {
            continue;
        }
        if (client == -1) {
            perror("accept");
            exit(EXIT_FAILURE);
        }
        if (set_send_timeout(client) == -1) {
            perror("set client send timeout");
            close(client);
            continue;
        }
        if (!enqueue_client(client)) {
            send_text(client, "* Room is full. Try again later.\n");
            close(client);
        }
    }
}
