#pragma once
#include <stddef.h>
#include <stdint.h>

int ril_ussd_decode(const uint8_t *p, size_t n, uint8_t *out, size_t cap);
int ril_stk_alpha(const uint8_t *p, size_t n, uint8_t *out, size_t cap);
