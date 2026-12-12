/* Only entropy depends on the OS. MSVC rand_s uses the Windows system
 * random source, not rand()/srand(). Never substitute a time-based seed. */
#define _CRT_RAND_S
#include <stdlib.h>
#include <string.h>

#include "assh.h"

int random_bytes(uint8_t *data, size_t length)
{
    while (length) {
        unsigned int word;
        size_t n = length < sizeof(word) ? length : sizeof(word);
        if (rand_s(&word) != 0) return 0;
        memcpy(data, &word, n);
        data += n;
        length -= n;
    }
    return 1;
}
