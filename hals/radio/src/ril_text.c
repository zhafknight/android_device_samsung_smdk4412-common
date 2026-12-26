#include "ril_text.h"

static uint16_t gsm(uint8_t c, int escape) {
    static const uint16_t low[] = {
        '@',0xa3,'$',0xa5,0xe8,0xe9,0xf9,0xec,0xf2,0xc7,10,0xd8,0xf8,13,0xc5,0xe5,
        0x394,'_',0x3a6,0x393,0x39b,0x3a9,0x3a0,0x3a8,0x3a3,0x398,0x39e,0,0xc6,0xe6,0xdf,0xc9
    };
    static const uint16_t upper[] = {0xc4,0xd6,0xd1,0xdc,0xa7,0xbf};
    static const uint16_t lower[] = {0xe4,0xf6,0xf1,0xfc,0xe0};
    if (escape) {
        switch (c) {
        case 10: return 12;
        case 20: return '^';
        case 40: return '{';
        case 41: return '}';
        case 47: return '\\';
        case 60: return '[';
        case 61: return '~';
        case 62: return ']';
        case 64: return '|';
        case 101: return 0x20ac;
        default: return 0xfffd;
        }
    }
    if (c < 32) return low[c];
    if (c == 36) return 0xa4;
    if (c == 64) return 0xa1;
    if (c >= 91 && c <= 96) return upper[c-91];
    if (c >= 123 && c < 128) return lower[c-123];
    return c;
}

enum alphabet { PACKED, OCTETS, UCS2, SIM, COMPRESSED };

static int decode(const uint8_t *p, size_t n, enum alphabet alphabet, uint16_t base,
                  uint8_t *out, size_t cap) {
    size_t pos = 0;
    int escape = 0;
    if (alphabet == UCS2 && (n & 1)) return -1;
    size_t count = alphabet == PACKED ? n*8/7 : alphabet == UCS2 ? n/2 : n;
    for (size_t i = 0; i < count; ++i) {
        uint16_t c;
        if (alphabet == UCS2) {
            c = ((uint16_t)p[2*i] << 8) | p[2*i+1];
        } else if (alphabet == OCTETS) {
            c = p[i];
        } else if (alphabet == COMPRESSED && (p[i] & 128)) {
            if (base > 65535 - (p[i] & 127)) return -1;
            c = base + (p[i] & 127);
        } else {
            uint8_t v;
            if (alphabet == PACKED) {
                size_t b = i*7/8;
                unsigned shift = (i*7) & 7;
                unsigned bits = p[b];
                if (b+1 < n) bits |= (unsigned)p[b+1] << 8;
                v = (bits >> shift) & 127;
                if (i+1 == count && !(count & 7) && v == 13) break;
            } else {
                v = p[i];
                if (v == 255) break;
            }
            if (!escape && v == 27) { escape = 1; continue; }
            c = gsm(v, escape);
            escape = 0;
        }
        if (!c || c == 0xffff) break;
        if (c >= 0xd800 && c <= 0xdfff) return -1;
        size_t bytes = c < 128 ? 1 : c < 2048 ? 2 : 3;
        if (cap - pos < bytes) return -1;
        if (bytes == 3) {
            out[pos++] = 0xe0 | (c >> 12);
            out[pos++] = 0x80 | ((c >> 6) & 63);
        } else if (bytes == 2) out[pos++] = 0xc0 | (c >> 6);
        out[pos++] = bytes == 1 ? c : 0x80 | (c & 63);
    }
    return escape ? -1 : (int)pos;
}

int ril_ussd_decode(const uint8_t *p, size_t n, uint8_t *out, size_t cap) {
    if (!p || !out || !cap || !n || p[0] < 1 || p[0] > 6) return -1;
    out[0] = p[0] - 1;
    if (n == 1 && p[0] >= 3) return 1;
    if (n < 3 || p[2] > n-3) return -1;
    uint8_t dcs = p[1];
    enum alphabet alphabet = PACKED;
    if (dcs == 8 || dcs == 0x11 || (dcs & 0xec) == 0x48) alphabet = UCS2;
    else if ((dcs & 0xec) == 0x44 || (dcs & 0xf4) == 0xf4 || dcs == 4) alphabet = OCTETS;
    size_t skip = dcs == 0x11 ? 2 : 0;
    if (p[2] < skip) return -1;
    int len = decode(p+3+skip, p[2]-skip, alphabet, 0, out+1, cap-1);
    return len < 0 ? -1 : len+1;
}

static int alpha(const uint8_t *p, size_t n, uint8_t *out, size_t cap) {
    if (!n) return 0;
    if (*p == 0x80) {
        ++p; --n;
        if ((n & 1) && p[n-1] == 255) --n;
        return decode(p, n, UCS2, 0, out, cap);
    }
    if (*p == 0x81 || *p == 0x82) {
        size_t start = *p == 0x81 ? 3 : 4;
        if (n < start || p[1] > n-start) return -1;
        uint16_t base = start == 3 ? p[2] << 7 : (p[2] << 8) | p[3];
        return decode(p+start, p[1], COMPRESSED, base, out, cap);
    }
    return decode(p, n, SIM, 0, out, cap);
}

int ril_stk_alpha(const uint8_t *p, size_t n, uint8_t *out, size_t cap) {
    if (!p || !out || n < 2) return -1;
    if (p[0] <= 2 && p[1] == n-2) { p += 2; n -= 2; }
    else if (p[0] == n-1 && p[1] <= 3) { p += 2; n -= 2; }
    const uint8_t *label = NULL;
    size_t size = 0;
    while (n) {
        if (n < 2) return -1;
        uint8_t tag = p[0] & 127;
        size_t len = p[1];
        p += 2; n -= 2;
        if (len == 0x81 && n) { len = *p++; --n; }
        else if (len == 0x82 && n >= 2) { len = (p[0] << 8) | p[1]; p += 2; n -= 2; }
        else if (len >= 128) return -1;
        if (len > n) return -1;
        if (tag == 5) { label = p; size = len; }
        p += len; n -= len;
    }
    return label ? alpha(label, size, out, cap) : 0;
}
