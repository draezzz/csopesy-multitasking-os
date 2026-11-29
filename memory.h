#include <cstdint>
#include "emulator.h"

struct MemStats {
    uint64_t totalBytes = 0;
    uint64_t usedBytes = 0;
    uint64_t freeBytes = 0;
    uint64_t pagedIn = 0;
    uint64_t pagedOut = 0;
    uint64_t pageFaults = 0;
    uint32_t frameSize = 0;
    int totalFrames = 0;
    int usedFrames = 0;
};

void memInit();