#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#include <errno.h>
#include <sys/random.h>

#include "assh.h"

int random_bytes(uint8_t *data, size_t length)
{
#ifdef __APPLE__
    /* getentropy fills the whole buffer or fails, and rejects more than 256. */
    while (length) {
        size_t n = length > 256 ? 256 : length;
        if (getentropy(data, n)) return 0;
        data += n;
        length -= n;
    }
    return 1;
#else
    while (length) {
        ssize_t n = getrandom(data, length, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        data += n;
        length -= (size_t)n;
    }
    return 1;
#endif
}
