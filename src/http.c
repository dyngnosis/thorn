#include "http.h"
#include "auth.h"
#include "handler.h"
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---------------------------------------------------------------------------
 * Response helpers
 * --------------------------------------------------------------------------- */

static const char *http_status_text(int status) {
    switch (status) {
        case 200: return "OK";
        case 204: return "No Content";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 400: return "Bad Request";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 500: return "Internal Server Error";
        default:  return "Unknown";
    }
}

void http_respond(conn_t *c, int status, const char *content_type,
                  const char *body, size_t body_len) {
    conn_writef(c, "HTTP/1.1 %d %s\r\n", status, http_status_text(status));
    conn_write_str(c, "Server: Thorn/1.0\r\n");
    conn_write_str(c, "Connection: close\r\n");
    if (body_len > 0) {
        conn_writef(c, "Content-Type: %s\r\n", content_type);
        conn_writef(c, "Content-Length: %zu\r\n", body_len);
    } else {
        conn_write_str(c, "Content-Length: 0\r\n");
    }
    conn_write_str(c, "\r\n");
    if (body && body_len > 0) {
        conn_write(c, body, body_len);
    }
}

void http_respond_str(conn_t *c, int status, const char *body) {
    http_respond(c, status, "text/plain", body, body ? strlen(body) : 0);
}

void http_respond_json(conn_t *c, int status, const char *json) {
    http_respond(c, status, "application/json", json, json ? strlen(json) : 0);
}

int http_require_management_auth(conn_t *c, const http_req_t *req) {
    if (!g_auth.enabled) {
        http_respond_str(c, 403, "management auth not configured");
        return 0;
    }
    if (!req->auth_present) {
        http_respond_str(c, 401, "missing authorization");
        return 0;
    }
    if (req->auth_error || !auth_check(&g_auth, req->auth_token)) {
        http_respond_str(c, 403, "invalid authorization");
        return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------------------
 * Request parser
 * --------------------------------------------------------------------------- */

static int is_ows(char c) {
    return c == ' ' || c == '\t';
}

static int parse_authorization_value(const char *value, size_t vlen,
                                     http_req_t *req) {
    const char *start = value;
    const char *end = value + vlen;

    while (start < end && is_ows(*start)) start++;
    while (end > start && is_ows(end[-1])) end--;

    if (req->auth_present) {
        req->auth_error = 1;
        return 0;
    }
    req->auth_present = 1;

    if ((size_t)(end - start) <= 6 || strncasecmp(start, "Bearer", 6) != 0 ||
        (start + 6 < end && !is_ows(start[6]))) {
        req->auth_error = 1;
        return 0;
    }

    start += 6;
    while (start < end && is_ows(*start)) start++;
    while (end > start && is_ows(end[-1])) end--;

    if (start == end || (size_t)(end - start) >= sizeof(req->auth_token)) {
        req->auth_error = 1;
        return 0;
    }

    for (const char *s = start; s < end; s++) {
        if (iscntrl((unsigned char)*s) || is_ows(*s)) {
            req->auth_error = 1;
            return 0;
        }
    }

    memcpy(req->auth_token, start, (size_t)(end - start));
    req->auth_token[end - start] = '\0';
    return 1;
}

/* Parse headers from buf; returns pointer past header section, or NULL. */
static const char *parse_request(const char *buf, size_t len,
                                  http_req_t *req) {
    memset(req, 0, sizeof(*req));

    /* Request line */
    const char *p = buf;
    const char *end = buf + len;

    /* Method */
    const char *sp = memchr(p, ' ', (size_t)(end - p));
    if (!sp) return NULL;
    size_t ml = (size_t)(sp - p);
    if (ml >= sizeof(req->method)) return NULL;
    memcpy(req->method, p, ml);
    req->method[ml] = '\0';
    p = sp + 1;

    /* Path */
    sp = memchr(p, ' ', (size_t)(end - p));
    if (!sp) return NULL;
    size_t pl = (size_t)(sp - p);
    if (pl >= sizeof(req->path)) pl = sizeof(req->path) - 1;
    memcpy(req->path, p, pl);
    req->path[pl] = '\0';
    p = sp + 1;

    /* Version line — scan to CRLF */
    const char *crlf = NULL;
    for (const char *s = p; s + 1 < end; s++) {
        if (s[0] == '\r' && s[1] == '\n') { crlf = s; break; }
    }
    if (!crlf) return NULL;
    size_t vl = (size_t)(crlf - p);
    if (vl >= sizeof(req->version)) vl = sizeof(req->version) - 1;
    memcpy(req->version, p, vl);
    req->version[vl] = '\0';
    p = crlf + 2;

    /* Headers */
    while (p + 1 < end) {
        if (p[0] == '\r' && p[1] == '\n') {
            p += 2;
            break; /* end of headers */
        }
        crlf = NULL;
        for (const char *s = p; s + 1 < end; s++) {
            if (s[0] == '\r' && s[1] == '\n') { crlf = s; break; }
        }
        if (!crlf) return NULL;

        size_t hlen = (size_t)(crlf - p);
        if (hlen > 16 && strncasecmp(p, "Content-Length:", 15) == 0) {
            req->content_length = atoi(p + 15);
        } else if (hlen >= 14 && strncasecmp(p, "Authorization:", 14) == 0) {
            parse_authorization_value(p + 14, hlen - 14, req);
        }
        p = crlf + 2;
    }

    return p; /* points to body */
}

/* ---------------------------------------------------------------------------
 * Router
 * --------------------------------------------------------------------------- */

static void route(conn_t *c, http_req_t *req) {
    const char *path = req->path;

    /* Strip query string */
    char clean_path[512];
    snprintf(clean_path, sizeof(clean_path), "%s", path);
    char *qs = strchr(clean_path, '?');
    if (qs) *qs = '\0';

    if (strcmp(clean_path, "/health") == 0) {
        handler_health(c, req);
        return;
    }

    if (!http_require_management_auth(c, req)) {
        return;
    }

    if (strcmp(clean_path, "/stats") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            handler_stats(c, req);
        } else {
            http_respond_str(c, 405, "Method Not Allowed");
        }
        return;
    }

    if (strcmp(clean_path, "/topics") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            handler_topics_list(c, req);
        } else {
            http_respond_str(c, 405, "Method Not Allowed");
        }
        return;
    }

    /* /topics/{name}/clear */
    if (strncmp(clean_path, "/topics/", 8) == 0) {
        char *slash = strchr(clean_path + 8, '/');
        if (slash && strcmp(slash, "/clear") == 0) {
            *slash = '\0';
            const char *topic_name = clean_path + 8;
            if (strcmp(req->method, "POST") == 0) {
                handler_topic_clear(c, req, topic_name);
            } else {
                http_respond_str(c, 405, "Method Not Allowed");
            }
            return;
        }
    }

    /* /topics/{name} */
    if (strncmp(clean_path, "/topics/", 8) == 0) {
        const char *topic_name = clean_path + 8;
        if (strcmp(req->method, "GET") == 0) {
            handler_topic_detail(c, req, topic_name);
        } else if (strcmp(req->method, "DELETE") == 0) {
            handler_topic_delete(c, req, topic_name);
        } else {
            http_respond_str(c, 405, "Method Not Allowed");
        }
        return;
    }

    if (strcmp(clean_path, "/clients") == 0) {
        if (strcmp(req->method, "GET") == 0) {
            handler_clients_list(c, req);
        } else {
            http_respond_str(c, 405, "Method Not Allowed");
        }
        return;
    }

    /* /clients/{id} */
    if (strncmp(clean_path, "/clients/", 9) == 0) {
        const char *client_id = clean_path + 9;
        if (strcmp(req->method, "DELETE") == 0) {
            handler_client_disconnect(c, req, client_id);
        } else {
            http_respond_str(c, 405, "Method Not Allowed");
        }
        return;
    }

    http_respond_str(c, 404, "Not Found");
}

/* ---------------------------------------------------------------------------
 * Main HTTP processing entry point
 * --------------------------------------------------------------------------- */

int http_process(conn_t *c) {
    if (c->rbuf_len == 0) return 0;

    /* Check if we have a complete HTTP request (double CRLF) */
    const char *header_end = NULL;
    for (size_t i = 0; i + 3 < c->rbuf_len; i++) {
        if (c->rbuf[i]   == '\r' && c->rbuf[i+1] == '\n' &&
            c->rbuf[i+2] == '\r' && c->rbuf[i+3] == '\n') {
            header_end = c->rbuf + i + 4;
            break;
        }
    }
    if (!header_end) return 0; /* need more data */

    http_req_t req;
    const char *body_start = parse_request(c->rbuf, c->rbuf_len, &req);
    if (!body_start) {
        http_respond_str(c, 400, "Bad Request");
        return -1;
    }

    /* If there's a body, wait for it */
    if (req.content_length > 0) {
        size_t body_offset = (size_t)(body_start - c->rbuf);
        size_t body_avail  = c->rbuf_len - body_offset;
        if (body_avail < (size_t)req.content_length) return 0;
        req.body     = (char *)body_start;
        req.body_len = (size_t)req.content_length;
    }

    route(c, &req);

    /* Reset read buffer */
    c->rbuf_len = 0;

    /* HTTP/1.0 / close semantics */
    return -1;
}
