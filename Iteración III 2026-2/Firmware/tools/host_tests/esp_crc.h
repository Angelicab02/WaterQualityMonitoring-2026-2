#pragma once
#include <stdint.h>
#include <stddef.h>
inline uint32_t esp_crc32_le(uint32_t crc, const uint8_t* data, size_t len) {
    for(size_t i=0;i<len;i++) {
        crc ^= data[i];
        for(int j=0;j<8;j++) crc = (crc>>1) ^ ((crc&1) ? 0xedb88320u : 0u);
    }
    return crc;
}
