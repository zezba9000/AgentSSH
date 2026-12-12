#ifndef ASSH_CRYPTO_H
#define ASSH_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

/* ENC1: basic shared-password privacy, not a replacement for SSH or TLS. */
#define ENC_NONCE 16
#define ENC_HEADER 6
#define ENC_MAX 4096
#define ENC_TAG 32
#define ENC_OVERHEAD (ENC_HEADER + ENC_TAG)
#define ENC_NAME "chacha20-hmac-sha256"

typedef struct {
    uint8_t cipher[32], mac[32];
    uint32_t sequence;
} RecordKey;

void crypto_wipe(void *data, size_t length);
void crypto_derive(RecordKey *client, RecordKey *server, const char *password,
                   const uint8_t nonces[2 * ENC_NONCE]);

/* A record holds a 6-byte header, payload, then a 32-byte tag. Both calls
 * transform the payload in place; open authenticates before decrypting. */
int crypto_seal(RecordKey *key, uint8_t *record, size_t length);
int crypto_open(RecordKey *key, uint8_t *record, size_t length);

#endif
