#ifndef THORN_UTIL_H
#define THORN_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* Wildcard matching */
int wildcard_match(const char *pattern, const char *topic);

/* Hash table */
#define HASH_TABLE_SIZE 1024

typedef struct ht_entry {
    char *key;
    void *value;
    struct ht_entry *next;
} ht_entry_t;

typedef struct {
    ht_entry_t *buckets[HASH_TABLE_SIZE];
    size_t count;
} ht_t;

void ht_init(ht_t *ht);
void ht_destroy(ht_t *ht, void (*free_val)(void *));
int ht_set(ht_t *ht, const char *key, void *value);
void *ht_get(ht_t *ht, const char *key);
int ht_delete(ht_t *ht, const char *key, void (*free_val)(void *));
void ht_foreach(ht_t *ht, void (*fn)(const char *key, void *value, void *userdata), void *userdata);

/* Linked list */
typedef struct ll_node {
    void *data;
    struct ll_node *next;
    struct ll_node *prev;
} ll_node_t;

typedef struct {
    ll_node_t *head;
    ll_node_t *tail;
    size_t count;
} ll_t;

void ll_init(ll_t *list);
ll_node_t *ll_push(ll_t *list, void *data);
void ll_remove(ll_t *list, ll_node_t *node);
void ll_destroy(ll_t *list, void (*free_data)(void *));

/* Time utilities */
int64_t now_ms(void);
int64_t now_sec(void);

/* String utilities */
char *str_dup(const char *s);
char *str_ndup(const char *s, size_t n);
void str_trim(char *s);

/* Logging */
typedef enum {
    LOG_DEBUG = 0,
    LOG_INFO  = 1,
    LOG_WARN  = 2,
    LOG_ERROR = 3
} log_level_t;

extern log_level_t g_log_level;

void log_msg(log_level_t level, const char *fmt, ...);

#define LOG_DEBUG(fmt, ...) log_msg(LOG_DEBUG, fmt, ##__VA_ARGS__)
#define LOG_INFO(fmt, ...)  log_msg(LOG_INFO,  fmt, ##__VA_ARGS__)
#define LOG_WARN(fmt, ...)  log_msg(LOG_WARN,  fmt, ##__VA_ARGS__)
#define LOG_ERROR(fmt, ...) log_msg(LOG_ERROR, fmt, ##__VA_ARGS__)

#endif /* THORN_UTIL_H */
