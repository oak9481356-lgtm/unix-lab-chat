#ifndef CHAT_IO_H
#define CHAT_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define CHAT_DEFAULT_PORT 9000
#define CHAT_NAME_MAX 16
#define CHAT_MESSAGE_MAX 500
#define CHAT_LINE_CAPACITY 1024
#define CHAT_HEARTBEAT_INTERVAL_MS 3000
#define CHAT_HEARTBEAT_TIMEOUT_MS 12000

typedef struct {
    char data[CHAT_LINE_CAPACITY];
    size_t used;
} LineBuffer;

bool parse_port(const char *text, uint16_t *port);
bool valid_name(const char *name);
int64_t monotonic_ms(void);
int set_send_timeout(int fd);
int send_text(int fd, const char *text);
ssize_t read_into_buffer(int fd, LineBuffer *buffer);
bool next_line(LineBuffer *buffer, char line[CHAT_LINE_CAPACITY]);

#endif
