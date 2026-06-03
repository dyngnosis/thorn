#ifndef THORN_HANDLER_H
#define THORN_HANDLER_H

#include "protocol.h"
#include "http.h"

void handler_stats(conn_t *c, const http_req_t *req);
void handler_topics_list(conn_t *c, const http_req_t *req);
void handler_topic_detail(conn_t *c, const http_req_t *req, const char *topic_name);
void handler_topic_clear(conn_t *c, const http_req_t *req, const char *topic_name);
void handler_topic_delete(conn_t *c, const http_req_t *req, const char *topic_name);
void handler_clients_list(conn_t *c, const http_req_t *req);
void handler_client_disconnect(conn_t *c, const http_req_t *req, const char *client_id);
void handler_health(conn_t *c, const http_req_t *req);

#endif /* THORN_HANDLER_H */
