#include "auth.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

auth_t g_auth;

void auth_init(auth_t *a, int enabled) {
    a->enabled     = enabled;
    a->tokens      = NULL;
    a->token_count = 0;
}

void auth_destroy(auth_t *a) {
    for (int i = 0; i < a->token_count; i++) {
        free(a->tokens[i]);
    }
    free(a->tokens);
    a->tokens      = NULL;
    a->token_count = 0;
}

int auth_add_token(auth_t *a, const char *token) {
    char **t = realloc(a->tokens, (a->token_count + 2) * sizeof(char *));
    if (!t) return -1;
    a->tokens = t;
    a->tokens[a->token_count] = str_dup(token);
    if (!a->tokens[a->token_count]) return -1;
    a->token_count++;
    a->tokens[a->token_count] = NULL;
    return 0;
}

int auth_check(auth_t *a, const char *token) {
    if (!a->enabled) return 1;
    if (!token || !*token) return 0;
    for (int i = 0; i < a->token_count; i++) {
        if (strcmp(a->tokens[i], token) == 0) return 1;
    }
    return 0;
}
