#pragma once
/* LightEMU does not offer the guest checksums, so there never are any. */
#include <stddef.h>
struct ChecksumCalculator { size_t checksumByteSize() const { return 0; } };
