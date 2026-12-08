#pragma once
#include <cstddef>
inline void mbedtls_platform_zeroize(void* pointer, size_t size) {
    volatile auto* bytes = static_cast<volatile unsigned char*>(pointer);
    while (size--) *bytes++ = 0;
}
