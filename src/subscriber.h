#ifndef THORN_SUBSCRIBER_H
#define THORN_SUBSCRIBER_H

#include "util.h"
#include <stddef.h>
#include <stdint.h>

#define SUB_FILTER_MAX 128

/* Forward declaration */
struct conn;

typedef struct subscriber {
    char        topic_pattern[256];  /* exact topic or wildcard pattern */
    char        filter[SUB_FILTER_MAX]; /* optional payload filter (unused in base) */
    struct conn *conn;               /* owning connection */

    /* Linked-list node inside topic_t->subscribers */
    ll_node_t   *topic_node;
} subscriber_t;

subscriber_t *subscriber_create(const char *pattern, const char *filter,
                                 struct conn *conn);
void          subscriber_free(subscriber_t *sub);

/* Returns 1 if sub matches given concrete topic */
int           subscriber_matches(subscriber_t *sub, const char *topic);

#endif /* THORN_SUBSCRIBER_H */
