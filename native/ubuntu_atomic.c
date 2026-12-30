#include <stdint.h>
#include <stdbool.h>

#define ATOMIC_BRIDGE(width, type) \
type load_##width(type *ptr, int order) __asm__("__atomic_load_" #width); \
type load_##width(type *ptr, int order) { return __atomic_load_n(ptr, order); } \
void store_##width(type *ptr, type value, int order) __asm__("__atomic_store_" #width); \
void store_##width(type *ptr, type value, int order) { __atomic_store_n(ptr, value, order); } \
type exchange_##width(type *ptr, type value, int order) __asm__("__atomic_exchange_" #width); \
type exchange_##width(type *ptr, type value, int order) { return __atomic_exchange_n(ptr, value, order); } \
bool compare_##width(type *ptr, type *expected, type desired, int success, int failure) __asm__("__atomic_compare_exchange_" #width); \
bool compare_##width(type *ptr, type *expected, type desired, int success, int failure) { \
    return __atomic_compare_exchange_n(ptr, expected, desired, false, success, failure); \
}

ATOMIC_BRIDGE(1, uint8_t)
ATOMIC_BRIDGE(2, uint16_t)
ATOMIC_BRIDGE(4, uint32_t)
ATOMIC_BRIDGE(8, uint64_t)
ATOMIC_BRIDGE(16, __uint128_t)
