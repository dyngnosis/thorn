#ifndef THORN_BROKER_H
#define THORN_BROKER_H

#include "topic.h"
#include "util.h"
#include <stdint.h>
#include <stddef.h>

/* Forward declarations */
struct conn;

typedef struct {
    ht_t         topics;           /* topic_name -> topic_t* */
    int          retention_count;  /* max retained msgs per topic */

    /* Global stats */
    uint64_t     total_published;
    uint64_t     total_delivered;
    uint64_t     total_dropped;
    uint64_t     active_connections;
    int64_t      start_time_ms;
} broker_t;

extern broker_t g_broker;

void broker_init(broker_t *b, int retention_count);
void broker_destroy(broker_t *b);

/* Publish a message to a topic.
 * If retain != 0 the message is stored in the topic ring buffer.
 * ttl_seconds == 0 means no expiry.
 * Returns 0 on success. */
int broker_publish(broker_t *b, const char *topic_name,
                   const char *payload, size_t payload_len,
                   int retain, int64_t ttl_seconds);

/* Subscribe conn to a topic pattern. */
int broker_subscribe(broker_t *b, struct conn *c, const char *pattern);

/* Unsubscribe conn from a pattern. */
void broker_unsubscribe(broker_t *b, struct conn *c, const char *pattern);

/* Remove all subscriptions for conn (called on disconnect). */
void broker_unsubscribe_all(broker_t *b, struct conn *c);

/* Deliver all retained messages for matching topics to conn. */
void broker_dispatch_retained(broker_t *b, struct conn *c, const char *pattern);

/* Retrieve a topic by name (NULL if not found). */
topic_t *broker_get_topic(broker_t *b, const char *name);

/* Iterate all topics (calls fn for each) */
void broker_foreach_topic(broker_t *b,
                           void (*fn)(const char *name, topic_t *t, void *ud),
                           void *ud);

/* Clear retained messages for a topic. Returns 0 on success, -1 if not found. */
int broker_clear_retained(broker_t *b, const char *name);

#endif /* THORN_BROKER_H */
