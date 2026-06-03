#include "protocol.h"
#include "broker.h"
#include "subscriber.h"
#include "auth.h"
#include "util.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------------------------------------------------------------------------
 * Connection lifecycle
 * --------------------------------------------------------------------------- */

conn_t *conn_create(int fd, int type) {
    conn_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->fd   = fd;
    c->type = type;

    c->rbuf_cap = CONN_READ_BUF;
    c->rbuf     = malloc(c->rbuf_cap);
    if (!c->rbuf) { free(c); return NULL; }

    c->wbuf_cap = CONN_WRITE_BUF;
    c->wbuf     = malloc(c->wbuf_cap);
    if (!c->wbuf) { free(c->rbuf); free(c); return NULL; }

    ll_init(&c->subscriptions);
    c->connected_at_ms = now_ms();
    return c;
}

void conn_destroy(conn_t *c) {
    if (!c) return;
    if (c->fd >= 0) close(c->fd);
    free(c->rbuf);
    free(c->wbuf);
    /* subscriptions freed by broker_unsubscribe_all */
    free(c);
}

/* ---------------------------------------------------------------------------
 * Write helpers
 * --------------------------------------------------------------------------- */

static int conn_ensure_write_cap(conn_t *c, size_t needed) {
    size_t used = c->wbuf_len - c->wbuf_sent;
    size_t avail = c->wbuf_cap - c->wbuf_len;
    if (avail >= needed) return 0;

    /* Compact: slide unsent data to front */
    if (c->wbuf_sent > 0) {
        memmove(c->wbuf, c->wbuf + c->wbuf_sent, used);
        c->wbuf_len  = used;
        c->wbuf_sent = 0;
        avail = c->wbuf_cap - c->wbuf_len;
    }
    if (avail >= needed) return 0;

    /* Grow */
    size_t new_cap = c->wbuf_cap;
    while (new_cap - c->wbuf_len < needed) new_cap *= 2;
    char *nb = realloc(c->wbuf, new_cap);
    if (!nb) return -1;
    c->wbuf     = nb;
    c->wbuf_cap = new_cap;
    return 0;
}

int conn_write(conn_t *c, const char *data, size_t len) {
    if (!len) return 0;
    if (conn_ensure_write_cap(c, len) < 0) return -1;
    memcpy(c->wbuf + c->wbuf_len, data, len);
    c->wbuf_len += len;
    return 0;
}

int conn_write_str(conn_t *c, const char *s) {
    return conn_write(c, s, strlen(s));
}

int conn_writef(conn_t *c, const char *fmt, ...) {
    char tmp[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(tmp)) {
        /* Fallback: allocate */
        char *dyn = malloc((size_t)n + 1);
        if (!dyn) return -1;
        va_start(ap, fmt);
        vsnprintf(dyn, (size_t)n + 1, fmt, ap);
        va_end(ap);
        int r = conn_write(c, dyn, (size_t)n);
        free(dyn);
        return r;
    }
    return conn_write(c, tmp, (size_t)n);
}

int conn_flush(conn_t *c) {
    size_t pending = c->wbuf_len - c->wbuf_sent;
    if (!pending) return 0;

    ssize_t n = write(c->fd, c->wbuf + c->wbuf_sent, pending);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
    c->wbuf_sent += (size_t)n;
    c->msgs_sent++;
    if (c->wbuf_sent == c->wbuf_len) {
        c->wbuf_sent = c->wbuf_len = 0;
    }
    return (int)n;
}

/* ---------------------------------------------------------------------------
 * Protocol parser helpers
 * --------------------------------------------------------------------------- */

/* Returns pointer to first CRLF in buf[0..len), or NULL. */
static char *find_crlf(const char *buf, size_t len) {
    for (size_t i = 0; i + 1 < len; i++) {
        if (buf[i] == '\r' && buf[i+1] == '\n') return (char *)buf + i;
    }
    return NULL;
}

/* Tokenise a line in-place. Returns number of tokens found (up to max). */
static int tokenise(char *line, char **tokens, int max) {
    int n = 0;
    char *p = line;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        tokens[n++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) { *p++ = '\0'; }
    }
    return n;
}

/* ---------------------------------------------------------------------------
 * Command handlers
 * --------------------------------------------------------------------------- */

static void cmd_connect(conn_t *c, char **toks, int ntoks) {
    if (ntoks < 2) {
        conn_write_str(c, "-ERR CONNECT requires client_id\r\n");
        return;
    }

    const char *cid      = toks[1];
    const char *password = (ntoks >= 3) ? toks[2] : "";

    if (!auth_check(&g_auth, password)) {
        conn_write_str(c, "-ERR authentication failed\r\n");
        c->state = CONN_STATE_CLOSING;
        return;
    }

    snprintf(c->client_id, sizeof(c->client_id), "%s", cid);
    c->authed = 1;
    c->state  = CONN_STATE_AUTHED;
    conn_writef(c, "+OK connected as %s\r\n", c->client_id);
    LOG_INFO("client connected: %s (fd=%d)", c->client_id, c->fd);
}

static void cmd_pub(conn_t *c, char **toks, int ntoks,
                    const char *payload, size_t payload_len) {
    if (!c->authed) {
        conn_write_str(c, "-ERR not authenticated\r\n");
        return;
    }
    if (ntoks < 2) {
        conn_write_str(c, "-ERR PUB requires topic\r\n");
        return;
    }

    const char *topic_name = toks[1];
    int retain = 0;
    int64_t ttl_seconds = 0;

    for (int i = 2; i < ntoks; i++) {
        if (strcasecmp(toks[i], "retain") == 0) {
            retain = 1;
        } else {
            char *end;
            long v = strtol(toks[i], &end, 10);
            if (end != toks[i] && *end == '\0') {
                ttl_seconds = (int64_t)v;
            }
        }
    }

    int r = broker_publish(&g_broker, topic_name, payload, payload_len,
                           retain, ttl_seconds);
    if (r == 0) {
        conn_write_str(c, "+OK\r\n");
    } else {
        conn_write_str(c, "-ERR publish failed\r\n");
    }
}

static void cmd_sub(conn_t *c, char **toks, int ntoks) {
    if (!c->authed) {
        conn_write_str(c, "-ERR not authenticated\r\n");
        return;
    }
    if (ntoks < 2) {
        conn_write_str(c, "-ERR SUB requires topic pattern\r\n");
        return;
    }

    const char *pattern = toks[1];
    int r = broker_subscribe(&g_broker, c, pattern);
    if (r == 0) {
        conn_writef(c, "+OK subscribed %s\r\n", pattern);
        broker_dispatch_retained(&g_broker, c, pattern);
    } else {
        conn_write_str(c, "-ERR subscribe failed\r\n");
    }
}

static void cmd_unsub(conn_t *c, char **toks, int ntoks) {
    if (!c->authed) {
        conn_write_str(c, "-ERR not authenticated\r\n");
        return;
    }
    if (ntoks < 2) {
        conn_write_str(c, "-ERR UNSUB requires pattern\r\n");
        return;
    }
    broker_unsubscribe(&g_broker, c, toks[1]);
    conn_writef(c, "+OK unsubscribed %s\r\n", toks[1]);
}

static void cmd_list(conn_t *c) {
    if (!c->authed) {
        conn_write_str(c, "-ERR not authenticated\r\n");
        return;
    }
    conn_writef(c, "+LIST %zu\r\n", c->subscriptions.count);
    ll_node_t *n = c->subscriptions.head;
    while (n) {
        subscriber_t *sub = (subscriber_t *)n->data;
        conn_writef(c, "%s\r\n", sub->topic_pattern);
        n = n->next;
    }
}

/* ---------------------------------------------------------------------------
 * Main protocol state machine
 * --------------------------------------------------------------------------- */

/* State for multi-line PUB parsing */
typedef enum {
    PARSE_COMMAND,
    PARSE_PUB_LENGTH,
    PARSE_PUB_PAYLOAD
} parse_state_t;

/* Per-connection parse state */
typedef struct {
    parse_state_t  state;
    char           cmd_line[1024];
    int            cmd_ntoks;
    char          *cmd_toks[16];
    size_t         pub_expected;  /* expected payload bytes */
    char          *pub_payload;   /* accumulated payload buffer */
    size_t         pub_received;
} parse_ctx_t;

/* We stash parse_ctx_t* in a small per-conn sidecar.
 * Use wbuf_cap as a flag: we embed the pointer right after conn_t in a
 * wrapper. Simpler: keep a global FD-indexed array. */

#define MAX_CONNS 65536
static parse_ctx_t *g_parse_ctx[MAX_CONNS];

static parse_ctx_t *get_ctx(conn_t *c) {
    if (c->fd < 0 || c->fd >= MAX_CONNS) return NULL;
    if (!g_parse_ctx[c->fd]) {
        g_parse_ctx[c->fd] = calloc(1, sizeof(parse_ctx_t));
    }
    return g_parse_ctx[c->fd];
}

void proto_ctx_free(conn_t *c) {
    if (c->fd >= 0 && c->fd < MAX_CONNS) {
        if (g_parse_ctx[c->fd]) {
            free(g_parse_ctx[c->fd]->pub_payload);
            free(g_parse_ctx[c->fd]);
            g_parse_ctx[c->fd] = NULL;
        }
    }
}

int proto_process(conn_t *c) {
    parse_ctx_t *ctx = get_ctx(c);
    if (!ctx) return -1;

    while (c->rbuf_len > 0) {
        if (ctx->state == PARSE_COMMAND || ctx->state == PARSE_PUB_LENGTH) {
            char *crlf = find_crlf(c->rbuf, c->rbuf_len);
            if (!crlf) break; /* need more data */

            size_t line_len = (size_t)(crlf - c->rbuf);
            if (line_len >= sizeof(ctx->cmd_line)) {
                conn_write_str(c, "-ERR line too long\r\n");
                return -1;
            }

            memcpy(ctx->cmd_line, c->rbuf, line_len);
            ctx->cmd_line[line_len] = '\0';

            /* Consume line + CRLF */
            size_t consumed = line_len + 2;
            memmove(c->rbuf, c->rbuf + consumed, c->rbuf_len - consumed);
            c->rbuf_len -= consumed;

            if (ctx->state == PARSE_COMMAND) {
                ctx->cmd_ntoks = tokenise(ctx->cmd_line,
                                          ctx->cmd_toks,
                                          (int)(sizeof(ctx->cmd_toks)/sizeof(ctx->cmd_toks[0])));
                if (ctx->cmd_ntoks == 0) continue;

                const char *cmd = ctx->cmd_toks[0];

                if (strcasecmp(cmd, "CONNECT") == 0) {
                    cmd_connect(c, ctx->cmd_toks, ctx->cmd_ntoks);
                } else if (strcasecmp(cmd, "PUB") == 0) {
                    /* Next line is the payload length */
                    ctx->state = PARSE_PUB_LENGTH;
                } else if (strcasecmp(cmd, "SUB") == 0) {
                    cmd_sub(c, ctx->cmd_toks, ctx->cmd_ntoks);
                } else if (strcasecmp(cmd, "UNSUB") == 0) {
                    cmd_unsub(c, ctx->cmd_toks, ctx->cmd_ntoks);
                } else if (strcasecmp(cmd, "PING") == 0) {
                    conn_write_str(c, "PONG\r\n");
                } else if (strcasecmp(cmd, "LIST") == 0) {
                    cmd_list(c);
                } else if (strcasecmp(cmd, "DISCONNECT") == 0) {
                    conn_write_str(c, "+OK goodbye\r\n");
                    c->state = CONN_STATE_CLOSING;
                    return -1;
                } else {
                    conn_writef(c, "-ERR unknown command: %s\r\n", cmd);
                }
            } else {
                /* PARSE_PUB_LENGTH: parse length line */
                char *end;
                long len = strtol(ctx->cmd_line, &end, 10);
                if (end == ctx->cmd_line || len < 0 ||
                    (size_t)len > MAX_PAYLOAD_SIZE) {
                    conn_write_str(c, "-ERR invalid payload length\r\n");
                    ctx->state = PARSE_COMMAND;
                    continue;
                }
                ctx->pub_expected = (size_t)len;
                ctx->pub_received = 0;
                free(ctx->pub_payload);
                ctx->pub_payload = malloc(ctx->pub_expected + 1);
                if (!ctx->pub_payload) {
                    conn_write_str(c, "-ERR out of memory\r\n");
                    ctx->state = PARSE_COMMAND;
                    continue;
                }
                ctx->state = PARSE_PUB_PAYLOAD;
            }

        } else if (ctx->state == PARSE_PUB_PAYLOAD) {
            size_t need = ctx->pub_expected - ctx->pub_received;
            size_t take = (c->rbuf_len < need) ? c->rbuf_len : need;
            memcpy(ctx->pub_payload + ctx->pub_received, c->rbuf, take);
            ctx->pub_received += take;
            memmove(c->rbuf, c->rbuf + take, c->rbuf_len - take);
            c->rbuf_len -= take;

            if (ctx->pub_received < ctx->pub_expected) break;

            /* Consume trailing CRLF if present */
            if (c->rbuf_len >= 2 &&
                c->rbuf[0] == '\r' && c->rbuf[1] == '\n') {
                memmove(c->rbuf, c->rbuf + 2, c->rbuf_len - 2);
                c->rbuf_len -= 2;
            }

            ctx->pub_payload[ctx->pub_expected] = '\0';
            c->msgs_received++;
            cmd_pub(c, ctx->cmd_toks, ctx->cmd_ntoks,
                    ctx->pub_payload, ctx->pub_expected);
            free(ctx->pub_payload);
            ctx->pub_payload  = NULL;
            ctx->pub_expected = 0;
            ctx->pub_received = 0;
            ctx->state        = PARSE_COMMAND;
        }
    }

    if (c->state == CONN_STATE_CLOSING) return -1;
    return 0;
}

void proto_on_writable(conn_t *c) {
    conn_flush(c);
}

/* Deliver a message to a subscriber connection */
void proto_deliver(conn_t *c, const char *topic,
                   const char *payload, size_t payload_len) {
    conn_writef(c, "MSG %s\r\n%zu\r\n", topic, payload_len);
    conn_write(c, payload, payload_len);
    conn_write_str(c, "\r\n");
    c->msgs_sent++;
}
