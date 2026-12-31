/**
 * @file wpa.c
 * @brief Мини-WPA2-PSK: SHA-1, HMAC-SHA1, PBKDF2, PRF-384, AES-128, AES-CCM,
 *        AES Key Wrap и минимальный supplicant 4-way handshake.
 */
#include "wpa.h"
#include "../../video/video.h"
#include "../../drivers/pit.h"

/* ====================================================================== */
/*  Вспомогательные функции                                                */
/* ====================================================================== */

static void wp_copy(uint8_t *d, const uint8_t *s, size_t n) {
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}
static void wp_zero(uint8_t *d, size_t n) {
    for (size_t i = 0; i < n; i++) d[i] = 0;
}
static int wp_ct_equal(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}
static uint16_t wp_be16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}
static void wp_put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}
static uint32_t wp_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}
static void wp_put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
static void wp_put_be64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (56 - 8 * i));
}

/* ====================================================================== */
/*  SHA-1                                                                  */
/* ====================================================================== */

typedef struct {
    uint32_t h[5];
    uint64_t total;
    uint8_t  buf[64];
    size_t   used;
} sha1_ctx;

static uint32_t rol32(uint32_t x, int n) {
    return (x << n) | (x >> (32 - n));
}

static void sha1_block(sha1_ctx *c, const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = wp_be32(p + i * 4);
    for (int i = 16; i < 80; i++)
        w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    uint32_t a = c->h[0], b = c->h[1], e = c->h[4];
    uint32_t cc = c->h[2], d = c->h[3];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b & cc) | ((~b) & d);        k = 0x5A827999; }
        else if (i < 40) { f = b ^ cc ^ d;                   k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8F1BBCDC; }
        else             { f = b ^ cc ^ d;                   k = 0xCA62C1D6; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = rol32(b, 30); b = a; a = t;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

static void sha1_init(sha1_ctx *c) {
    c->h[0] = 0x67452301; c->h[1] = 0xEFCDAB89; c->h[2] = 0x98BADCFE;
    c->h[3] = 0x10325476; c->h[4] = 0xC3D2E1F0;
    c->total = 0; c->used = 0;
}

static void sha1_update(sha1_ctx *c, const uint8_t *d, size_t n) {
    c->total += n;
    while (n) {
        size_t take = 64 - c->used;
        if (take > n) take = n;
        wp_copy(c->buf + c->used, d, take);
        c->used += take; d += take; n -= take;
        if (c->used == 64) { sha1_block(c, c->buf); c->used = 0; }
    }
}

static void sha1_final(sha1_ctx *c, uint8_t out[20]) {
    uint64_t bits = c->total * 8;
    uint8_t pad[72];
    size_t padlen = (c->used < 56) ? (56 - c->used) : (120 - c->used);
    wp_zero(pad, sizeof(pad));
    pad[0] = 0x80;
    for (int i = 0; i < 8; i++) pad[padlen + i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_update(c, pad, padlen + 8);
    for (int i = 0; i < 5; i++) {
        out[i * 4]     = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)c->h[i];
    }
}

void wpa_sha1(const uint8_t *data, size_t len, uint8_t out[20]) {
    sha1_ctx c;
    sha1_init(&c);
    sha1_update(&c, data, len);
    sha1_final(&c, out);
}

/* HMAC-SHA1 с обновлением по частям (нужно для EAPOL MIC с нулевым полем). */
typedef struct {
    sha1_ctx inner;
    uint8_t  opad[64];
} hmac_ctx;

static void hmac_init(hmac_ctx *h, const uint8_t *key, size_t key_len) {
    uint8_t k[64];
    wp_zero(k, sizeof(k));
    if (key_len > 64) {
        uint8_t t[20];
        wpa_sha1(key, key_len, t);
        wp_copy(k, t, 20);
    } else {
        wp_copy(k, key, key_len);
    }
    uint8_t ipad[64];
    for (int i = 0; i < 64; i++) {
        ipad[i] = (uint8_t)(k[i] ^ 0x36);
        h->opad[i] = (uint8_t)(k[i] ^ 0x5C);
    }
    sha1_init(&h->inner);
    sha1_update(&h->inner, ipad, 64);
}

static void hmac_update(hmac_ctx *h, const uint8_t *d, size_t n) {
    sha1_update(&h->inner, d, n);
}

static void hmac_final(hmac_ctx *h, uint8_t out[20]) {
    uint8_t ih[20];
    sha1_final(&h->inner, ih);
    sha1_ctx o;
    sha1_init(&o);
    sha1_update(&o, h->opad, 64);
    sha1_update(&o, ih, 20);
    sha1_final(&o, out);
}

void wpa_hmac_sha1(const uint8_t *key, size_t key_len,
                   const uint8_t *data, size_t len, uint8_t out[20]) {
    hmac_ctx h;
    hmac_init(&h, key, key_len);
    hmac_update(&h, data, len);
    hmac_final(&h, out);
}

/* ====================================================================== */
/*  PBKDF2-HMAC-SHA1 и WPA2-PSK                                            */
/* ====================================================================== */

void wpa_pbkdf2_sha1(const uint8_t *pass, size_t pass_len,
                     const uint8_t *salt, size_t salt_len,
                     uint32_t iterations, uint8_t *out, size_t out_len) {
    uint8_t u[20], t[20];
    uint32_t block = 1;
    size_t pos = 0;

    while (pos < out_len) {
        uint8_t ibuf[4];
        wp_put_be32(ibuf, block);
        hmac_ctx h;
        hmac_init(&h, pass, pass_len);
        hmac_update(&h, salt, salt_len);
        hmac_update(&h, ibuf, 4);
        hmac_final(&h, u);
        wp_copy(t, u, 20);

        for (uint32_t it = 1; it < iterations; it++) {
            uint8_t prev[20];
            wp_copy(prev, u, 20);
            wpa_hmac_sha1(pass, pass_len, prev, 20, u);
            for (int i = 0; i < 20; i++) t[i] ^= u[i];
        }
        size_t take = out_len - pos;
        if (take > 20) take = 20;
        wp_copy(out + pos, t, take);
        pos += take;
        block++;
    }
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int wpa_pmk_from_psk(const uint8_t *pass, size_t pass_len,
                     const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32]) {
    if (pass_len == 64) {
        int ok = 1;
        for (int i = 0; i < 32; i++) {
            int hi = hexval(pass[i * 2]), lo = hexval(pass[i * 2 + 1]);
            if (hi < 0 || lo < 0) { ok = 0; break; }
            pmk[i] = (uint8_t)((hi << 4) | lo);
        }
        if (ok) return 0;
    }
    if (pass_len < 8 || pass_len > 63 || ssid_len < 1 || ssid_len > 32)
        return -1;
    wpa_pbkdf2_sha1(pass, pass_len, ssid, ssid_len, 4096, pmk, 32);
    return 0;
}

/* IEEE 802.11i PRF (SHA-1): HMAC-SHA1(PMK, label||0||data||counter). */
static void wpa_prf(const uint8_t pmk[32], const char *label,
                    const uint8_t *data, size_t data_len,
                    uint8_t *out, size_t out_len) {
    size_t label_len = 0;
    while (label[label_len]) label_len++;
    label_len++;                                   /* включая нулевой байт */
    uint8_t counter = 0;
    size_t pos = 0;
    while (pos < out_len) {
        hmac_ctx h;
        hmac_init(&h, pmk, 32);
        hmac_update(&h, (const uint8_t *)label, label_len);
        hmac_update(&h, data, data_len);
        hmac_update(&h, &counter, 1);
        uint8_t hash[20];
        hmac_final(&h, hash);
        size_t take = out_len - pos;
        if (take > 20) take = 20;
        wp_copy(out + pos, hash, take);
        pos += take;
        counter++;
    }
}

static void wp_sort6(const uint8_t *a, const uint8_t *b,
                     const uint8_t **lo, const uint8_t **hi) {
    int cmp = 0;
    for (int i = 0; i < 6 && cmp == 0; i++) {
        if (a[i] < b[i]) cmp = -1;
        else if (a[i] > b[i]) cmp = 1;
    }
    if (cmp <= 0) { *lo = a; *hi = b; } else { *lo = b; *hi = a; }
}
static void wp_sort32(const uint8_t *a, const uint8_t *b,
                      const uint8_t **lo, const uint8_t **hi) {
    int cmp = 0;
    for (int i = 0; i < 32 && cmp == 0; i++) {
        if (a[i] < b[i]) cmp = -1;
        else if (a[i] > b[i]) cmp = 1;
    }
    if (cmp <= 0) { *lo = a; *hi = b; } else { *lo = b; *hi = a; }
}

void wpa_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t sa[6],
             const uint8_t anonce[32], const uint8_t snonce[32],
             uint8_t ptk[WPA_PTK_LEN]) {
    const uint8_t *alo, *ahi, *nlo, *nhi;
    wp_sort6(aa, sa, &alo, &ahi);
    wp_sort32(anonce, snonce, &nlo, &nhi);
    uint8_t data[76];
    wp_copy(data, alo, 6);
    wp_copy(data + 6, ahi, 6);
    wp_copy(data + 12, nlo, 32);
    wp_copy(data + 44, nhi, 32);
    wpa_prf(pmk, "Pairwise key expansion", data, sizeof(data), ptk, WPA_PTK_LEN);
}

/* ====================================================================== */
/*  AES-128 (шифрование и расшифрование одного блока)                      */
/* ====================================================================== */

static const uint8_t aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static uint8_t xtime(uint8_t x) {
    return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0));
}
static uint8_t gf_mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return r;
}
static uint32_t subword(uint32_t w) {
    return ((uint32_t)aes_sbox[(w >> 24) & 0xFF] << 24) |
           ((uint32_t)aes_sbox[(w >> 16) & 0xFF] << 16) |
           ((uint32_t)aes_sbox[(w >> 8) & 0xFF] << 8) |
           (uint32_t)aes_sbox[w & 0xFF];
}
static uint32_t rotword(uint32_t w) {
    return (w << 8) | (w >> 24);
}

static void aes_expand_key(const uint8_t key[16], uint32_t rk[44]) {
    for (int i = 0; i < 4; i++) rk[i] = wp_be32(key + i * 4);
    uint8_t rcon = 0x01;
    for (int i = 4; i < 44; i++) {
        uint32_t t = rk[i - 1];
        if (i % 4 == 0) {
            t = subword(rotword(t)) ^ ((uint32_t)rcon << 24);
            rcon = xtime(rcon);
        }
        rk[i] = rk[i - 4] ^ t;
    }
}

static void aes_add_round_key(uint8_t st[16], const uint32_t rk[44], int round) {
    for (int c = 0; c < 4; c++) {
        uint32_t w = rk[round * 4 + c];
        st[c * 4 + 0] ^= (uint8_t)(w >> 24);
        st[c * 4 + 1] ^= (uint8_t)(w >> 16);
        st[c * 4 + 2] ^= (uint8_t)(w >> 8);
        st[c * 4 + 3] ^= (uint8_t)w;
    }
}

static void aes_encrypt_block(const uint8_t key[16], const uint8_t in[16],
                              uint8_t out[16]) {
    uint32_t rk[44];
    aes_expand_key(key, rk);
    uint8_t st[16];
    wp_copy(st, in, 16);
    aes_add_round_key(st, rk, 0);
    for (int round = 1; round <= 10; round++) {
        for (int i = 0; i < 16; i++) st[i] = aes_sbox[st[i]];
        /* ShiftRows: состояние хранится по столбцам (st[col*4 + row]) */
        uint8_t t[16];
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++)
                t[c * 4 + r] = st[((c + r) % 4) * 4 + r];
        wp_copy(st, t, 16);
        if (round != 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t a0 = st[c * 4 + 0], a1 = st[c * 4 + 1];
                uint8_t a2 = st[c * 4 + 2], a3 = st[c * 4 + 3];
                st[c * 4 + 0] = xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3;
                st[c * 4 + 1] = a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3;
                st[c * 4 + 2] = a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3);
                st[c * 4 + 3] = (xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3);
            }
        }
        aes_add_round_key(st, rk, round);
    }
    wp_copy(out, st, 16);
}

static void aes_decrypt_block(const uint8_t key[16], const uint8_t in[16],
                              uint8_t out[16]) {
    uint8_t inv_sbox[256];
    for (int i = 0; i < 256; i++) inv_sbox[aes_sbox[i]] = (uint8_t)i;

    uint32_t rk[44];
    aes_expand_key(key, rk);
    uint8_t st[16];
    wp_copy(st, in, 16);
    aes_add_round_key(st, rk, 10);
    for (int round = 9; round >= 0; round--) {
        /* InvShiftRows */
        uint8_t t[16];
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++)
                t[c * 4 + r] = st[((c - r + 4) % 4) * 4 + r];
        wp_copy(st, t, 16);
        /* InvSubBytes */
        for (int i = 0; i < 16; i++) st[i] = inv_sbox[st[i]];
        aes_add_round_key(st, rk, round);
        if (round != 0) {
            for (int c = 0; c < 4; c++) {
                uint8_t a0 = st[c * 4 + 0], a1 = st[c * 4 + 1];
                uint8_t a2 = st[c * 4 + 2], a3 = st[c * 4 + 3];
                st[c * 4 + 0] = gf_mul(a0, 0x0e) ^ gf_mul(a1, 0x0b) ^
                                gf_mul(a2, 0x0d) ^ gf_mul(a3, 0x09);
                st[c * 4 + 1] = gf_mul(a0, 0x09) ^ gf_mul(a1, 0x0e) ^
                                gf_mul(a2, 0x0b) ^ gf_mul(a3, 0x0d);
                st[c * 4 + 2] = gf_mul(a0, 0x0d) ^ gf_mul(a1, 0x09) ^
                                gf_mul(a2, 0x0e) ^ gf_mul(a3, 0x0b);
                st[c * 4 + 3] = gf_mul(a0, 0x0b) ^ gf_mul(a1, 0x0d) ^
                                gf_mul(a2, 0x09) ^ gf_mul(a3, 0x0e);
            }
        }
    }
    wp_copy(out, st, 16);
}

void wpa_aes128_block(const uint8_t key[16], const uint8_t in[16],
                      uint8_t out[16], int decrypt) {
    if (decrypt) aes_decrypt_block(key, in, out);
    else         aes_encrypt_block(key, in, out);
}

/* ====================================================================== */
/*  AES Key Wrap (RFC 3394)                                                */
/* ====================================================================== */

int wpa_aes_key_wrap(const uint8_t kek[16], const uint8_t *plain,
                     size_t plain_len, uint8_t *out) {
    if (!plain || !out || plain_len < 8 || (plain_len % 8) != 0)
        return -1;
    size_t n = plain_len / 8;
    if (n > 64) return -1;
    uint8_t a[8];
    for (int i = 0; i < 8; i++) a[i] = 0xA6;
    for (size_t i = 0; i < n; i++) wp_copy(out + 8 + i * 8, plain + i * 8, 8);

    for (int j = 0; j < 6; j++) {
        for (size_t i = 1; i <= n; i++) {
            uint8_t blk[16], enc[16];
            wp_copy(blk, a, 8);
            wp_copy(blk + 8, out + 8 + (i - 1) * 8, 8);
            aes_encrypt_block(kek, blk, enc);
            uint64_t t = (uint64_t)n * (uint64_t)j + (uint64_t)i;
            uint8_t tb[8];
            wp_put_be64(tb, t);
            for (int k = 0; k < 8; k++) a[k] = enc[k] ^ tb[k];
            wp_copy(out + 8 + (i - 1) * 8, enc + 8, 8);
        }
    }
    wp_copy(out, a, 8);
    return 0;
}

int wpa_aes_key_unwrap(const uint8_t kek[16], const uint8_t *wrapped,
                       size_t wrapped_len, uint8_t *out) {
    if (!wrapped || !out || wrapped_len < 16 || (wrapped_len % 8) != 0)
        return -1;
    size_t n = wrapped_len / 8 - 1;
    if (n > 64) return -1;
    uint8_t a[8];
    wp_copy(a, wrapped, 8);
    for (size_t i = 0; i < n; i++)
        wp_copy(out + i * 8, wrapped + 8 + i * 8, 8);

    for (int j = 5; j >= 0; j--) {
        for (size_t i = n; i >= 1; i--) {
            uint64_t t = (uint64_t)n * (uint64_t)j + (uint64_t)i;
            uint8_t tb[8], blk[16], dec[16];
            wp_put_be64(tb, t);
            for (int k = 0; k < 8; k++) blk[k] = a[k] ^ tb[k];
            wp_copy(blk + 8, out + (i - 1) * 8, 8);
            aes_decrypt_block(kek, blk, dec);
            wp_copy(a, dec, 8);
            wp_copy(out + (i - 1) * 8, dec + 8, 8);
        }
    }
    static const uint8_t check[8] = { 0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6 };
    if (!wp_ct_equal(a, check, 8)) {
        wp_zero(out, wrapped_len - 8);
        return -1;
    }
    return 0;
}

/* ====================================================================== */
/*  AES-CCM (CCMP): 13-байтовый nonce, 8-байтовый tag                     */
/* ====================================================================== */

/* Вычислить CBC-MAC по B0 || AAD || plain. */
static void ccm_cbc_mac(const uint8_t key[16], const uint8_t nonce[13],
                        const uint8_t *aad, size_t aad_len,
                        const uint8_t *plain, size_t len, uint8_t x[16]) {
    uint8_t b[16], e[16];
    wp_zero(x, 16);

    uint8_t flags = (uint8_t)((aad_len ? 0x40 : 0) | (3 << 3) | 1);
    b[0] = flags;
    wp_copy(b + 1, nonce, 13);
    wp_put_be16(b + 14, (uint16_t)len);
    for (int i = 0; i < 16; i++) e[i] = (uint8_t)(x[i] ^ b[i]);
    aes_encrypt_block(key, e, x);

    if (aad_len) {
        size_t pos = 0;
        int first = 1;
        while (pos < aad_len) {
            size_t chunk = 14;                /* 2 байта длины + данные */
            if (!first) chunk = 16;
            size_t rem = aad_len - pos;
            if (rem < chunk) chunk = rem;
            wp_zero(b, 16);
            if (first) {
                wp_put_be16(b, (uint16_t)aad_len);
                wp_copy(b + 2, aad, chunk);
                first = 0;
            } else {
                wp_copy(b, aad + pos, chunk);
            }
            pos += chunk;
            for (int i = 0; i < 16; i++) e[i] = (uint8_t)(x[i] ^ b[i]);
            aes_encrypt_block(key, e, x);
        }
    }

    size_t pos = 0;
    while (pos < len) {
        size_t chunk = len - pos;
        if (chunk > 16) chunk = 16;
        wp_zero(b, 16);
        wp_copy(b, plain + pos, chunk);
        for (int i = 0; i < 16; i++) e[i] = (uint8_t)(x[i] ^ b[i]);
        aes_encrypt_block(key, e, x);
        pos += chunk;
    }
}

static void ccm_ctr(const uint8_t key[16], const uint8_t nonce[13],
                    const uint8_t *in, size_t len, uint8_t *out) {
    uint8_t a[16], s[16];
    a[0] = 0x01;                                 /* L-1 = 1 */
    wp_copy(a + 1, nonce, 13);
    uint16_t ctr = 1;
    size_t pos = 0;
    while (pos < len) {
        wp_put_be16(a + 14, ctr++);
        aes_encrypt_block(key, a, s);
        size_t chunk = len - pos;
        if (chunk > 16) chunk = 16;
        for (size_t i = 0; i < chunk; i++) out[pos + i] = (uint8_t)(in[pos + i] ^ s[i]);
        pos += chunk;
    }
}

/* Тег CCM = CBC-MAC xor E(K, A0)[0..8]. */
static void ccm_tag(const uint8_t key[16], const uint8_t nonce[13],
                    const uint8_t *aad, size_t aad_len,
                    const uint8_t *plain, size_t len, uint8_t tag[8]) {
    uint8_t x[16], a0[16], s0[16];
    ccm_cbc_mac(key, nonce, aad, aad_len, plain, len, x);

    /* S0 = E(K, A0), где A0 = (L-1) || nonce || 0 (счётчик 0). */
    a0[0] = 0x01;
    wp_copy(a0 + 1, nonce, 13);
    wp_put_be16(a0 + 14, 0);
    aes_encrypt_block(key, a0, s0);
    for (int i = 0; i < 8; i++) tag[i] = (uint8_t)(x[i] ^ s0[i]);
}

int wpa_ccmp_seal(const uint8_t key[16], const uint8_t nonce[13],
                  const uint8_t *aad, size_t aad_len,
                  const uint8_t *plain, size_t len,
                  uint8_t *cipher, uint8_t tag[8]) {
    if (len > 0xFFFF || aad_len > 0xFEFF) return -1;
    if (!cipher || !tag) return -1;
    ccm_tag(key, nonce, aad, aad_len, plain, len, tag);
    ccm_ctr(key, nonce, plain, len, cipher);
    return 0;
}

int wpa_ccmp_open(const uint8_t key[16], const uint8_t nonce[13],
                  const uint8_t *aad, size_t aad_len,
                  const uint8_t *cipher, size_t len,
                  const uint8_t tag[8], uint8_t *plain) {
    if (len > 0xFFFF || aad_len > 0xFEFF) return -1;
    if (!plain || !tag) return -1;
    ccm_ctr(key, nonce, cipher, len, plain);
    uint8_t expect[8];
    ccm_tag(key, nonce, aad, aad_len, plain, len, expect);
    if (!wp_ct_equal(expect, tag, 8)) {
        wp_zero(plain, len);
        return -1;
    }
    return 0;
}

/* ====================================================================== */
/*  EAPOL-Key                                                              */
/* ====================================================================== */

#define EAPOL_KEY_MIC_OFF   81
#define EAPOL_KEY_DATALEN_OFF 97
#define EAPOL_KEY_DATA_OFF  99

int wpa_eapol_key_mic(const uint8_t kck[16], const uint8_t *frame,
                      size_t len, uint8_t mic[16]) {
    if (!frame || len < EAPOL_KEY_DATA_OFF) return -1;
    static const uint8_t zeros[16] = { 0 };
    hmac_ctx h;
    hmac_init(&h, kck, 16);
    hmac_update(&h, frame, EAPOL_KEY_MIC_OFF);
    hmac_update(&h, zeros, 16);
    hmac_update(&h, frame + EAPOL_KEY_MIC_OFF + 16,
                len - (EAPOL_KEY_MIC_OFF + 16));
    uint8_t hash[20];
    hmac_final(&h, hash);
    wp_copy(mic, hash, 16);
    return 0;
}

static uint16_t key_info(const uint8_t *f) { return wp_be16(f + 5); }

static int key_is_eapol(const uint8_t *e, size_t len) {
    if (len < EAPOL_KEY_DATA_OFF) return 0;
    if (e[1] != 3) return 0;                    /* EAPOL-Key */
    if (e[4] != 2) return 0;                    /* RSN key descriptor */
    size_t body = wp_be16(e + 2);
    if (body + 4 > len) return 0;
    return 1;
}

static void random_bytes(uint8_t *out, size_t len) {
    static uint32_t counter;
    uint8_t seed[32];
    uint32_t tsc_lo, tsc_hi;
    __asm__ volatile("rdtsc" : "=a"(tsc_lo), "=d"(tsc_hi));
    uint64_t tsc = ((uint64_t)tsc_hi << 32) | tsc_lo;
    uint32_t ticks = pit_get_ticks();
    for (int i = 0; i < 8; i++) seed[i] = (uint8_t)(tsc >> (i * 8));
    for (int i = 0; i < 4; i++) seed[8 + i] = (uint8_t)(ticks >> (i * 8));
    for (int i = 0; i < 4; i++) seed[12 + i] = (uint8_t)(counter >> (i * 8));
    counter++;
    for (int i = 0; i < 8; i++) seed[16 + i] = (uint8_t)((uintptr_t)out >> ((i % 4) * 8));
    uint8_t h[20];
    wpa_sha1(seed, sizeof(seed), h);
    size_t pos = 0;
    while (pos < len) {
        size_t take = len - pos;
        if (take > 20) take = 20;
        wp_copy(out + pos, h, take);
        pos += take;
        if (pos < len) { counter++; wpa_sha1(h, 20, h); }
    }
}

static void supp_init_common(struct wpa_supplicant *w, const uint8_t sta[6],
                             const uint8_t ap[6], const uint8_t pmk[32]) {
    wp_zero((uint8_t *)w, sizeof(*w));
    wp_copy(w->sta, sta, 6);
    wp_copy(w->ap, ap, 6);
    wp_copy(w->pmk, pmk, 32);
    w->state = WPA_STATE_IDLE;
}

void wpa_supp_init_pmk(struct wpa_supplicant *w, const uint8_t sta[6],
                       const uint8_t ap[6], const uint8_t pmk[32]) {
    supp_init_common(w, sta, ap, pmk);
}

int wpa_supp_init(struct wpa_supplicant *w, const uint8_t sta[6],
                  const uint8_t ap[6], const uint8_t *ssid, int ssid_len,
                  const char *passphrase) {
    uint8_t pmk[32];
    size_t plen = 0;
    while (passphrase[plen]) plen++;
    if (wpa_pmk_from_psk((const uint8_t *)passphrase, plen, ssid,
                         (size_t)ssid_len, pmk) != 0)
        return -1;
    supp_init_common(w, sta, ap, pmk);
    return 0;
}

void wpa_supp_set_snonce(struct wpa_supplicant *w, const uint8_t snonce[32]) {
    wp_copy(w->snonce, snonce, 32);
    w->have_snonce = 1;
}

/* Собрать EAPOL-Key кадр (без key data) и посчитать MIC. */
static size_t build_key_frame(uint8_t *out, uint8_t version, uint16_t info,
                              const uint8_t replay[8], const uint8_t nonce[32],
                              const uint8_t kck[16]) {
    wp_zero(out, EAPOL_KEY_DATA_OFF);
    out[0] = version;
    out[1] = 3;                                 /* EAPOL-Key */
    wp_put_be16(out + 2, 95);                   /* длина тела без key data */
    out[4] = 2;                                 /* RSN / WPA2 key descriptor */
    wp_put_be16(out + 5, info);
    wp_put_be16(out + 7, 16);                   /* key length: CCMP 128 бит */
    wp_copy(out + 9, replay, 8);
    wp_copy(out + 17, nonce, 32);
    wp_put_be16(out + EAPOL_KEY_DATALEN_OFF, 0);
    uint8_t mic[16];
    if (wpa_eapol_key_mic(kck, out, EAPOL_KEY_DATA_OFF, mic) == 0)
        wp_copy(out + EAPOL_KEY_MIC_OFF, mic, 16);
    return EAPOL_KEY_DATA_OFF;
}

int wpa_supp_handle_m1(struct wpa_supplicant *w, const uint8_t *eapol,
                       size_t len, uint8_t *out, size_t out_cap,
                       size_t *out_len) {
    if (!w || !eapol || !out || !out_len) return -1;
    if (!key_is_eapol(eapol, len)) return -1;
    uint16_t info = key_info(eapol);
    if ((info & 0x0007) != 2) return -1;        /* HMAC-SHA1 + AES (CCMP) */
    if (!(info & 0x0008)) return -1;            /* pairwise */
    if (!(info & 0x0080)) return -1;            /* Ack */
    if (info & 0x0100) return -1;               /* MIC (это не msg1) */
    if (info & 0x0800) return -1;               /* Request */
    if (info & 0x3000) return -1;               /* SMK/encrypted data */
    if (out_cap < EAPOL_KEY_DATA_OFF) return -2;

    wp_copy(w->replay, eapol + 9, 8);
    wp_copy(w->anonce, eapol + 17, 32);
    if (!w->have_snonce)
        random_bytes(w->snonce, 32);
    wpa_ptk(w->pmk, w->ap, w->sta, w->anonce, w->snonce, w->ptk);

    /* Message 2: Key Info = version 2 | Pairwise | MIC */
    size_t n = build_key_frame(out, eapol[0], 0x010A, w->replay,
                               w->snonce, w->ptk + WPA_KCK_OFF);
    w->state = WPA_STATE_WAIT_M3;
    *out_len = n;
    return 0;
}

/* Разобрать KDE (GTK) из расшифрованных key data. */
static int parse_key_data(struct wpa_supplicant *w, const uint8_t *kd, size_t kd_len) {
    size_t pos = 0;
    while (pos + 2 <= kd_len) {
        uint8_t id = kd[pos], l = kd[pos + 1];
        pos += 2;
        if (l > kd_len - pos) break;
        if (id == 0xDD && l >= 6 && kd[pos] == 0x00 && kd[pos + 1] == 0x0F &&
            kd[pos + 2] == 0xAC) {
            uint8_t dtype = kd[pos + 3];
            if (dtype == 1) {               /* Group Key KDE */
                int key_id = wp_be16(kd + pos + 4) & 3;
                size_t glen = (size_t)l - 6;
                if (glen > 0 && glen <= sizeof(w->gtk)) {
                    wp_copy(w->gtk, kd + pos + 6, glen);
                    w->gtk_len = (int)glen;
                    w->gtk_id = key_id;
                    w->gtk_set = 1;
                }
            }
        }
        pos += l;
    }
    return 0;
}

int wpa_supp_handle_m3(struct wpa_supplicant *w, const uint8_t *eapol,
                       size_t len, uint8_t *out, size_t out_cap,
                       size_t *out_len) {
    if (!w || !eapol || !out || !out_len) return -1;
    if (w->state != WPA_STATE_WAIT_M3) return -1;
    if (!key_is_eapol(eapol, len)) return -1;
    if (len > WPA_EAPOL_MAX) return -1;
    uint16_t info = key_info(eapol);
    if ((info & 0x0007) != 2) return -1;
    if (!(info & 0x0008)) return -1;            /* pairwise */
    if (!(info & 0x0080)) return -1;            /* Ack */
    if (!(info & 0x0100)) return -1;            /* MIC */
    if (!(info & 0x0200)) return -1;            /* Secure */
    if (out_cap < EAPOL_KEY_DATA_OFF) return -2;

    /* Replay counter должен увеличиться относительно msg1. */
    uint64_t nr = 0, old = 0;
    for (int i = 0; i < 8; i++) {
        nr = (nr << 8) | eapol[9 + i];
        old = (old << 8) | w->replay[i];
    }
    if (nr <= old) return -3;

    /* Проверить MIC (поле MIC в кадре игнорируется функцией). */
    uint8_t mic[16];
    wpa_eapol_key_mic(w->ptk + WPA_KCK_OFF, eapol, len, mic);
    if (!wp_ct_equal(mic, eapol + EAPOL_KEY_MIC_OFF, 16)) return -4;

    size_t data_len = wp_be16(eapol + EAPOL_KEY_DATALEN_OFF);
    if (data_len > len - EAPOL_KEY_DATA_OFF) return -5;

    w->gtk_set = 0;
    if (data_len > 0) {
        const uint8_t *kd = eapol + EAPOL_KEY_DATA_OFF;
        if (info & 0x1000) {                    /* Encrypted Key Data */
            uint8_t plain[WPA_EAPOL_MAX];
            if (wpa_aes_key_unwrap(w->ptk + WPA_KEK_OFF, kd, data_len, plain) != 0)
                return -6;
            parse_key_data(w, plain, data_len - 8);
        } else {
            parse_key_data(w, kd, data_len);
        }
    }

    wp_copy(w->replay, eapol + 9, 8);
    /* Message 4: version 2 | Pairwise | MIC | Secure, nonce = 0 */
    uint8_t zero_nonce[32];
    wp_zero(zero_nonce, sizeof(zero_nonce));
    size_t n = build_key_frame(out, eapol[0], 0x030A, w->replay,
                               zero_nonce, w->ptk + WPA_KCK_OFF);
    w->state = WPA_STATE_CONNECTED;
    *out_len = n;
    return 0;
}

/* ====================================================================== */
/*  Самопроверка по известным тест-векторам                               */
/* ====================================================================== */

static int hex_to_bytes(const char *hex, uint8_t *out, size_t out_len) {
    size_t n = 0;
    while (hex[n * 2] && hex[n * 2 + 1] && n < out_len) {
        int hi = hexval(hex[n * 2]), lo = hexval(hex[n * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[n] = (uint8_t)((hi << 4) | lo);
        n++;
    }
    return n == out_len ? 0 : -1;
}

static int test_eq(const char *name, const uint8_t *got, const char *exp_hex,
                   size_t len) {
    uint8_t exp[64];
    if (len > sizeof(exp) || hex_to_bytes(exp_hex, exp, len) != 0) return 0;
    if (!wp_ct_equal(got, exp, len)) {
        print_string("wpa self-test FAIL: ");
        print_string(name);
        print_string(" got=");
        static const char hx[] = "0123456789abcdef";
        char h[3] = { 0, 0, 0 };
        for (size_t i = 0; i < len && i < 32; i++) {
            h[0] = hx[got[i] >> 4]; h[1] = hx[got[i] & 15];
            print_string(h);
        }
        print_string(" exp=");
        print_string(exp_hex);
        print_string("\n");
        return 0;
    }
    return 1;
}

int wpa_selftest(void) {
    int ok = 1;
    uint8_t out[128], in[128];

    /* SHA-1("abc") */
    wpa_sha1((const uint8_t *)"abc", 3, out);
    ok &= test_eq("sha1", out, "a9993e364706816aba3e25717850c26c9cd0d89d", 20);

    /* HMAC-SHA1 RFC 2202 #1 */
    uint8_t key[20];
    for (int i = 0; i < 20; i++) key[i] = 0x0b;
    wpa_hmac_sha1(key, 20, (const uint8_t *)"Hi There", 8, out);
    ok &= test_eq("hmac", out, "b617318655057264e28bc0b6fb378c8ef146be00", 20);

    /* PMK: passphrase "password", SSID "IEEE" */
    uint8_t pmk[32];
    if (wpa_pmk_from_psk((const uint8_t *)"password", 8,
                         (const uint8_t *)"IEEE", 4, pmk) != 0) ok = 0;
    ok &= test_eq("pmk", pmk,
                  "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", 32);

    /* PTK (48 байт) для фиксированных MAC и nonce */
    uint8_t aa[6], sa[6], an[32], sn[32], ptk[WPA_PTK_LEN];
    hex_to_bytes("000fb588ac82", aa, 6);
    hex_to_bytes("000fb51c78df", sa, 6);
    for (int i = 0; i < 32; i++) { an[i] = (uint8_t)i; sn[i] = (uint8_t)(32 + i); }
    wpa_ptk(pmk, aa, sa, an, sn, ptk);
    ok &= test_eq("ptk", ptk,
                  "149fe1ac25ef94f2a16f171a57b0bbd06a21e53a8156fea9f5d8025eafc8fed9"
                  "506146feab8c9e4059e4b8f6b8f2b792", 48);

    /* AES-128 FIPS-197 */
    uint8_t k128[16], p128[16], c128[16], d128[16];
    hex_to_bytes("000102030405060708090a0b0c0d0e0f", k128, 16);
    hex_to_bytes("00112233445566778899aabbccddeeff", p128, 16);
    wpa_aes128_block(k128, p128, c128, 0);
    ok &= test_eq("aes-enc", c128, "69c4e0d86a7b0430d8cdb78070b4c55a", 16);
    wpa_aes128_block(k128, c128, d128, 1);
    ok &= test_eq("aes-dec", d128, "00112233445566778899aabbccddeeff", 16);

    /* AES Key Wrap RFC 3394 #1 (unwrap) */
    uint8_t kek[16], wrapped[24], unwrapped[16], wrapped2[24];
    hex_to_bytes("000102030405060708090a0b0c0d0e0f", kek, 16);
    hex_to_bytes("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", wrapped, 24);
    if (wpa_aes_key_unwrap(kek, wrapped, 24, unwrapped) != 0) ok = 0;
    ok &= test_eq("unwrap", unwrapped, "00112233445566778899aabbccddeeff", 16);
    if (wpa_aes_key_wrap(kek, unwrapped, 16, wrapped2) != 0) ok = 0;
    ok &= test_eq("wrap", wrapped2, "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", 24);

    /* AES-CCM RFC 3610 вектор #1: AAD 8, plaintext 23, tag 8 */
    uint8_t ccm_key[16];
    uint8_t nonce[13], aad[16], plain[32], cipher[32], tag[8], dec[32];
    hex_to_bytes("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf", ccm_key, 16);
    hex_to_bytes("00000003020100a0a1a2a3a4a5", nonce, 13);
    hex_to_bytes("0001020304050607", aad, 8);
    hex_to_bytes("08090a0b0c0d0e0f101112131415161718191a1b1c1d1e", plain, 23);
    if (wpa_ccmp_seal(ccm_key, nonce, aad, 8, plain, 23, cipher, tag) != 0) ok = 0;
    ok &= test_eq("ccm-c", cipher,
                  "588c979a61c663d2f066d0c2c0f989806d5f6b61dac384", 23);
    ok &= test_eq("ccm-t", tag, "17e8d12cfdf926e0", 8);
    if (wpa_ccmp_open(ccm_key, nonce, aad, 8, cipher, 23, tag, dec) != 0) ok = 0;
    ok &= test_eq("ccm-p", dec,
                  "08090a0b0c0d0e0f101112131415161718191a1b1c1d1e", 23);

    /* RFC 3610 вектор #2: AAD 8, plaintext 24, tag 8 */
    hex_to_bytes("00000004030201a0a1a2a3a4a5", nonce, 13);
    hex_to_bytes("08090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", plain, 24);
    if (wpa_ccmp_seal(ccm_key, nonce, aad, 8, plain, 24, cipher, tag) != 0) ok = 0;
    ok &= test_eq("ccm2-c", cipher,
                  "72c91a36e135f8cf291ca894085c87e3cc15c439c9e43a3b", 24);
    ok &= test_eq("ccm2-t", tag, "a091d56e10400916", 8);

    /* Мини-4-way handshake: msg1 -> msg2, msg3(Fake AP) -> msg4 + GTK. */
    uint8_t sta[6], ap[6], ssid[4];
    hex_to_bytes("000fb51c78df", sta, 6);
    hex_to_bytes("000fb588ac82", ap, 6);
    wp_copy(ssid, (const uint8_t *)"IEEE", 4);
    uint8_t hand_an[32], hand_sn[32];
    for (int i = 0; i < 32; i++) {
        hand_an[i] = (uint8_t)(0x10 + i);
        hand_sn[i] = (uint8_t)(0xA0 + i);
    }
    struct wpa_supplicant w;
    wpa_supp_init_pmk(&w, sta, ap, pmk);
    wpa_supp_set_snonce(&w, hand_sn);

    uint8_t eapol[WPA_EAPOL_MAX], reply[WPA_EAPOL_MAX];
    size_t rlen = 0;
    /* msg1: Key Info = version 2 | Pairwise | Ack (0x008A) */
    uint8_t replay1[8], replay2[8];
    replay1[0] = 1; replay2[0] = 2;
    uint8_t *f = eapol;
    wp_zero(f, EAPOL_KEY_DATA_OFF);
    f[0] = 2; f[1] = 3; wp_put_be16(f + 2, 95); f[4] = 2;
    wp_put_be16(f + 5, 0x008A); wp_put_be16(f + 7, 16);
    wp_copy(f + 9, replay1, 8);
    wp_copy(f + 17, hand_an, 32);
    if (wpa_supp_handle_m1(&w, f, EAPOL_KEY_DATA_OFF, reply, sizeof(reply), &rlen) != 0)
        ok = 0;
    if (rlen != EAPOL_KEY_DATA_OFF || wp_be16(reply + 5) != 0x010A) ok = 0;
    /* Эталон MIC сообщения 2 для фиксированных nonce/MAC/SSID. */
    ok &= test_eq("msg2-mic", reply + EAPOL_KEY_MIC_OFF,
                  "bc45de10cc9e870e0e816eba96be53dd", 16);
    if (w.state != WPA_STATE_WAIT_M3) ok = 0;
    uint8_t chk[16];

    /* msg3: Key Info = v2|Pairwise|Install|Ack|MIC|Secure|Encrypted = 0x13CA */
    uint8_t gtk_kde[24], gtk_plain[24], wrapped_gtk[32];
    uint8_t gtk[16];
    for (int i = 0; i < 16; i++) gtk[i] = (uint8_t)(0x30 + i);
    gtk_kde[0] = 0xDD; gtk_kde[1] = 22;
    gtk_kde[2] = 0x00; gtk_kde[3] = 0x0F; gtk_kde[4] = 0xAC; gtk_kde[5] = 0x01;
    gtk_kde[6] = 0x00; gtk_kde[7] = 0x01;          /* key id = 1 */
    wp_copy(gtk_kde + 8, gtk, 16);
    /* plain key data: KDE + padding до 8 байт (24 -> 24, уже кратно) */
    wp_copy(gtk_plain, gtk_kde, 24);
    if (wpa_aes_key_wrap(w.ptk + WPA_KEK_OFF, gtk_plain, 24, wrapped_gtk) != 0)
        ok = 0;

    wp_zero(f, EAPOL_KEY_DATA_OFF + sizeof(wrapped_gtk));
    f[0] = 2; f[1] = 3;
    wp_put_be16(f + 2, (uint16_t)(95 + sizeof(wrapped_gtk)));
    f[4] = 2;
    wp_put_be16(f + 5, 0x13CA);
    wp_put_be16(f + 7, 16);
    wp_copy(f + 9, replay2, 8);
    /* nonce в msg3 — ANonce (полезно, но не обязательно) */
    wp_copy(f + 17, hand_an, 32);
    wp_put_be16(f + EAPOL_KEY_DATALEN_OFF, (uint16_t)sizeof(wrapped_gtk));
    wp_copy(f + EAPOL_KEY_DATA_OFF, wrapped_gtk, sizeof(wrapped_gtk));
    wpa_eapol_key_mic(w.ptk + WPA_KCK_OFF, f, EAPOL_KEY_DATA_OFF + sizeof(wrapped_gtk),
                      chk);
    wp_copy(f + EAPOL_KEY_MIC_OFF, chk, 16);

    if (wpa_supp_handle_m3(&w, f, EAPOL_KEY_DATA_OFF + sizeof(wrapped_gtk),
                           reply, sizeof(reply), &rlen) != 0) ok = 0;
    if (rlen != EAPOL_KEY_DATA_OFF || wp_be16(reply + 5) != 0x030A) ok = 0;
    if (w.state != WPA_STATE_CONNECTED) ok = 0;
    if (!w.gtk_set || w.gtk_len != 16 || w.gtk_id != 1) ok = 0;
    if (!wp_ct_equal(w.gtk, gtk, 16)) ok = 0;
    /* Эталон MIC сообщения 4. */
    ok &= test_eq("msg4-mic", reply + EAPOL_KEY_MIC_OFF,
                  "a0de3adb053b726171bb602d2686c108", 16);

    if (ok) {
        print_string("wpa: WPA2-PSK self-test OK (PMK/PTK/EAPOL/CCMP)\n");
    } else {
        print_string_color("wpa: WPA2-PSK self-test FAILED\n", COLOR_RED, COLOR_BLACK);
    }
    return ok ? 0 : -1;
}
