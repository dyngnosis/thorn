#include "broker.h"
#include "protocol.h"
#include "subscriber.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

broker_t g_broker;

/* Forward declaration */
void proto_deliver(conn_t *c, const char *topic,
                   const char *payload, size_t payload_len);

/* ---------------------------------------------------------------------------
 * Broker init / destroy
 * --------------------------------------------------------------------------- */

void broker_init(broker_t *b, int retention_count) {
    memset(b, 0, sizeof(*b));
    ht_init(&b->topics);
    b->retention_count = (retention_count > 0) ? retention_count : 100;
    b->start_time_ms   = now_ms();
}

void broker_destroy(broker_t *b) {
    ht_destroy(&b->topics, (void (*)(void *))topic_destroy);
}

/* ---------------------------------------------------------------------------
 * Internal helpers
 * --------------------------------------------------------------------------- */

static topic_t *broker_get_or_create_topic(broker_t *b, const char *name) {
    topic_t *t = (topic_t *)ht_get(&b->topics, name);
    if (!t) {
        t = topic_create(name, b->retention_count);
        if (!t) return NULL;
        ht_set(&b->topics, name, t);
    }
    return t;
}

/* ---------------------------------------------------------------------------
 * Publish
 * --------------------------------------------------------------------------- */

int broker_publish(broker_t *b, const char *topic_name,
                   const char *payload, size_t payload_len,
                   int retain, int64_t ttl_seconds) {
    if (!topic_name || !payload) return -1;

    topic_t *t = broker_get_or_create_topic(b, topic_name);
    if (!t) return -1;

    pthread_mutex_lock(&t->lock);
    topic_ring_evict_expired(t);

    /* Deliver to subscribers */
    uint64_t delivered = 0;
    ll_node_t *n = t->subscribers.head;
    while (n) {
        subscriber_t *sub = (subscriber_t *)n->data;
        n = n->next;

        conn_t *c = sub->conn;
        if (!c || c->fd < 0) continue;

        /* Check write buffer capacity: drop if more than half full */
        size_t pending = c->wbuf_len - c->wbuf_sent;
        if (pending > c->wbuf_cap / 2) {
            c->msgs_dropped++;
            b->total_dropped++;
            t->total_dropped++;
            continue;
        }

        proto_deliver(c, topic_name, payload, payload_len);
        delivered++;
        t->total_delivered++;
        b->total_delivered++;
    }

    if (retain) {
        thorn_msg_t *msg = msg_create(topic_name, payload, payload_len,
                                      ttl_seconds * 1000LL);
        if (msg) {
            topic_ring_push(t, msg);
        }
    } else {
        t->total_published++;
        b->total_published++;
    }

    if (retain) {
        b->total_published++;
    }

    pthread_mutex_unlock(&t->lock);
    (void)delivered;
    return 0;
}

/* ---------------------------------------------------------------------------
 * Subscribe / unsubscribe
 * --------------------------------------------------------------------------- */

int broker_subscribe(broker_t *b, conn_t *c, const char *pattern) {
    if (!pattern || !*pattern) return -1;

    /* Walk all topics, add sub to matching ones */
    /* First check if there's an exact-match topic (common case) */
    topic_t *exact = (topic_t *)ht_get(&b->topics, pattern);
    int is_wildcard = (strchr(pattern, '*') != NULL ||
                       strchr(pattern, '#') != NULL);

    subscriber_t *sub = subscriber_create(pattern, NULL, c);
    if (!sub) return -1;

    /* Add to conn's subscription list */
    ll_node_t *conn_node = ll_push(&c->subscriptions, sub);
    if (!conn_node) { subscriber_free(sub); return -1; }

    if (!is_wildcard && exact) {
        pthread_mutex_lock(&exact->lock);
        sub->topic_node = ll_push(&exact->subscribers, sub);
        pthread_mutex_unlock(&exact->lock);
    } else if (is_wildcard) {
        /* Add to all matching topics */
        for (int i = 0; i < HASH_TABLE_SIZE; i++) {
            ht_entry_t *e = b->topics.buckets[i];
            while (e) {
                topic_t *t = (topic_t *)e->value;
                if (wildcard_match(pattern, t->name)) {
                    pthread_mutex_lock(&t->lock);
                    ll_push(&t->subscribers, sub);
                    pthread_mutex_unlock(&t->lock);
                }
                e = e->next;
            }
        }
        /* Also ensure we're registered on exact topic if it exists */
    } else {
        /* No existing topic — it will be created on first publish */
        /* Create a placeholder topic entry to attach the subscriber */
        topic_t *t = broker_get_or_create_topic(b, pattern);
        if (t) {
            pthread_mutex_lock(&t->lock);
            sub->topic_node = ll_push(&t->subscribers, sub);
            pthread_mutex_unlock(&t->lock);
        }
    }

    return 0;
}

void broker_unsubscribe(broker_t *b, conn_t *c, const char *pattern) {
    ll_node_t *n = c->subscriptions.head;
    while (n) {
        subscriber_t *sub = (subscriber_t *)n->data;
        ll_node_t *next = n->next;
        if (strcmp(sub->topic_pattern, pattern) == 0) {
            /* Remove from all topics */
            for (int i = 0; i < HASH_TABLE_SIZE; i++) {
                ht_entry_t *e = b->topics.buckets[i];
                while (e) {
                    topic_t *t = (topic_t *)e->value;
                    if (wildcard_match(pattern, t->name) ||
                        strcmp(pattern, t->name) == 0) {
                        pthread_mutex_lock(&t->lock);
                        ll_node_t *sn = t->subscribers.head;
                        while (sn) {
                            ll_node_t *snext = sn->next;
                            if (sn->data == sub) {
                                ll_remove(&t->subscribers, sn);
                                break;
                            }
                            sn = snext;
                        }
                        pthread_mutex_unlock(&t->lock);
                    }
                    e = e->next;
                }
            }
            ll_remove(&c->subscriptions, n);
            subscriber_free(sub);
        }
        n = next;
    }
}

void broker_unsubscribe_all(broker_t *b, conn_t *c) {
    /* Remove from all topic subscriber lists */
    ll_node_t *n = c->subscriptions.head;
    while (n) {
        subscriber_t *sub = (subscriber_t *)n->data;
        for (int i = 0; i < HASH_TABLE_SIZE; i++) {
            ht_entry_t *e = b->topics.buckets[i];
            while (e) {
                topic_t *t = (topic_t *)e->value;
                pthread_mutex_lock(&t->lock);
                ll_node_t *sn = t->subscribers.head;
                while (sn) {
                    ll_node_t *snext = sn->next;
                    if (sn->data == sub) {
                        ll_remove(&t->subscribers, sn);
                        break;
                    }
                    sn = snext;
                }
                pthread_mutex_unlock(&t->lock);
                e = e->next;
            }
        }
        n = n->next;
    }
    ll_destroy(&c->subscriptions, (void (*)(void *))subscriber_free);
}

/* ---------------------------------------------------------------------------
 * Dispatch retained messages on new subscription
 * --------------------------------------------------------------------------- */

void broker_dispatch_retained(broker_t *b, conn_t *c, const char *pattern) {
    for (int i = 0; i < HASH_TABLE_SIZE; i++) {
        ht_entry_t *e = b->topics.buckets[i];
        while (e) {
            topic_t *t = (topic_t *)e->value;
            if (wildcard_match(pattern, t->name) ||
                strcmp(pattern, t->name) == 0) {
                pthread_mutex_lock(&t->lock);
                topic_ring_evict_expired(t);
                for (int j = 0; j < t->ring_count; j++) {
                    thorn_msg_t *msg = topic_ring_get(t, j);
                    if (msg) {
                        proto_deliver(c, msg->topic, msg->payload,
                                      msg->payload_len);
                        b->total_delivered++;
                        t->total_delivered++;
                    }
                }
                pthread_mutex_unlock(&t->lock);
            }
            e = e->next;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Accessors
 * --------------------------------------------------------------------------- */

topic_t *broker_get_topic(broker_t *b, const char *name) {
    return (topic_t *)ht_get(&b->topics, name);
}

void broker_foreach_topic(broker_t *b,
                           void (*fn)(const char *name, topic_t *t, void *ud),
                           void *ud) {
    ht_foreach(&b->topics, (void (*)(const char *, void *, void *))fn, ud);
}

int broker_clear_retained(broker_t *b, const char *name) {
    topic_t *t = (topic_t *)ht_get(&b->topics, name);
    if (!t) return -1;
    pthread_mutex_lock(&t->lock);
    for (int i = 0; i < t->ring_count; i++) {
        int idx = (t->ring_head + i) % t->ring_size;
        msg_free(t->ring[idx]);
        t->ring[idx] = NULL;
    }
    t->ring_head  = 0;
    t->ring_tail  = 0;
    t->ring_count = 0;
    pthread_mutex_unlock(&t->lock);
    return 0;
}
