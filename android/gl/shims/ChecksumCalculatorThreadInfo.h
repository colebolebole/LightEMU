#pragma once
#include "ChecksumCalculator.h"
struct ChecksumCalculatorThreadInfo {
    static void validOrDie(ChecksumCalculator *, void *, size_t, void *, size_t, const char *) {}
    static void writeChecksum(ChecksumCalculator *, void *, size_t, void *, size_t) {}
};
