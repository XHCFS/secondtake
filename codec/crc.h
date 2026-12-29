/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NBC_CRC_H
#define NBC_CRC_H

#include <stddef.h>
#include <stdint.h>

#include "rans.h"

#define STREAM_CRC 2

/* reflected CRC-32C, polynomial 0x82F63B78, four bits at a time */
static inline uint32_t crc32c(uint32_t crc, const uint8_t *p, size_t size)
{
    static const uint32_t table[16] = {
        0x00000000, 0x105ec76f, 0x20bd8ede, 0x30e349b1,
        0x417b1dbc, 0x5125dad3, 0x61c69362, 0x7198540d,
        0x82f63b78, 0x92a8fc17, 0xa24bb5a6, 0xb21572c9,
        0xc38d26c4, 0xd3d3e1ab, 0xe330a81a, 0xf36e6f75,
    };
    while (size--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return crc;
}

/* the header is included so a change of signedness or frame size is caught too */
static inline uint32_t packet_crc(const uint8_t header[16], const uint8_t *packet, size_t size)
{
    return ~crc32c(crc32c(UINT32_MAX, header, 16), packet, size);
}

/* the header decides whether every packet must have a checksum */
static inline int check_crc(const uint8_t header[16], const uint8_t *packet, size_t *size, int mask)
{
    if (!(header[4] & STREAM_CRC))
        return *size && (packet[0] & mask) ? -1 : 0;
    if (*size < 5 || (packet[0] & mask) != mask)
        return -1;
    *size -= 4;
    return packet_crc(header, packet, *size) == read32(packet + *size) ? 0 : -1;
}

#endif
