#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const uint8_t fw_82357a[] = {
#embed "../firmware/82357a_fw.hex"
};

uint64_t gpiblood_fw_82357a_len(void) {
    return (uint64_t)sizeof(fw_82357a);
}

uint64_t gpiblood_fw_82357a_copy(uint8_t *out, size_t out_len) {
    size_t n = sizeof(fw_82357a);
    if (out_len < n) {
        n = out_len;
    }
    memcpy(out, fw_82357a, n);
    return (uint64_t)n;
}
