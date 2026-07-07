#ifndef THORN_HTTP_H
#define THORN_HTTP_H

#include "protocol.h"
#include <stddef.h>

/* HTTP request (parsed in-place) */
typedef struct {
    char   method[16];
    char   path[512];
    char   version[16];
    char   auth_token[256];
    int    auth_present;
    int    auth_error;
    char  *body;
    size_t body_len;
    int    content_length;
} http_req_t;

/* HTTP response helpers */
void http_respond(conn_t *c, int status, const char *content_type,
                  const char *body, size_t body_len);
void http_respond_str(conn_t *c, int status, const char *body);
void http_respond_json(conn_t *c, int status, const char *json);
int  http_require_management_auth(conn_t *c, const http_req_t *req);

/* Process inbound data for HTTP connections.
 * Returns 0 to keep connection open (keep-alive), -1 to close. */
int  http_process(conn_t *c);

#endif /* THORN_HTTP_H */
