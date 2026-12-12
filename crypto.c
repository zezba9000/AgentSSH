/* AgentSSH ENC1: basic privacy for trusted networks. No platform calls,
 * variable-length arrays, native-endian loads or external crypto library. */
#include "crypto.h"

#include <string.h>

void crypto_wipe(void *data, size_t length)
{
    volatile uint8_t *p = (volatile uint8_t *)data;
    while (length--) *p++ = 0;
}

static uint32_t load_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void store_be(uint8_t *p, uint32_t x)
{
    p[0] = (uint8_t)(x >> 24);
    p[1] = (uint8_t)(x >> 16);
    p[2] = (uint8_t)(x >> 8);
    p[3] = (uint8_t)x;
}

static uint32_t rotate(uint32_t x, unsigned int left)
{
    return (x << left) | (x >> (32 - left));
}

/* SHA-256, FIPS 180-4 section 6.2. Rotations below are expressed as left
 * rotations, including those equivalent to right rotations in the spec. */
static const uint32_t initial[8] = {
    0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
    0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19
};

static void compress(uint32_t h[8], const uint8_t block[64])
{
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    uint32_t w[64], a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], z = h[7];
    int i;
    for (i = 0; i < 16; ++i) w[i] = load_be(block + 4 * i);
    for (; i < 64; ++i) {
        uint32_t x = w[i - 15], y = w[i - 2];
        uint32_t s0 = rotate(x, 25) ^ rotate(x, 14) ^ (x >> 3);
        uint32_t s1 = rotate(y, 15) ^ rotate(y, 13) ^ (y >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (i = 0; i < 64; ++i) {
        uint32_t s1 = rotate(e, 26) ^ rotate(e, 21) ^ rotate(e, 7);
        uint32_t s0 = rotate(a, 30) ^ rotate(a, 19) ^ rotate(a, 10);
        uint32_t t1 = z + s1 + ((e & f) ^ (~e & g)) + k[i] + w[i];
        uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
        z = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += z;
}

/* Finish from either the initial state or one precomputed HMAC block.
 * All ENC1 inputs fit in a 32-bit bit count (at most a few KiB). */
static void digest(const uint32_t state[8], unsigned int prefix,
                   const uint8_t *data, size_t n, uint8_t out[32])
{
    uint32_t h[8], bits = ((uint32_t)n + prefix) * 8;
    uint8_t block[64] = {0};
    int i;
    memcpy(h, state, sizeof(h));
    while (n >= 64) {
        compress(h, data);
        data += 64;
        n -= 64;
    }
    memcpy(block, data, n);
    block[n] = 0x80;
    if (n >= 56) {
        compress(h, block);
        memset(block, 0, sizeof(block));
    }
    store_be(block + 60, bits);
    compress(h, block);
    for (i = 0; i < 8; ++i) store_be(out + 4 * i, h[i]);
    crypto_wipe(block, sizeof(block));
    crypto_wipe(h, sizeof(h));
}

/* HMAC-SHA256 (RFC 2104). Cache the two keyed states for PBKDF2. */
typedef struct {
    uint32_t inner[8], outer[8];
} Hmac;

static void hmac_init(Hmac *ctx, const uint8_t *key, size_t length)
{
    uint8_t block[64] = {0};
    int i;
    if (length > 64) digest(initial, 0, key, length, block);
    else memcpy(block, key, length);
    memcpy(ctx->inner, initial, sizeof(initial));
    memcpy(ctx->outer, initial, sizeof(initial));
    for (i = 0; i < 64; ++i) block[i] ^= 0x36;
    compress(ctx->inner, block);
    for (i = 0; i < 64; ++i) block[i] ^= 0x36 ^ 0x5c;
    compress(ctx->outer, block);
    crypto_wipe(block, sizeof(block));
}

static void hmac(const Hmac *ctx, const uint8_t *data, size_t n, uint8_t out[32])
{
    digest(ctx->inner, 64, data, n, out);
    digest(ctx->outer, 64, out, 32, out);
}

/* PBKDF2-HMAC-SHA256 (RFC 8018), one 32-byte output block. */
static void derive_master(const char *password, const uint8_t *nonces, uint8_t master[32])
{
    static const char label[] = "ASSH/1 ENC1";
    uint8_t salt[sizeof(label) - 1 + 2 * ENC_NONCE + 4], u[32];
    Hmac ctx;
    uint32_t round;
    int i;
    memcpy(salt, label, sizeof(label) - 1);
    memcpy(salt + sizeof(label) - 1, nonces, 2 * ENC_NONCE);
    store_be(salt + sizeof(salt) - 4, 1);
    hmac_init(&ctx, (const uint8_t *)password, strlen(password));
    hmac(&ctx, salt, sizeof(salt), u);
    memcpy(master, u, 32);
    for (round = 1; round < 100000; ++round) {
        hmac(&ctx, u, sizeof(u), u);
        for (i = 0; i < 32; ++i) master[i] ^= u[i];
    }
    crypto_wipe(u, sizeof(u));
    crypto_wipe(&ctx, sizeof(ctx));
}

void crypto_derive(RecordKey *client, RecordKey *server, const char *password,
                   const uint8_t nonces[2 * ENC_NONCE])
{
    uint8_t master[32];
    Hmac ctx;
    derive_master(password, nonces, master);
    hmac_init(&ctx, master, sizeof(master));
    hmac(&ctx, (const uint8_t *)"client key", 10, client->cipher);
    hmac(&ctx, (const uint8_t *)"client mac", 10, client->mac);
    hmac(&ctx, (const uint8_t *)"server key", 10, server->cipher);
    hmac(&ctx, (const uint8_t *)"server mac", 10, server->mac);
    client->sequence = server->sequence = 0;
    crypto_wipe(master, sizeof(master));
    crypto_wipe(&ctx, sizeof(ctx));
}

/* ChaCha20 (RFC 8439 section 2.4). */
static uint32_t load_le(const uint8_t *p)
{
    return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[1] << 8) | p[0];
}

static void quarter(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    *a += *b; *d = rotate(*d ^ *a, 16);
    *c += *d; *b = rotate(*b ^ *c, 12);
    *a += *b; *d = rotate(*d ^ *a, 8);
    *c += *d; *b = rotate(*b ^ *c, 7);
}

static void chacha20(const uint8_t key[32], const uint8_t nonce[12], uint8_t *data, size_t n)
{
    uint32_t state[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
    uint32_t x[16];
    int i;
    for (i = 0; i < 8; ++i) state[i + 4] = load_le(key + 4 * i);
    state[12] = 1;
    for (i = 0; i < 3; ++i) state[i + 13] = load_le(nonce + 4 * i);
    while (n) {
        memcpy(x, state, sizeof(x));
        for (i = 0; i < 10; ++i) {
            quarter(x, x+4, x+8, x+12);
            quarter(x+1, x+5, x+9, x+13);
            quarter(x+2, x+6, x+10, x+14);
            quarter(x+3, x+7, x+11, x+15);
            quarter(x, x+5, x+10, x+15);
            quarter(x+1, x+6, x+11, x+12);
            quarter(x+2, x+7, x+8, x+13);
            quarter(x+3, x+4, x+9, x+14);
        }
        for (i = 0; i < 16 && n; ++i) {
            uint32_t word = x[i] + state[i];
            int j;
            for (j = 0; j < 4 && n; ++j, --n) {
                *data++ ^= (uint8_t)word;
                word >>= 8;
            }
        }
        ++state[12];
    }
    crypto_wipe(x, sizeof(x));
    crypto_wipe(state, sizeof(state));
}

static void transform(RecordKey *key, uint8_t *record, size_t length)
{
    uint8_t nonce[12] = {0};
    store_be(nonce + 8, key->sequence);
    chacha20(key->cipher, nonce, record + ENC_HEADER, length);
    ++key->sequence;
}

static void authenticate(const RecordKey *key, const uint8_t *record, size_t n, uint8_t *tag)
{
    Hmac ctx;
    hmac_init(&ctx, key->mac, sizeof(key->mac));
    hmac(&ctx, record, ENC_HEADER + n, tag);
    crypto_wipe(&ctx, sizeof(ctx));
}

int crypto_seal(RecordKey *key, uint8_t *record, size_t length)
{
    if (!length || length > ENC_MAX || key->sequence == UINT32_MAX) return 0;
    store_be(record, key->sequence);
    record[4] = (uint8_t)(length >> 8);
    record[5] = (uint8_t)length;
    transform(key, record, length);
    authenticate(key, record, length, record + ENC_HEADER + length);
    return 1;
}

int crypto_open(RecordKey *key, uint8_t *record, size_t length)
{
    uint8_t tag[ENC_TAG];
    volatile unsigned int difference = 0;
    int i;
    if (!length || length > ENC_MAX || key->sequence == UINT32_MAX ||
        load_be(record) != key->sequence || record[4] != (uint8_t)(length >> 8) ||
        record[5] != (uint8_t)length) return 0;
    authenticate(key, record, length, tag);
    for (i = 0; i < ENC_TAG; ++i) difference |= tag[i] ^ record[ENC_HEADER + length + i];
    if (difference) return 0;
    transform(key, record, length);
    return 1;
}
