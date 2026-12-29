#pragma once
/* Only named in signatures here: LightEMU does not save snapshots. */
#include <stddef.h>
#include <stdint.h>
namespace android { namespace base { struct Stream {
    void putBe32(uint32_t) {}
    void putByte(uint8_t) {}
    uint32_t getBe32() { return 0; }
    uint8_t getByte() { return 0; }
}; } }
