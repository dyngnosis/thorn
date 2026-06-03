#ifndef THORN_PROTOCOL_H
#define THORN_PROTOCOL_H

#include "util.h"
#include <stddef.h>
#include <stdint.h>

#define CONN_TYPE_BROKER 1
#define CONN_TYPE_HTTP   2

#define CONN_STATE_CONNECTED   0
#define CONN_STATE_AUTHED      1
#define CONN_STATE_CLOSING     2

#define CONN_READ_BUF   65536
#define CONN_WRITE_BUF  131072

/* Maximum payload size: 1 MiB */
#define MAX_PAYLOAD_SIZE (1 * 1024 * 1024)

struct broker_t;

/* Per-connection structure shared by broker and HTTP handlers */
typedef struct conn {
    int          fd;
    int          type;          /* CONN_TYPE_BROKER or CONN_TYPE_HTTP */
    int          state;

    /* Read buffer (flat, dynamic) */
    char        *rbuf;
    size_t       rbuf_len;
    size_t       rbuf_cap;

    /* Write buffer (flat, dynamic) */
    char        *wbuf;
    size_t       wbuf_len;
    size_t       wbuf_cap;
    size_t       wbuf_sent;    /* bytes already flushed */

    /* Broker-specific */
    char         client_id[128];
    int          authed;
    ll_t         subscriptions; /* list of subscriber_t* */

    /* Stats */
    uint64_t     msgs_received;
    uint64_t     msgs_sent;
    uint64_t     msgs_dropped;
    int64_t      connected_at_ms;
} conn_t;

conn_t *conn_create(int fd, int type);
void    conn_destroy(conn_t *c);

/* Append data to connection write buffer */
int  conn_write(conn_t *c, const char *data, size_t len);
int  conn_write_str(conn_t *c, const char *s);
int  conn_writef(conn_t *c, const char *fmt, ...);

/* Flush pending write buffer to fd; returns bytes written or -1 on error. */
int  conn_flush(conn_t *c);

/* Process inbound data for broker connections.
 * Returns 0 to continue, -1 to close connection. */
int  proto_process(conn_t *c);

/* Called when a new broker connection's write buffer has space */
void proto_on_writable(conn_t *c);

#endif /* THORN_PROTOCOL_H */
