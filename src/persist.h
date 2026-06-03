#ifndef THORN_PERSIST_H
#define THORN_PERSIST_H

#include "topic.h"
#include <stdio.h>

typedef struct {
    char   path[512];
    FILE  *fp;
    int    enabled;
} persist_t;

void persist_init(persist_t *p, const char *data_dir);
void persist_destroy(persist_t *p);
int  persist_write(persist_t *p, const thorn_msg_t *msg);
int  persist_replay(persist_t *p, const char *data_dir,
                    int (*on_msg)(const char *topic, const char *payload,
                                  size_t payload_len, int64_t ts_ms, void *ud),
                    void *userdata);

extern persist_t g_persist;

#endif /* THORN_PERSIST_H */
