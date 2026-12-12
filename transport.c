#include "assh.h"

#include <string.h>

/* Never read beyond the current field. A single TCP packet may contain
 * the last handshake bytes and the first protected record. */
static int receive_exact(Connection *c, uint8_t *data, size_t length)
{
    while (length) {
        int n = net_read(c, (char *)data, (int)length);
        if (n <= 0) return 0;
        data += n;
        length -= (size_t)n;
    }
    return 1;
}

int start_encryption(Connection *c, const char *password, int server)
{
    static const char greeting[] = ASSH_VERSION " ENC1\n";
    uint8_t peer[sizeof(greeting) - 1];
    uint8_t nonces[2 * ENC_NONCE];
    uint8_t *server_nonce = nonces, *client_nonce = nonces + ENC_NONCE;

    /* Both endpoints must opt in. This path never sends a password line or
     * retries in plaintext. Each endpoint contributes fresh session entropy. */
    if (server) {
        if (!random_bytes(server_nonce, ENC_NONCE) ||
            !net_write(c, greeting, sizeof(greeting) - 1) ||
            !net_write(c, (const char *)server_nonce, ENC_NONCE) ||
            !receive_exact(c, client_nonce, ENC_NONCE)) return 0;
        crypto_derive(&c->rx, &c->tx, password, nonces);
    } else {
        if (!receive_exact(c, peer, sizeof(peer)) ||
            memcmp(peer, greeting, sizeof(peer)) ||
            !receive_exact(c, server_nonce, ENC_NONCE) ||
            !random_bytes(client_nonce, ENC_NONCE) ||
            !net_write(c, (const char *)client_nonce, ENC_NONCE)) return 0;
        crypto_derive(&c->tx, &c->rx, password, nonces);
    }
    c->encrypted = 1;
    return 1;
}

int transport_read(Connection *c)
{
    uint8_t record[ENC_OVERHEAD + ENC_MAX];
    size_t length;
    if (!c->encrypted) return net_read(c, c->buffer, (int)sizeof(c->buffer));
    if (!receive_exact(c, record, ENC_HEADER)) return 0;
    length = ((size_t)record[4] << 8) | record[5];
    if (!length || length > ENC_MAX ||
        !receive_exact(c, record + ENC_HEADER, length + ENC_TAG) ||
        !crypto_open(&c->rx, record, length)) return 0;
    memcpy(c->buffer, record + ENC_HEADER, length);
    return (int)length;
}

int transport_write(Connection *c, const char *data, size_t length)
{
    uint8_t record[ENC_OVERHEAD + ENC_MAX];
    if (!c->encrypted) return net_write(c, data, length);
    while (length) {
        size_t n = length < ENC_MAX ? length : ENC_MAX;
        memcpy(record + ENC_HEADER, data, n);
        if (!crypto_seal(&c->tx, record, n) ||
            !net_write(c, (const char *)record, ENC_OVERHEAD + n)) return 0;
        data += n;
        length -= n;
    }
    return 1;
}
