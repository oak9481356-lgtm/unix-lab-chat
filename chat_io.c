#include "chat_io.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

bool parse_port(const char *text, uint16_t *port)
{
    char *end;
    long value = strtol(text, &end, 10);

    if (end == text || *end != '\0' || value < 1 || value > 65535) {
        return false;
    }

    *port = (uint16_t)value;
    return true;
}

bool valid_name(const char *name)
{
    const char *allowed =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
    size_t length = strlen(name);
    return length >= 1 && length <= CHAT_NAME_MAX &&
           strspn(name, allowed) == length;
}

int64_t monotonic_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) {
        abort();
    }
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int set_send_timeout(int fd)
{
    const struct timeval timeout = {.tv_sec = 1, .tv_usec = 0};
    return setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
}

int send_text(int fd, const char *text)
{
    size_t left = strlen(text);

    // 每次按 send 实际写入的字节数推进指针。
    while (left > 0) {
        ssize_t written = send(fd, text, left, 0);
        if (written == -1 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return -1;
        }
        text += written;
        left -= (size_t)written;
    }
    return 0;
}

ssize_t read_into_buffer(int fd, LineBuffer *buffer)
{
    if (buffer->used == sizeof buffer->data) {
        errno = EMSGSIZE;
        return -1;
    }

    char *start = buffer->data + buffer->used;
    ssize_t received;
    do {
        received = read(fd, start, sizeof buffer->data - buffer->used);
    } while (received == -1 && errno == EINTR);

    if (received > 0) {
        if (memchr(start, '\0', (size_t)received) != NULL) {
            errno = EINVAL;
            return -1;
        }
        buffer->used += (size_t)received;
    }
    return received;
}

bool next_line(LineBuffer *buffer, char line[CHAT_LINE_CAPACITY])
{
    // 以换行符划分消息，保留缓冲区中尚未处理的字节。
    const char *newline = memchr(buffer->data, '\n', buffer->used);
    if (newline == NULL) {
        return false;
    }

    size_t length = (size_t)(newline - buffer->data);
    size_t consumed = length + 1;
    if (length > 0 && buffer->data[length - 1] == '\r') {
        length--;
    }
    memcpy(line, buffer->data, length);
    line[length] = '\0';
    buffer->used -= consumed;
    memmove(buffer->data, buffer->data + consumed, buffer->used);
    return true;
}
