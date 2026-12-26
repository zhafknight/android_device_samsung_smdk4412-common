#include "ril_cb.h"

#include <pthread.h>
#include <string.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct ril_cb_entry ranges[RIL_CB_MAX_RANGES];
static size_t range_count;
static uint8_t enabled, max_ids;
static int configured;

void ril_cb_reset(void) {
    pthread_mutex_lock(&lock);
    range_count = max_ids = enabled = configured = 0;
    pthread_mutex_unlock(&lock);
}

int ril_cb_valid_response(const struct sipc4_packet *p) {
    if (!p || p->group != 4 || p->index != 14 || p->type != 2 ||
        !p->payload || p->payload_size < 4) return 0;
    const uint8_t *b = p->payload;
    return b[3] <= b[2] && b[3] <= RIL_CB_MAX_RANGES && p->payload_size >= 4u + 2u*b[3];
}

void ril_cb_observe(const struct sipc4_packet *p) {
    if (!ril_cb_valid_response(p)) return;
    const uint8_t *b = p->payload;
    pthread_mutex_lock(&lock);
    max_ids = b[2];
    if (!configured) {
        enabled = b[0];
        range_count = 0;
        if (b[1] == 1 || b[1] == 0xb0) {
            ranges[range_count++] = (struct ril_cb_entry){0, 65535, 0, 255, 1};
        } else if (b[1] == 0xa0) {
            ranges[range_count++] = (struct ril_cb_entry){0x1112, 0x18ff, 0, 255, 1};
        } else {
            for (size_t i = 0; i < b[3]; ++i) {
                int id = b[4 + 2*i] | (b[5 + 2*i] << 8);
                if (id != 65535) ranges[range_count++] = (struct ril_cb_entry){id, id, 0, 255, 1};
            }
        }
    }
    pthread_mutex_unlock(&lock);
}

int ril_cb_apply_config(const struct ril_cb_entry *entries, size_t count) {
    if (count > RIL_CB_MAX_RANGES || (!entries && count)) return 2;
    for (size_t i = 0; i < count; ++i) {
        const struct ril_cb_entry *e = &entries[i];
        if (e->from < 0 || e->to > 65535 || e->to < e->from || e->selected > 1 ||
            e->dcs_from < 0 || e->dcs_to > 255 || e->dcs_to < e->dcs_from) return 2;
    }
    pthread_mutex_lock(&lock);
    if (count) memcpy(ranges, entries, count * sizeof(*ranges));
    range_count = count;
    configured = 1;
    pthread_mutex_unlock(&lock);
    return 0;
}

size_t ril_cb_snapshot(void *output, size_t capacity) {
    pthread_mutex_lock(&lock);
    size_t size = range_count * sizeof(*ranges);
    if (size && output && size <= capacity) memcpy(output, ranges, size);
    pthread_mutex_unlock(&lock);
    return size;
}

int ril_cb_accept(const uint8_t *pdu, size_t length) {
    if (!pdu || length < 6) return 0;
    int umts = length > 88 && pdu[0] == 1;
    int id = umts ? (pdu[1] << 8) | pdu[2] : (pdu[2] << 8) | pdu[3];
    int dcs = pdu[umts ? 5 : 4];
    int primary = !umts && length <= 56 && id >= 0x1100 && id <= 0x1107;
    pthread_mutex_lock(&lock);
    int match = !configured;
    for (size_t i = 0; i < range_count; ++i) {
        const struct ril_cb_entry *e = &ranges[i];
        if (id >= e->from && id <= e->to &&
            (primary || (dcs >= e->dcs_from && dcs <= e->dcs_to))) match = e->selected;
    }
    int accept = enabled != 2 && match;
    pthread_mutex_unlock(&lock);
    return accept;
}

static size_t serialize(uint8_t enable, uint8_t selection, const uint8_t *ids,
                        size_t count, uint8_t *payload, size_t capacity) {
    size_t length = 3u + 2u * max_ids;
    if (!payload || length > capacity || count > max_ids) return 0;
    memset(payload, 0xff, length);
    payload[0] = enable;
    payload[1] = selection;
    payload[2] = max_ids;
    if (count && selection != 1 && selection != 0xb0) memcpy(payload + 3, ids, 2 * count);
    return length;
}

size_t ril_cb_build_activation(int active, uint8_t *payload, size_t capacity) {
    uint8_t ids[510];
    size_t count = 0;
    int etws = 0, cmas = 0, normal = 0, overflow = 0;
    pthread_mutex_lock(&lock);
    for (size_t i = 0; i < range_count; ++i) {
        const struct ril_cb_entry *e = &ranges[i];
        if (!e->selected) continue;
        etws |= e->from <= 0x1107 && e->to >= 0x1100;
        cmas |= e->from <= 0x18ff && e->to >= 0x1112;
        normal |= e->from < 0x1100 || e->to > 0x18ff ||
                  (e->from <= 0x1111 && e->to >= 0x1108);
        for (int id = e->from; id <= e->to; ++id) {
            if (count == max_ids || id == 65535) { overflow = 1; break; }
            ids[2*count] = (uint8_t)id;
            ids[2*count+1] = (uint8_t)(id >> 8);
            ++count;
        }
    }
    uint8_t selection = etws ? 1 : cmas ? (normal ? 0xb0 : 0xa0) : overflow ? 1 : 2;
    uint8_t enable = active && (etws || cmas || normal || !configured) ? 1 : 2;
    if (!configured && !range_count) selection = 1;
    size_t len = serialize(enable, selection, ids, count, payload, capacity);
    pthread_mutex_unlock(&lock);
    return len;
}

void ril_cb_activated(uint8_t value) {
    pthread_mutex_lock(&lock);
    enabled = value;
    pthread_mutex_unlock(&lock);
}

size_t ril_cb_set_config(uint8_t enable, uint8_t selection, uint8_t count,
                         const uint8_t *ids, size_t id_bytes, int have_ids,
                         uint8_t *payload, size_t capacity) {
    if (have_ids && (!ids || id_bytes < 2u * count)) return 0;
    pthread_mutex_lock(&lock);
    size_t size = serialize(enable, selection, ids, have_ids ? count : 0, payload, capacity);
    pthread_mutex_unlock(&lock);
    return size;
}
