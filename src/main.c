#include "net.h"
#include "protocol.h"
#include "broker.h"
#include "auth.h"
#include "persist.h"
#include "util.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

/* ---------------------------------------------------------------------------
 * Global client registry (used by handler.c)
 * --------------------------------------------------------------------------- */

#define MAX_TRACKED_CLIENTS 4096
#define MAX_EVENTS          512

typedef struct {
    conn_t  *conns[MAX_TRACKED_CLIENTS];
    int      count;
} client_registry_t;

client_registry_t g_clients;

/* ---------------------------------------------------------------------------
 * Globals
 * ---------------------------------------------------------------------------*/

static volatile int g_running = 1;
static int g_epfd  = -1;

/* Listener tag: we use a special sentinel value in epoll ptr to identify
 * listener fds vs connection fds */
#define PTR_BROKER_LISTEN ((conn_t *)0x1)
#define PTR_HTTP_LISTEN   ((conn_t *)0x2)

static int g_broker_listen_fd = -1;
static int g_http_listen_fd   = -1;

/* ---------------------------------------------------------------------------
 * Config
 * --------------------------------------------------------------------------- */

typedef struct {
    int   proto_port;
    int   mgmt_port;
    int   retention_count;
    char  snapshot_dir[512];
    char  auth_file[512];
} config_t;

static config_t g_cfg = {
    .proto_port      = 4006,
    .mgmt_port       = 4007,
    .retention_count = 100,
    .snapshot_dir    = "",
    .auth_file       = ""
};

/* ---------------------------------------------------------------------------
 * Signal handlers
 * --------------------------------------------------------------------------- */

static void sig_handler(int sig) {
    if (sig == SIGTERM || sig == SIGINT) {
        g_running = 0;
    } else if (sig == SIGHUP) {
        LOG_INFO("SIGHUP: reloading auth file");
        /* Re-read auth file on SIGHUP if configured */
        if (g_cfg.auth_file[0]) {
            FILE *fp = fopen(g_cfg.auth_file, "r");
            if (fp) {
                auth_destroy(&g_auth);
                auth_init(&g_auth, 1);
                char line[256];
                while (fgets(line, sizeof(line), fp)) {
                    str_trim(line);
                    if (!line[0] || line[0] == '#') continue;
                    /* Format: client_id:password */
                    char *colon = strchr(line, ':');
                    if (colon) {
                        /* Store the password as-is (token-based) */
                        auth_add_token(&g_auth, colon + 1);
                    }
                }
                fclose(fp);
                LOG_INFO("auth file reloaded");
            }
        }
    }
}

/* ---------------------------------------------------------------------------
 * Client registry
 * --------------------------------------------------------------------------- */

static void registry_add(conn_t *c) {
    if (g_clients.count < MAX_TRACKED_CLIENTS) {
        for (int i = 0; i < MAX_TRACKED_CLIENTS; i++) {
            if (!g_clients.conns[i]) {
                g_clients.conns[i] = c;
                if (i >= g_clients.count) g_clients.count = i + 1;
                return;
            }
        }
    }
}

static void registry_remove(conn_t *c) {
    for (int i = 0; i < g_clients.count; i++) {
        if (g_clients.conns[i] == c) {
            g_clients.conns[i] = NULL;
            /* Shrink count if at end */
            if (i == g_clients.count - 1) {
                while (g_clients.count > 0 &&
                       !g_clients.conns[g_clients.count - 1]) {
                    g_clients.count--;
                }
            }
            return;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Connection accept
 * --------------------------------------------------------------------------- */

static conn_t *accept_connection(int listen_fd, int conn_type) {
    int fd = accept4(listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            LOG_WARN("accept4: %s", strerror(errno));
        }
        return NULL;
    }

    conn_t *c = conn_create(fd, conn_type);
    if (!c) {
        close(fd);
        return NULL;
    }

    if (net_epoll_add(g_epfd, fd,
                      EPOLLIN | EPOLLOUT | EPOLLET | EPOLLRDHUP, c) < 0) {
        conn_destroy(c);
        return NULL;
    }

    registry_add(c);
    g_broker.active_connections++;
    LOG_DEBUG("accepted fd=%d type=%d", fd, conn_type);
    return c;
}

/* ---------------------------------------------------------------------------
 * Connection teardown
 * --------------------------------------------------------------------------- */

static void close_connection(conn_t *c) {
    net_epoll_del(g_epfd, c->fd);
    if (c->type == CONN_TYPE_BROKER) {
        broker_unsubscribe_all(&g_broker, c);
        LOG_INFO("client disconnected: %s (fd=%d, rcv=%llu snt=%llu drp=%llu)",
                 c->client_id[0] ? c->client_id : "(unauthenticated)",
                 c->fd,
                 (unsigned long long)c->msgs_received,
                 (unsigned long long)c->msgs_sent,
                 (unsigned long long)c->msgs_dropped);
    }
    registry_remove(c);
    if (g_broker.active_connections > 0) g_broker.active_connections--;
    /* Free parse context for this fd */
    extern void proto_ctx_free(conn_t *c);
    proto_ctx_free(c);
    conn_destroy(c);
}

/* ---------------------------------------------------------------------------
 * Persist restore callback
 * --------------------------------------------------------------------------- */

static int on_restored_msg(const char *topic, const char *payload,
                            size_t payload_len, int64_t ts_ms, void *ud) {
    (void)ts_ms; (void)ud;
    broker_publish(&g_broker, topic, payload, payload_len, 1, 0);
    return 0;
}

/* ---------------------------------------------------------------------------
 * Argument parsing
 * --------------------------------------------------------------------------- */

static void usage(const char *argv0) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  -p <port>       Broker protocol port (default: 4006)\n"
            "  -m <port>       HTTP management port (default: 4007)\n"
            "  -r <count>      Retained message ring size per topic (default: 100)\n"
            "  -s <dir>        Snapshot directory for persistence\n"
            "  -a <file>       Auth file (client_id:password, one per line)\n"
            "  -d              Enable debug logging\n"
            "  -h              Show this help\n",
            argv0);
}

static void parse_args(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "p:m:r:s:a:dh")) != -1) {
        switch (opt) {
            case 'p':
                g_cfg.proto_port = atoi(optarg);
                break;
            case 'm':
                g_cfg.mgmt_port = atoi(optarg);
                break;
            case 'r':
                g_cfg.retention_count = atoi(optarg);
                break;
            case 's':
                snprintf(g_cfg.snapshot_dir, sizeof(g_cfg.snapshot_dir),
                         "%s", optarg);
                break;
            case 'a':
                snprintf(g_cfg.auth_file, sizeof(g_cfg.auth_file),
                         "%s", optarg);
                break;
            case 'd':
                g_log_level = LOG_DEBUG;
                break;
            case 'h':
                usage(argv[0]);
                exit(0);
            default:
                usage(argv[0]);
                exit(1);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Auth file loading
 * --------------------------------------------------------------------------- */

static void load_auth_file(const char *path) {
    if (!path || !*path) {
        auth_init(&g_auth, 0);
        return;
    }
    FILE *fp = fopen(path, "r");
    if (!fp) {
        LOG_WARN("cannot open auth file %s: %s", path, strerror(errno));
        auth_init(&g_auth, 0);
        return;
    }
    auth_init(&g_auth, 1);
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        str_trim(line);
        if (!line[0] || line[0] == '#') continue;
        char *colon = strchr(line, ':');
        if (colon) {
            auth_add_token(&g_auth, colon + 1);
        }
    }
    fclose(fp);
    LOG_INFO("loaded auth file: %s", path);
}

/* ---------------------------------------------------------------------------
 * Flush all retained messages to disk on shutdown
 * --------------------------------------------------------------------------- */

typedef struct { persist_t *p; } flush_ctx_t;

static void flush_topic_retained(const char *name, topic_t *t, void *ud) {
    (void)name;
    flush_ctx_t *ctx = (flush_ctx_t *)ud;
    pthread_mutex_lock(&t->lock);
    for (int i = 0; i < t->ring_count; i++) {
        thorn_msg_t *msg = topic_ring_get(t, i);
        if (msg) persist_write(ctx->p, msg);
    }
    pthread_mutex_unlock(&t->lock);
}

/* ---------------------------------------------------------------------------
 * Main event loop
 * --------------------------------------------------------------------------- */

int main(int argc, char **argv) {
    parse_args(argc, argv);

    /* Signal setup */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sig_handler;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGHUP,  &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    LOG_INFO("Thorn broker starting (proto=%d mgmt=%d retain=%d)",
             g_cfg.proto_port, g_cfg.mgmt_port, g_cfg.retention_count);

    /* Init subsystems */
    broker_init(&g_broker, g_cfg.retention_count);
    load_auth_file(g_cfg.auth_file);
    persist_init(&g_persist, g_cfg.snapshot_dir);
    memset(&g_clients, 0, sizeof(g_clients));

    /* Restore snapshot */
    if (g_persist.enabled) {
        persist_replay(&g_persist, g_cfg.snapshot_dir, on_restored_msg, NULL);
    }

    /* Create listeners */
    g_broker_listen_fd = net_listen(g_cfg.proto_port, 256);
    if (g_broker_listen_fd < 0) return 1;

    g_http_listen_fd = net_listen(g_cfg.mgmt_port, 64);
    if (g_http_listen_fd < 0) return 1;

    /* epoll */
    g_epfd = net_epoll_create();
    if (g_epfd < 0) return 1;

    if (net_epoll_add(g_epfd, g_broker_listen_fd,
                      EPOLLIN, PTR_BROKER_LISTEN) < 0) return 1;
    if (net_epoll_add(g_epfd, g_http_listen_fd,
                      EPOLLIN, PTR_HTTP_LISTEN) < 0) return 1;

    struct epoll_event events[MAX_EVENTS];
    LOG_INFO("event loop started");

    while (g_running) {
        int nev = epoll_wait(g_epfd, events, MAX_EVENTS, 1000);
        if (nev < 0) {
            if (errno == EINTR) continue;
            LOG_ERROR("epoll_wait: %s", strerror(errno));
            break;
        }

        for (int i = 0; i < nev; i++) {
            void      *ptr    = events[i].data.ptr;
            uint32_t   evmask = events[i].events;

            /* Listener fds */
            if (ptr == PTR_BROKER_LISTEN) {
                while (1) {
                    conn_t *c = accept_connection(g_broker_listen_fd,
                                                  CONN_TYPE_BROKER);
                    if (!c) break;
                }
                continue;
            }
            if (ptr == PTR_HTTP_LISTEN) {
                while (1) {
                    conn_t *c = accept_connection(g_http_listen_fd,
                                                  CONN_TYPE_HTTP);
                    if (!c) break;
                }
                continue;
            }

            conn_t *c = (conn_t *)ptr;
            int do_close = 0;

            /* Handle readable */
            if ((evmask & EPOLLIN) && !do_close) {
                /* Read into rbuf */
                while (1) {
                    size_t space = c->rbuf_cap - c->rbuf_len;
                    if (space == 0) {
                        /* Grow rbuf */
                        size_t new_cap = c->rbuf_cap * 2;
                        char *nb = realloc(c->rbuf, new_cap);
                        if (!nb) { do_close = 1; break; }
                        c->rbuf     = nb;
                        c->rbuf_cap = new_cap;
                        space = c->rbuf_cap - c->rbuf_len;
                    }

                    ssize_t n = read(c->fd, c->rbuf + c->rbuf_len, space);
                    if (n > 0) {
                        c->rbuf_len += (size_t)n;
                    } else if (n == 0) {
                        do_close = 1;
                        break;
                    } else {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        do_close = 1;
                        break;
                    }
                }

                if (!do_close) {
                    int r;
                    if (c->type == CONN_TYPE_BROKER) {
                        r = proto_process(c);
                    } else {
                        extern int http_process(conn_t *c);
                        r = http_process(c);
                    }
                    if (r < 0 || c->state == CONN_STATE_CLOSING) {
                        do_close = 1;
                    }
                }
            }

            /* Handle writable */
            if ((evmask & EPOLLOUT) && !do_close) {
                int r = conn_flush(c);
                if (r < 0) do_close = 1;
                if (c->state == CONN_STATE_CLOSING &&
                    c->wbuf_len == c->wbuf_sent) {
                    do_close = 1;
                }
            }

            /* Handle HUP / ERR */
            if (evmask & (EPOLLRDHUP | EPOLLHUP | EPOLLERR)) {
                do_close = 1;
            }

            if (do_close) {
                close_connection(c);
            }
        }

        /* Periodic TTL eviction: once per second */
        static int64_t last_evict = 0;
        int64_t now = now_ms();
        if (now - last_evict > 1000) {
            last_evict = now;
            for (int i = 0; i < HASH_TABLE_SIZE; i++) {
                ht_entry_t *e = g_broker.topics.buckets[i];
                while (e) {
                    topic_t *t = (topic_t *)e->value;
                    pthread_mutex_lock(&t->lock);
                    topic_ring_evict_expired(t);
                    pthread_mutex_unlock(&t->lock);
                    e = e->next;
                }
            }
        }
    }

    LOG_INFO("shutting down...");

    /* Flush retained messages to snapshot */
    if (g_persist.enabled) {
        /* Truncate existing snapshot */
        if (g_persist.fp) { fclose(g_persist.fp); g_persist.fp = NULL; }
        g_persist.fp = fopen(g_persist.path, "w");
        if (g_persist.fp) { fclose(g_persist.fp); g_persist.fp = NULL; }

        flush_ctx_t fctx = { &g_persist };
        broker_foreach_topic(&g_broker, flush_topic_retained, &fctx);
        LOG_INFO("snapshot written to %s", g_persist.path);
    }

    /* Close all connections */
    for (int i = 0; i < g_clients.count; i++) {
        if (g_clients.conns[i]) {
            close_connection(g_clients.conns[i]);
        }
    }

    close(g_broker_listen_fd);
    close(g_http_listen_fd);
    close(g_epfd);

    auth_destroy(&g_auth);
    persist_destroy(&g_persist);
    broker_destroy(&g_broker);

    LOG_INFO("thorn stopped");
    return 0;
}
