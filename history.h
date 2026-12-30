#ifndef HISTORY_H
#define HISTORY_H

#include "chat_io.h"

#define HISTORY_LIMIT 10

typedef struct {
    char text[HISTORY_LIMIT * CHAT_LINE_CAPACITY + 1];
} History;

int history_init(void);
int history_append(const char *message);
int history_read(History *result);

#endif
