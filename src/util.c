#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <sys/time.h>
#include <time.h>

log_level_t g_log_level = LOG_INFO;

/* ---------------------------------------------------------------------------
 * Wildcard matching
 * '#' matches zero or more path segments (multi-level)
 * '*' matches exactly one path segment (single-level)
 * --------------------------------------------------------------------------- */
int wildcard_match(const char *pattern, const char *topic) {
    if (!pattern || !topic) return 0;

    const char *p = pattern;
    const char *t = topic;

    while (*p && *t) {
        if (*p == '#') {
            /* '#' must be at end of pattern or followed by nothing */
            return 1;
        } else if (*p == '*') {
            /* '*' matches one segment — advance topic to next '/' or end */
            while (*t && *t != '/') t++;
            p++;
            if (*p == '/' && *t == '/') {
                p++;
                t++;
            } else if (*p == '\0' && *t == '\0') {
                return 1;
            } else if (*p != '\0') {
                return 0;
            }
        } else if (*p == *t) {
            p++;
            t++;
        } else {
            return 0;
        }
    }

    /* Skip trailing '#' */
    while (*p == '#') p++;

    return (*p == '\0' && *t == '\0');
}

/* ---------------------------------------------------------------------------
 * Hash table
 * --------------------------------------------------------------------------- */
static uint32_t ht_hash(const char *key) {
    uint32_t h = 2166136261u;
    while (*key) {
        h ^= (uint8_t)*key++;
        h *= 16777619u;
    }
    return h % HASH_TABLE_SIZE;
}

void ht_init(ht_t *ht) {
    memset(ht, 0, sizeof(*ht));
}

void ht_destroy(ht_t *ht, void (*free_val)(void *)) {
    for (int i = 0; i < HASH_TABLE_SIZE; i++) {
        ht_entry_t *e = ht->buckets[i];
        while (e) {
            ht_entry_t *next = e->next;
            free(e->key);
            if (free_val && e->value) free_val(e->value);
            free(e);
            e = next;
        }
        ht->buckets[i] = NULL;
    }
    ht->count = 0;
}

int ht_set(ht_t *ht, const char *key, void *value) {
    uint32_t idx = ht_hash(key);
    ht_entry_t *e = ht->buckets[idx];
    while (e) {
        if (strcmp(e->key, key) == 0) {
            e->value = value;
            return 0;
        }
        e = e->next;
    }
    e = malloc(sizeof(*e));
    if (!e) return -1;
    e->key = str_dup(key);
    if (!e->key) { free(e); return -1; }
    e->value = value;
    e->next = ht->buckets[idx];
    ht->buckets[idx] = e;
    ht->count++;
    return 0;
}

void *ht_get(ht_t *ht, const char *key) {
    uint32_t idx = ht_hash(key);
    ht_entry_t *e = ht->buckets[idx];
    while (e) {
        if (strcmp(e->key, key) == 0) return e->value;
        e = e->next;
    }
    return NULL;
}

int ht_delete(ht_t *ht, const char *key, void (*free_val)(void *)) {
    uint32_t idx = ht_hash(key);
    ht_entry_t **ep = &ht->buckets[idx];
    while (*ep) {
        ht_entry_t *e = *ep;
        if (strcmp(e->key, key) == 0) {
            *ep = e->next;
            free(e->key);
            if (free_val && e->value) free_val(e->value);
            free(e);
            ht->count--;
            return 0;
        }
        ep = &e->next;
    }
    return -1;
}

void ht_foreach(ht_t *ht, void (*fn)(const char *key, void *value, void *userdata), void *userdata) {
    for (int i = 0; i < HASH_TABLE_SIZE; i++) {
        ht_entry_t *e = ht->buckets[i];
        while (e) {
            ht_entry_t *next = e->next; /* fn may delete */
            fn(e->key, e->value, userdata);
            e = next;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Linked list
 * --------------------------------------------------------------------------- */
void ll_init(ll_t *list) {
    list->head = list->tail = NULL;
    list->count = 0;
}

ll_node_t *ll_push(ll_t *list, void *data) {
    ll_node_t *node = malloc(sizeof(*node));
    if (!node) return NULL;
    node->data = data;
    node->next = NULL;
    node->prev = list->tail;
    if (list->tail) list->tail->next = node;
    else list->head = node;
    list->tail = node;
    list->count++;
    return node;
}

void ll_remove(ll_t *list, ll_node_t *node) {
    if (node->prev) node->prev->next = node->next;
    else list->head = node->next;
    if (node->next) node->next->prev = node->prev;
    else list->tail = node->prev;
    list->count--;
    free(node);
}

void ll_destroy(ll_t *list, void (*free_data)(void *)) {
    ll_node_t *n = list->head;
    while (n) {
        ll_node_t *next = n->next;
        if (free_data && n->data) free_data(n->data);
        free(n);
        n = next;
    }
    list->head = list->tail = NULL;
    list->count = 0;
}

/* ---------------------------------------------------------------------------
 * Time utilities
 * --------------------------------------------------------------------------- */
int64_t now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000LL + tv.tv_usec / 1000LL;
}

int64_t now_sec(void) {
    return (int64_t)time(NULL);
}

/* ---------------------------------------------------------------------------
 * String utilities
 * --------------------------------------------------------------------------- */
char *str_dup(const char *s) {
    if (!s) return NULL;
    size_t len = strlen(s) + 1;
    char *d = malloc(len);
    if (d) memcpy(d, s, len);
    return d;
}

char *str_ndup(const char *s, size_t n) {
    if (!s) return NULL;
    char *d = malloc(n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

void str_trim(char *s) {
    if (!s) return;
    char *end = s + strlen(s) - 1;
    while (end >= s && isspace((unsigned char)*end)) *end-- = '\0';
    char *start = s;
    while (*start && isspace((unsigned char)*start)) start++;
    if (start != s) memmove(s, start, strlen(start) + 1);
}

/* ---------------------------------------------------------------------------
 * Logging
 * --------------------------------------------------------------------------- */
void log_msg(log_level_t level, const char *fmt, ...) {
    if (level < g_log_level) return;

    static const char *level_str[] = {"DEBUG", "INFO ", "WARN ", "ERROR"};
    time_t t = time(NULL);
    struct tm tm_buf;
    localtime_r(&t, &tm_buf);
    char timebuf[32];
    strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", &tm_buf);

    fprintf(stderr, "[%s] %s ", timebuf, level_str[level]);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
}
