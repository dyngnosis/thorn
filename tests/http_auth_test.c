#include "auth.h"
#include "handler.h"
#include "http.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *last_handler;

static void reset_auth(int enabled) {
    auth_destroy(&g_auth);
    auth_init(&g_auth, enabled);
    if (enabled) {
        if (auth_add_token(&g_auth, "valid-token") != 0) {
            fprintf(stderr, "failed to add test token\n");
            exit(1);
        }
    }
}

int conn_write(conn_t *c, const char *data, size_t len) {
    if (c->wbuf_len + len >= c->wbuf_cap) return -1;
    memcpy(c->wbuf + c->wbuf_len, data, len);
    c->wbuf_len += len;
    c->wbuf[c->wbuf_len] = '\0';
    return 0;
}

int conn_write_str(conn_t *c, const char *s) {
    return conn_write(c, s, strlen(s));
}

int conn_writef(conn_t *c, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(buf)) return -1;
    return conn_write(c, buf, (size_t)n);
}

static void mark_handler(conn_t *c, int status, const char *name) {
    last_handler = name;
    http_respond_str(c, status, name);
}

void handler_health(conn_t *c, const http_req_t *req) {
    (void)req;
    mark_handler(c, 200, "health");
}

void handler_stats(conn_t *c, const http_req_t *req) {
    (void)req;
    mark_handler(c, 200, "stats");
}

void handler_topics_list(conn_t *c, const http_req_t *req) {
    (void)req;
    mark_handler(c, 200, "topics");
}

void handler_topic_detail(conn_t *c, const http_req_t *req,
                          const char *topic_name) {
    (void)req;
    (void)topic_name;
    mark_handler(c, 200, "topic-detail");
}

void handler_topic_delete(conn_t *c, const http_req_t *req,
                          const char *topic_name) {
    (void)topic_name;
    if (!http_require_management_auth(c, req)) return;
    mark_handler(c, 200, "topic-delete");
}

void handler_clients_list(conn_t *c, const http_req_t *req) {
    (void)req;
    mark_handler(c, 200, "clients");
}

void handler_client_disconnect(conn_t *c, const http_req_t *req,
                               const char *client_id) {
    (void)client_id;
    if (!http_require_management_auth(c, req)) return;
    mark_handler(c, 200, "client-delete");
}

static int exercise(const char *request, const char **handler_out,
                    char *response, size_t response_len) {
    conn_t c;
    char rbuf[2048];

    memset(&c, 0, sizeof(c));
    memset(response, 0, response_len);
    snprintf(rbuf, sizeof(rbuf), "%s", request);

    c.type = CONN_TYPE_HTTP;
    c.rbuf = rbuf;
    c.rbuf_len = strlen(rbuf);
    c.rbuf_cap = sizeof(rbuf);
    c.wbuf = response;
    c.wbuf_cap = response_len;
    last_handler = NULL;

    int rc = http_process(&c);
    *handler_out = last_handler;
    return rc;
}

static void expect(const char *name, const char *request,
                   const char *status, const char *handler) {
    char response[4096];
    const char *called;

    int rc = exercise(request, &called, response, sizeof(response));
    if (rc != -1) {
        fprintf(stderr, "%s: expected close return, got %d\n", name, rc);
        exit(1);
    }
    if (!strstr(response, status)) {
        fprintf(stderr, "%s: expected status %s, got:\n%s\n",
                name, status, response);
        exit(1);
    }
    if ((handler == NULL && called != NULL) ||
        (handler != NULL && (!called || strcmp(called, handler) != 0))) {
        fprintf(stderr, "%s: expected handler %s, got %s\n",
                name, handler ? handler : "(none)",
                called ? called : "(none)");
        exit(1);
    }
}

int main(void) {
    auth_init(&g_auth, 0);

    reset_auth(1);
    expect("demonstrated-poc-invalid-delete",
           "DELETE /topics/poc_finding0_authz HTTP/1.1\r\n"
           "Host: thorn\r\n"
           "Authorization: Bearer definitely-invalid\r\n\r\n",
           "HTTP/1.1 403 Forbidden", NULL);

    reset_auth(1);
    expect("query-string-delete-variant",
           "DELETE /topics/poc_finding0_authz?x=1 HTTP/1.1\r\n"
           "Host: thorn\r\n"
           "Authorization: Bearer definitely-invalid\r\n\r\n",
           "HTTP/1.1 403 Forbidden", NULL);

    reset_auth(1);
    expect("missing-auth-delete",
           "DELETE /topics/poc_finding0_authz HTTP/1.1\r\n"
           "Host: thorn\r\n\r\n",
           "HTTP/1.1 401 Unauthorized", NULL);

    reset_auth(1);
    expect("duplicate-authorization",
           "GET /stats HTTP/1.1\r\n"
           "Authorization: Bearer valid-token\r\n"
           "Authorization: Bearer valid-token\r\n\r\n",
           "HTTP/1.1 403 Forbidden", NULL);

    reset_auth(1);
    expect("malformed-scheme",
           "GET /clients HTTP/1.1\r\n"
           "Authorization: Basic valid-token\r\n\r\n",
           "HTTP/1.1 403 Forbidden", NULL);

    reset_auth(1);
    expect("topic-detail-invalid-token",
           "GET /topics/poc_finding0_authz HTTP/1.1\r\n"
           "Authorization: Bearer definitely-invalid\r\n\r\n",
           "HTTP/1.1 403 Forbidden", NULL);

    reset_auth(1);
    expect("client-delete-invalid-token",
           "DELETE /clients/client-a HTTP/1.1\r\n"
           "Authorization: Bearer definitely-invalid\r\n\r\n",
           "HTTP/1.1 403 Forbidden", NULL);

    reset_auth(0);
    expect("auth-disabled-fail-closed",
           "GET /topics HTTP/1.1\r\n"
           "Authorization: Bearer valid-token\r\n\r\n",
           "HTTP/1.1 403 Forbidden", NULL);

    reset_auth(1);
    expect("lowercase-header-valid-token",
           "GET /stats HTTP/1.1\r\n"
           "authorization: Bearer valid-token\r\n\r\n",
           "HTTP/1.1 200 OK", "stats");

    reset_auth(1);
    expect("valid-delete-still-works",
           "DELETE /topics/poc_finding0_authz HTTP/1.1\r\n"
           "Authorization: Bearer valid-token\r\n\r\n",
           "HTTP/1.1 200 OK", "topic-delete");

    reset_auth(1);
    expect("health-unauthenticated",
           "GET /health HTTP/1.1\r\n\r\n",
           "HTTP/1.1 200 OK", "health");

    auth_destroy(&g_auth);
    return 0;
}
