#include <errno.h>
#include <sys/random.h>

#include "assh.h"

int random_bytes(uint8_t *data, size_t length)
{
    while (length) {
        ssize_t n = getrandom(data, length, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        data += n;
        length -= (size_t)n;
    }
    return 1;
}
