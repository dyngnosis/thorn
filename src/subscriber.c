#include "subscriber.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

subscriber_t *subscriber_create(const char *pattern, const char *filter,
                                 struct conn *conn) {
    subscriber_t *sub = calloc(1, sizeof(*sub));
    if (!sub) return NULL;
    snprintf(sub->topic_pattern, sizeof(sub->topic_pattern), "%s", pattern);
    if (filter && *filter)
        snprintf(sub->filter, sizeof(sub->filter), "%s", filter);
    sub->conn = conn;
    return sub;
}

void subscriber_free(subscriber_t *sub) {
    if (sub) free(sub);
}

int subscriber_matches(subscriber_t *sub, const char *topic) {
    return wildcard_match(sub->topic_pattern, topic);
}
