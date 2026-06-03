#include "persist.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

persist_t g_persist;

/* ---------------------------------------------------------------------------
 * Base64 helpers (self-contained so persist.c has no extra deps)
 * --------------------------------------------------------------------------- */

static const char b64_table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_encode(const uint8_t *in, size_t inlen, char *out, size_t outlen) {
    size_t olen = ((inlen + 2) / 3) * 4 + 1;
    if (outlen < olen) return -1;
    size_t i = 0, j = 0;
    while (i + 2 < inlen) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i+1] << 8) | in[i+2];
        out[j++] = b64_table[(v >> 18) & 0x3f];
        out[j++] = b64_table[(v >> 12) & 0x3f];
        out[j++] = b64_table[(v >>  6) & 0x3f];
        out[j++] = b64_table[ v        & 0x3f];
        i += 3;
    }
    if (i < inlen) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < inlen) v |= (uint32_t)in[i+1] << 8;
        out[j++] = b64_table[(v >> 18) & 0x3f];
        out[j++] = b64_table[(v >> 12) & 0x3f];
        out[j++] = (i + 1 < inlen) ? b64_table[(v >> 6) & 0x3f] : '=';
        out[j++] = '=';
    }
    out[j] = '\0';
    return (int)j;
}

static int b64_decode(const char *in, size_t inlen, uint8_t *out, size_t outlen) {
    static const int8_t dtable[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1, 0,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    size_t j = 0;
    for (size_t i = 0; i + 3 < inlen; i += 4) {
        int8_t a = dtable[(uint8_t)in[i]];
        int8_t b = dtable[(uint8_t)in[i+1]];
        int8_t c2 = dtable[(uint8_t)in[i+2]];
        int8_t d = dtable[(uint8_t)in[i+3]];
        if (a < 0 || b < 0) break;
        if (j >= outlen) return -1;
        out[j++] = (uint8_t)((a << 2) | (b >> 4));
        if (in[i+2] != '=' && j < outlen) out[j++] = (uint8_t)((b << 4) | (c2 >> 2));
        if (in[i+3] != '=' && j < outlen) out[j++] = (uint8_t)((c2 << 6) | d);
    }
    return (int)j;
}

/* ---------------------------------------------------------------------------
 * Snapshot path helpers
 * --------------------------------------------------------------------------- */

static void make_snapshot_path(const char *dir, char *out, size_t outsz) {
    snprintf(out, outsz, "%s/thorn_snapshot.jsonl", dir);
}

/* ---------------------------------------------------------------------------
 * Init / destroy
 * --------------------------------------------------------------------------- */

void persist_init(persist_t *p, const char *data_dir) {
    memset(p, 0, sizeof(*p));
    if (!data_dir || !*data_dir) {
        p->enabled = 0;
        return;
    }
    mkdir(data_dir, 0755);
    make_snapshot_path(data_dir, p->path, sizeof(p->path));
    p->enabled = 1;
}

void persist_destroy(persist_t *p) {
    if (p->fp) {
        fflush(p->fp);
        fclose(p->fp);
        p->fp = NULL;
    }
}

/* ---------------------------------------------------------------------------
 * Write one message as a JSON-lines record
 * {"topic":"...","payload_b64":"...","ttl":N,"ts":N}
 * --------------------------------------------------------------------------- */

int persist_write(persist_t *p, const thorn_msg_t *msg) {
    if (!p->enabled || !msg) return 0;

    if (!p->fp) {
        p->fp = fopen(p->path, "a");
        if (!p->fp) {
            LOG_ERROR("persist: cannot open %s: %s", p->path, strerror(errno));
            return -1;
        }
    }

    /* Encode payload */
    size_t b64_len = ((msg->payload_len + 2) / 3) * 4 + 2;
    char *b64 = malloc(b64_len);
    if (!b64) return -1;
    b64_encode((const uint8_t *)msg->payload, msg->payload_len, b64, b64_len);

    /* Escape topic for JSON (simple: replace \ and " only) */
    char topic_esc[TOPIC_NAME_MAX * 2];
    size_t ti = 0;
    for (size_t i = 0; msg->topic[i] && ti + 2 < sizeof(topic_esc); i++) {
        if (msg->topic[i] == '"' || msg->topic[i] == '\\')
            topic_esc[ti++] = '\\';
        topic_esc[ti++] = msg->topic[i];
    }
    topic_esc[ti] = '\0';

    int64_t ttl_s = (msg->ttl_ms > 0) ? (msg->ttl_ms / 1000) : 0;
    fprintf(p->fp,
            "{\"topic\":\"%s\",\"payload_b64\":\"%s\","
            "\"ttl\":%lld,\"ts\":%lld}\n",
            topic_esc, b64,
            (long long)ttl_s,
            (long long)(msg->timestamp_ms / 1000LL));
    fflush(p->fp);
    free(b64);
    return 0;
}

/* ---------------------------------------------------------------------------
 * Replay snapshot on startup
 * --------------------------------------------------------------------------- */

int persist_replay(persist_t *p, const char *data_dir,
                   int (*on_msg)(const char *topic, const char *payload,
                                  size_t payload_len, int64_t ts_ms, void *ud),
                   void *userdata) {
    if (!p->enabled) return 0;

    char path[512];
    make_snapshot_path(data_dir, path, sizeof(path));

    FILE *fp = fopen(path, "r");
    if (!fp) {
        if (errno != ENOENT)
            LOG_WARN("persist_replay: cannot open %s: %s", path, strerror(errno));
        return 0;
    }

    char line[65536];
    int count = 0;
    while (fgets(line, sizeof(line), fp)) {
        /* Minimal JSON parser: extract topic, payload_b64, ttl, ts */
        char *tp = strstr(line, "\"topic\":\"");
        char *pp = strstr(line, "\"payload_b64\":\"");
        char *tsp = strstr(line, "\"ts\":");

        if (!tp || !pp || !tsp) continue;

        tp += strlen("\"topic\":\"");
        char *te = strchr(tp, '"');
        if (!te) continue;
        *te = '\0';

        pp += strlen("\"payload_b64\":\"");
        char *pe = strchr(pp, '"');
        if (!pe) continue;
        *pe = '\0';

        tsp += strlen("\"ts\":");
        int64_t ts_s = (int64_t)atoll(tsp);

        /* Decode payload */
        size_t plen = strlen(pp);
        uint8_t *payload = malloc(plen + 1);
        if (!payload) continue;
        int dlen = b64_decode(pp, plen, payload, plen);
        if (dlen < 0) { free(payload); continue; }
        payload[dlen] = '\0';

        on_msg(tp, (const char *)payload, (size_t)dlen,
               ts_s * 1000LL, userdata);
        free(payload);
        count++;
    }

    fclose(fp);
    LOG_INFO("persist: restored %d messages from %s", count, path);
    return count;
}
