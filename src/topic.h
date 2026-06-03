#ifndef THORN_TOPIC_H
#define THORN_TOPIC_H

#include "util.h"
#include <stdint.h>
#include <pthread.h>

#define TOPIC_RING_DEFAULT 1000
#define TOPIC_NAME_MAX     256

/* A single message in the ring buffer */
typedef struct thorn_msg {
    char        *topic;
    char        *payload;
    size_t       payload_len;
    int64_t      timestamp_ms;
    int64_t      ttl_ms;       /* 0 = no TTL */
    uint64_t     seq;          /* monotonically increasing */
} thorn_msg_t;

/* Per-topic ring buffer + subscriber list */
typedef struct topic {
    char        name[TOPIC_NAME_MAX];
    pthread_mutex_t lock;

    /* Ring buffer */
    thorn_msg_t **ring;
    int          ring_size;      /* capacity */
    int          ring_head;      /* index of oldest message */
    int          ring_tail;      /* index of next write slot */
    int          ring_count;     /* current fill */

    /* Stats */
    uint64_t     total_published;
    uint64_t     total_delivered;
    uint64_t     total_dropped;
    int64_t      last_published_ms;
    int64_t      msg_rate_1s;    /* rough 1-second rate, updated on publish */
    int64_t      ttl_seconds;    /* topic-level TTL, 0 = no TTL */

    /* Subscriber list (ll_t of subscriber_t*) */
    ll_t         subscribers;

    /* Back-pointer for next-topic iteration via hash table */
} topic_t;

topic_t *topic_create(const char *name, int ring_size);
void     topic_destroy(topic_t *t);

/* Ring buffer operations (caller must hold topic lock) */
int             topic_ring_push(topic_t *t, thorn_msg_t *msg);
thorn_msg_t    *topic_ring_get(topic_t *t, int offset); /* offset from head */
int             topic_ring_count(topic_t *t);
void            topic_ring_evict_expired(topic_t *t);

thorn_msg_t    *msg_create(const char *topic, const char *payload,
                           size_t payload_len, int64_t ttl_ms);
void            msg_free(thorn_msg_t *msg);

#endif /* THORN_TOPIC_H */
