#include "topic.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static uint64_t g_msg_seq = 0;

topic_t *topic_create(const char *name, int ring_size) {
    topic_t *t = calloc(1, sizeof(*t));
    if (!t) return NULL;

    snprintf(t->name, TOPIC_NAME_MAX, "%s", name);
    pthread_mutex_init(&t->lock, NULL);

    if (ring_size <= 0) ring_size = TOPIC_RING_DEFAULT;
    t->ring = calloc(ring_size, sizeof(thorn_msg_t *));
    if (!t->ring) { free(t); return NULL; }
    t->ring_size  = ring_size;
    t->ring_head  = 0;
    t->ring_tail  = 0;
    t->ring_count = 0;

    ll_init(&t->subscribers);
    return t;
}

void topic_destroy(topic_t *t) {
    if (!t) return;
    pthread_mutex_lock(&t->lock);
    for (int i = 0; i < t->ring_count; i++) {
        int idx = (t->ring_head + i) % t->ring_size;
        msg_free(t->ring[idx]);
    }
    free(t->ring);
    ll_destroy(&t->subscribers, NULL); /* subscribers freed separately */
    pthread_mutex_unlock(&t->lock);
    pthread_mutex_destroy(&t->lock);
    free(t);
}

/* Push message into ring buffer; evicts oldest if full.
 * Returns 0 on success. Caller must hold topic->lock. */
int topic_ring_push(topic_t *t, thorn_msg_t *msg) {
    if (t->ring_count == t->ring_size) {
        /* Drop oldest */
        int idx = t->ring_head;
        msg_free(t->ring[idx]);
        t->ring[idx] = NULL;
        t->ring_head = (t->ring_head + 1) % t->ring_size;
        t->ring_count--;
        t->total_dropped++;
    }
    t->ring[t->ring_tail] = msg;
    t->ring_tail = (t->ring_tail + 1) % t->ring_size;
    t->ring_count++;
    t->total_published++;
    t->last_published_ms = msg->timestamp_ms;
    return 0;
}

/* Get message at offset from head (0 = oldest). Returns NULL if out of range. */
thorn_msg_t *topic_ring_get(topic_t *t, int offset) {
    if (offset < 0 || offset >= t->ring_count) return NULL;
    int idx = (t->ring_head + offset) % t->ring_size;
    return t->ring[idx];
}

int topic_ring_count(topic_t *t) {
    return t->ring_count;
}

/* Evict messages older than their TTL. Caller must hold topic->lock. */
void topic_ring_evict_expired(topic_t *t) {
    int64_t now = now_ms();
    while (t->ring_count > 0) {
        thorn_msg_t *msg = t->ring[t->ring_head];
        int expired = 0;
        if (msg->ttl_ms > 0 && (now - msg->timestamp_ms) > msg->ttl_ms) {
            expired = 1;
        } else if (t->ttl_seconds > 0 &&
                   (now - msg->timestamp_ms) > t->ttl_seconds * 1000LL) {
            expired = 1;
        }
        if (!expired) break;
        msg_free(msg);
        t->ring[t->ring_head] = NULL;
        t->ring_head = (t->ring_head + 1) % t->ring_size;
        t->ring_count--;
    }
}

/* ---------------------------------------------------------------------------
 * Message allocation
 * --------------------------------------------------------------------------- */
thorn_msg_t *msg_create(const char *topic, const char *payload,
                        size_t payload_len, int64_t ttl_ms) {
    thorn_msg_t *m = calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->topic       = str_dup(topic);
    m->payload     = malloc(payload_len + 1);
    if (!m->topic || !m->payload) { msg_free(m); return NULL; }
    memcpy(m->payload, payload, payload_len);
    m->payload[payload_len] = '\0';
    m->payload_len    = payload_len;
    m->timestamp_ms   = now_ms();
    m->ttl_ms         = ttl_ms;
    m->seq            = __atomic_fetch_add(&g_msg_seq, 1, __ATOMIC_RELAXED);
    return m;
}

void msg_free(thorn_msg_t *m) {
    if (!m) return;
    free(m->topic);
    free(m->payload);
    free(m);
}
