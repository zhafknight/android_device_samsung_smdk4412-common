#pragma once
#include <stddef.h>
#include <stdint.h>
#include "sipc4.h"

#define RIL_CB_MAX_RANGES 128
struct ril_cb_entry { int from, to, dcs_from, dcs_to; unsigned char selected; };

void ril_cb_reset(void);
int ril_cb_valid_response(const struct sipc4_packet *packet);
void ril_cb_observe(const struct sipc4_packet *packet);
int ril_cb_apply_config(const struct ril_cb_entry *entries, size_t count);
size_t ril_cb_snapshot(void *output, size_t capacity);
int ril_cb_accept(const uint8_t *pdu, size_t length);
size_t ril_cb_build_activation(int active, uint8_t *payload, size_t capacity);
size_t ril_cb_set_config(uint8_t enable, uint8_t selection, uint8_t count,
                         const uint8_t *ids, size_t id_bytes, int have_ids,
                         uint8_t *payload, size_t capacity);
void ril_cb_activated(uint8_t value);
