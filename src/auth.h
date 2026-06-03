#ifndef THORN_AUTH_H
#define THORN_AUTH_H

#include <stddef.h>

typedef struct {
    int  enabled;           /* 0 = no auth required */
    char **tokens;          /* NULL-terminated array of valid tokens */
    int  token_count;
} auth_t;

void auth_init(auth_t *a, int enabled);
void auth_destroy(auth_t *a);
int  auth_add_token(auth_t *a, const char *token);
int  auth_check(auth_t *a, const char *token); /* 1 = ok, 0 = denied */

/* Global auth context */
extern auth_t g_auth;

#endif /* THORN_AUTH_H */
