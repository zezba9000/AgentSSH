#include "../crypto.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "Crypto test failed at line %d: %s\n", __LINE__, #expr); \
    return 1; \
} } while (0)

static int matches(const uint8_t *data, const char *hex)
{
    static const char digits[] = "0123456789abcdef";
    while (*hex) {
        if (*hex++ != digits[*data >> 4] || *hex++ != digits[*data & 15]) return 0;
        ++data;
    }
    return 1;
}

int main(void)
{
    RecordKey tx = {0}, rx = {0};
    uint8_t record[ENC_OVERHEAD + 64] = {0}, copy[sizeof(record)];
    uint8_t nonces[2 * ENC_NONCE], zero[64] = {0};
    size_t i;

    /* RFC 8439 Appendix A.1, test vector 2: key/nonce zero, counter 1.
     * Tag independently computed with .NET HMACSHA256 over header + ciphertext. */
    CHECK(crypto_seal(&tx, record, 64));
    CHECK(matches(record,
        "000000000040"
        "9f07e7be5551387a98ba977c732d080dcb0f29a048e3656912c6533e32ee7aed"
        "29b721769ce64e43d57133b074d839d531ed1f28510afb45ace10a1f4b794d6f"
        "e63d28b9c9174438beb78a9fe88ccb0efab0b07e57fb8bfa588880ee33dc3688"));
    for (i = 0; i < sizeof(record); ++i) {
        memcpy(copy, record, sizeof(copy));
        copy[i] ^= 1;
        CHECK(!crypto_open(&rx, copy, 64));
        CHECK(rx.sequence == 0);
    }
    memcpy(copy, record, sizeof(copy));
    CHECK(crypto_open(&rx, copy, 64));
    CHECK(!memcmp(copy + ENC_HEADER, zero, sizeof(zero)));
    CHECK(!crypto_open(&rx, record, 64)); /* replay */
    tx.sequence = rx.sequence = UINT32_MAX;
    CHECK(!crypto_seal(&tx, record, 64));
    CHECK(!crypto_open(&rx, record, 64));

    /* Independent .NET PBKDF2-SHA256 and HMACSHA256 reference outputs. */
    for (i = 0; i < sizeof(nonces); ++i) nonces[i] = (uint8_t)i;
    crypto_derive(&tx, &rx, "test password", nonces);
    CHECK(tx.sequence == 0 && rx.sequence == 0);
    CHECK(matches(tx.cipher, "95d1bd3ff55344796b0824de791d24bfb3226d5842c111f9f3fb4108e2689e90"));
    CHECK(matches(tx.mac,    "520d5cdf4c88636d54a854f84c730ecf364588d082698e9f78ad01031fe1fae8"));
    CHECK(matches(rx.cipher, "9433953283c2ed551115565637169a079834d71599fc795eb285eb65dfd6f1df"));
    CHECK(matches(rx.mac,    "2df5b06a5a6f9d435cd6cad49a96a1842f8bd70c5e268b4dd6662bf6f349e9b8"));
    puts("ENC1 crypto tests passed.");
    return 0;
}
