#include "chat_io.h"

#include <arpa/inet.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static int watch(int epoll_fd, int fd)
{
    struct epoll_event event = {.events = EPOLLIN, .data.fd = fd};
    return epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &event);
}

static int set_heartbeat(int timer, bool enabled)
{
    int interval = enabled ? CHAT_HEARTBEAT_INTERVAL_MS : 0;
    struct timespec period = {
        .tv_sec = interval / 1000,
        .tv_nsec = (interval % 1000) * 1000000L,
    };
    struct itimerspec settings = {.it_value = period, .it_interval = period};
    return timerfd_settime(timer, 0, &settings, NULL);
}

// 返回 1 表示继续聊天，0 表示正常退出，-1 表示系统调用失败。
static int handle_input(int fd, int timer, LineBuffer *keyboard)
{
    ssize_t received = read_into_buffer(STDIN_FILENO, keyboard);
    if (received <= 0) {
        return (int)received;
    }
    char line[CHAT_LINE_CAPACITY];
    while (next_line(keyboard, line)) {
        if (strcmp(line, "/quit") == 0) {
            return 0;
        }
        if (strcmp(line, "/heartbeat-off") == 0 || strcmp(line, "/heartbeat-on") == 0) {
            bool enabled = strcmp(line, "/heartbeat-on") == 0;
            if (set_heartbeat(timer, enabled) < 0 ||
                (enabled && send_text(fd, "PING\n") < 0)) {
                return -1;
            }
            puts(enabled ? "Heartbeat enabled." : "Heartbeat paused.");
            continue;
        }

        size_t length = strlen(line);
        if (length > CHAT_MESSAGE_MAX) {
            fprintf(stderr, "Message too long. Maximum is %d bytes.\n", CHAT_MESSAGE_MAX);
        } else if (length > 0) {
            char message[CHAT_MESSAGE_MAX + sizeof "MSG \n"];
            snprintf(message, sizeof message, "MSG %.*s\n", CHAT_MESSAGE_MAX, line);
            if (send_text(fd, message) == -1) {
                return -1;
            }
        }
    }
    return 1;
}

static int chat_loop(int fd, int epoll_fd, int timer)
{
    LineBuffer incoming = {0};
    LineBuffer keyboard = {0};
    if (watch(epoll_fd, fd) < 0 || watch(epoll_fd, timer) < 0 ||
        set_heartbeat(timer, true) < 0) {
        return -1;
    }
    if (watch(epoll_fd, STDIN_FILENO) < 0) {
        if (errno != EPERM) {
            return -1;
        }
        // 普通文件重定向时，直接从标准输入逐行读取。
        int result;
        do {
            result = handle_input(fd, timer, &keyboard);
        } while (result > 0);
        return result;
    }
    puts("[epoll] keyboard + socket + timer | /who  /history  /pool  /pin text  /notes  /quit");

    for (;;) {
        struct epoll_event events[3];
        int ready = epoll_wait(epoll_fd, events, 3, -1);
        if (ready == -1 && errno == EINTR) {
            continue;
        }
        if (ready == -1) {
            return -1;
        }
        for (int i = 0; i < ready; i++) {
            int source = events[i].data.fd;
            if (source == STDIN_FILENO) {
                int result = handle_input(fd, timer, &keyboard);
                if (result <= 0) {
                    return result;
                }
            } else if (source == timer) {
                uint64_t ticks;
                if (read(timer, &ticks, sizeof ticks) < 0) {
                    if (errno == EAGAIN || errno == EINTR) {
                        continue;
                    }
                    return -1;
                }
                if (send_text(fd, "PING\n") == -1) {
                    return -1;
                }
            } else {
                ssize_t received = read_into_buffer(fd, &incoming);
                if (received < 0) {
                    return -1;
                }
                if (received == 0) {
                    puts("Disconnected from server.");
                    return 0;
                }
                char line[CHAT_LINE_CAPACITY];
                while (next_line(&incoming, line)) {
                    puts(line);
                }
            }
        }
    }
}

int main(int argc, char *argv[])
{
    uint16_t port = CHAT_DEFAULT_PORT;
    if (argc < 2 || argc > 3 || !valid_name(argv[1]) ||
        (argc == 3 && !parse_port(argv[2], &port))) {
        fprintf(stderr, "Usage: %s nickname [port]\n", argv[0]);
        fprintf(stderr, "Nickname: 1 to %d letters, digits, _ or -.\n", CHAT_NAME_MAX);
        return EXIT_FAILURE;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) {
        perror("socket");
        return EXIT_FAILURE;
    }

    const struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    if (set_send_timeout(fd) == -1 ||
        connect(fd, (const struct sockaddr *)&address, sizeof address) == -1) {
        perror("connect");
        close(fd);
        return EXIT_FAILURE;
    }

    char greeting[CHAT_NAME_MAX + sizeof "NAME \n"];
    snprintf(greeting, sizeof greeting, "NAME %s\n", argv[1]);
    if (send_text(fd, greeting) == -1) {
        perror("send nickname");
        close(fd);
        return EXIT_FAILURE;
    }
    int epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    int timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    int result = -1;
    if (epoll_fd >= 0 && timer >= 0) {
        result = chat_loop(fd, epoll_fd, timer);
    }
    if (result < 0) {
        perror("chat");
    }
    if (timer >= 0) {
        close(timer);
    }
    if (epoll_fd >= 0) {
        close(epoll_fd);
    }
    close(fd);
    return result < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
