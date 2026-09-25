#include "handler.h"
#include "broker.h"
#include "subscriber.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------------------------------------------------------------------------
 * Global client registry (populated by main.c)
 * --------------------------------------------------------------------------- */

#define MAX_TRACKED_CLIENTS 4096

typedef struct {
    conn_t  *conns[MAX_TRACKED_CLIENTS];
    int      count;
} client_registry_t;

extern client_registry_t g_clients;

/* ---------------------------------------------------------------------------
 * JSON helpers
 * --------------------------------------------------------------------------- */

#define JBUF_SIZE (65536)

/* ---------------------------------------------------------------------------
 * GET /health
 * --------------------------------------------------------------------------- */

void handler_health(conn_t *c, const http_req_t *req) {
    (void)req;
    http_respond_json(c, 200, "{\"status\":\"ok\"}");
}

/* ---------------------------------------------------------------------------
 * GET /stats
 * --------------------------------------------------------------------------- */

void handler_stats(conn_t *c, const http_req_t *req) {
    (void)req;

    char buf[JBUF_SIZE];
    int64_t uptime_ms = now_ms() - g_broker.start_time_ms;

    snprintf(buf, sizeof(buf),
             "{"
             "\"uptime_ms\":%lld,"
             "\"active_connections\":%llu,"
             "\"total_published\":%llu,"
             "\"total_delivered\":%llu,"
             "\"total_dropped\":%llu,"
             "\"topic_count\":%zu"
             "}",
             (long long)uptime_ms,
             (unsigned long long)g_broker.active_connections,
             (unsigned long long)g_broker.total_published,
             (unsigned long long)g_broker.total_delivered,
             (unsigned long long)g_broker.total_dropped,
             g_broker.topics.count);

    http_respond_json(c, 200, buf);
}

/* ---------------------------------------------------------------------------
 * GET /topics
 * --------------------------------------------------------------------------- */

typedef struct {
    char  *buf;
    size_t pos;
    size_t cap;
    int    first;
} json_arr_ctx_t;

static void topic_to_json_summary(const char *name, topic_t *t, void *ud) {
    json_arr_ctx_t *ctx = (json_arr_ctx_t *)ud;
    if (!ctx->first) {
        ctx->buf[ctx->pos++] = ',';
    }
    ctx->first = 0;

    char tmp[512];
    size_t sub_count = t->subscribers.count;
    snprintf(tmp, sizeof(tmp),
             "{\"name\":\"%s\","
             "\"subscriber_count\":%zu,"
             "\"retained_count\":%d,"
             "\"total_published\":%llu}",
             name,
             sub_count,
             t->ring_count,
             (unsigned long long)t->total_published);

    size_t tlen = strlen(tmp);
    if (ctx->pos + tlen + 2 < ctx->cap) {
        memcpy(ctx->buf + ctx->pos, tmp, tlen);
        ctx->pos += tlen;
    }
    (void)name;
}

void handler_topics_list(conn_t *c, const http_req_t *req) {
    (void)req;
    char *buf = malloc(JBUF_SIZE);
    if (!buf) { http_respond_str(c, 500, "out of memory"); return; }

    json_arr_ctx_t ctx;
    ctx.buf   = buf;
    ctx.pos   = 0;
    ctx.cap   = JBUF_SIZE;
    ctx.first = 1;

    buf[ctx.pos++] = '[';
    broker_foreach_topic(&g_broker, topic_to_json_summary, &ctx);
    buf[ctx.pos++] = ']';
    buf[ctx.pos]   = '\0';

    http_respond_json(c, 200, buf);
    free(buf);
}

/* ---------------------------------------------------------------------------
 * GET /topics/{topic}
 * --------------------------------------------------------------------------- */

void handler_topic_detail(conn_t *c, const http_req_t *req,
                           const char *topic_name) {
    (void)req;
    topic_t *t = broker_get_topic(&g_broker, topic_name);

    char *buf = malloc(JBUF_SIZE);
    if (!buf) { http_respond_str(c, 500, "out of memory"); return; }

    pthread_mutex_lock(&t->lock);

    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, JBUF_SIZE - pos,
             "{"
             "\"name\":\"%s\","
             "\"subscriber_count\":%zu,"
             "\"retained_count\":%d,"
             "\"total_published\":%llu,"
             "\"total_delivered\":%llu,"
             "\"total_dropped\":%llu,"
             "\"last_published_ms\":%lld,"
             "\"subscribers\":[",
             topic_name,
             t->subscribers.count,
             t->ring_count,
             (unsigned long long)t->total_published,
             (unsigned long long)t->total_delivered,
             (unsigned long long)t->total_dropped,
             (long long)t->last_published_ms);

    int first = 1;
    ll_node_t *n = t->subscribers.head;
    while (n && pos + 128 < JBUF_SIZE) {
        subscriber_t *sub = (subscriber_t *)n->data;
        if (!first) buf[pos++] = ',';
        first = 0;
        buf[pos++] = '"';
        if (sub->conn && sub->conn->client_id[0]) {
            size_t cl = strlen(sub->conn->client_id);
            if (pos + cl + 2 < JBUF_SIZE) {
                memcpy(buf + pos, sub->conn->client_id, cl);
                pos += cl;
            }
        }
        buf[pos++] = '"';
        n = n->next;
    }

    if (pos + 64 < JBUF_SIZE) {
        pos += (size_t)snprintf(buf + pos, JBUF_SIZE - pos,
                 "],\"retained\":[");
    }

    first = 1;
    for (int i = 0; i < t->ring_count && pos + 256 < JBUF_SIZE; i++) {
        thorn_msg_t *msg = topic_ring_get(t, i);
        if (!msg) continue;
        if (!first) buf[pos++] = ',';
        first = 0;
        pos += (size_t)snprintf(buf + pos, JBUF_SIZE - pos,
                 "{\"seq\":%llu,\"ts_ms\":%lld,\"len\":%zu}",
                 (unsigned long long)msg->seq,
                 (long long)msg->timestamp_ms,
                 msg->payload_len);
    }

    if (pos + 8 < JBUF_SIZE) {
        pos += (size_t)snprintf(buf + pos, JBUF_SIZE - pos, "]}");
    }
    buf[pos] = '\0';

    pthread_mutex_unlock(&t->lock);

    http_respond_json(c, 200, buf);
    free(buf);
}

/* ---------------------------------------------------------------------------
 * DELETE /topics/{topic}
 * --------------------------------------------------------------------------- */

void handler_topic_delete(conn_t *c, const http_req_t *req,
                           const char *topic_name) {
    if (!http_require_management_auth(c, req)) return;
    int r = broker_clear_retained(&g_broker, topic_name);
    if (r == 0) {
        http_respond_json(c, 200, "{\"cleared\":true}");
    } else {
        http_respond_str(c, 404, "topic not found");
    }
}

/* ---------------------------------------------------------------------------
 * POST /topics/{topic}/clear
 * --------------------------------------------------------------------------- */

void handler_topic_clear(conn_t *c, const http_req_t *req,
                          const char *topic_name) {
    (void)req;
    topic_t *t = broker_get_topic(&g_broker, topic_name);
    if (!t) {
        http_respond_str(c, 404, "topic not found");
        return;
    }
    broker_clear_retained(&g_broker, topic_name);
    http_respond_json(c, 200, "{\"cleared\":true}");
}

/* ---------------------------------------------------------------------------
 * GET /clients
 * --------------------------------------------------------------------------- */

void handler_clients_list(conn_t *c, const http_req_t *req) {
    (void)req;
    char *buf = malloc(JBUF_SIZE);
    if (!buf) { http_respond_str(c, 500, "out of memory"); return; }

    size_t pos = 0;
    buf[pos++] = '[';
    int first = 1;

    for (int i = 0; i < g_clients.count && pos + 256 < JBUF_SIZE; i++) {
        conn_t *cl = g_clients.conns[i];
        if (!cl || cl->type != CONN_TYPE_BROKER) continue;
        if (!first) buf[pos++] = ',';
        first = 0;

        int64_t connected_ms = now_ms() - cl->connected_at_ms;
        pos += (size_t)snprintf(buf + pos, JBUF_SIZE - pos,
                 "{\"client_id\":\"%s\","
                 "\"fd\":%d,"
                 "\"authed\":%s,"
                 "\"subscription_count\":%zu,"
                 "\"msgs_received\":%llu,"
                 "\"msgs_sent\":%llu,"
                 "\"msgs_dropped\":%llu,"
                 "\"connected_ms\":%lld}",
                 cl->client_id[0] ? cl->client_id : "(pending)",
                 cl->fd,
                 cl->authed ? "true" : "false",
                 cl->subscriptions.count,
                 (unsigned long long)cl->msgs_received,
                 (unsigned long long)cl->msgs_sent,
                 (unsigned long long)cl->msgs_dropped,
                 (long long)connected_ms);
    }

    if (pos + 4 < JBUF_SIZE) buf[pos++] = ']';
    buf[pos] = '\0';

    http_respond_json(c, 200, buf);
    free(buf);
}

/* ---------------------------------------------------------------------------
 * DELETE /clients/{id}
 * --------------------------------------------------------------------------- */

void handler_client_disconnect(conn_t *c, const http_req_t *req,
                                const char *client_id) {
    if (!http_require_management_auth(c, req)) return;
    for (int i = 0; i < g_clients.count; i++) {
        conn_t *cl = g_clients.conns[i];
        if (!cl) continue;
        if (strcmp(cl->client_id, client_id) == 0) {
            cl->state = CONN_STATE_CLOSING;
            http_respond_json(c, 200, "{\"disconnected\":true}");
            return;
        }
    }
    http_respond_str(c, 404, "client not found");
}
