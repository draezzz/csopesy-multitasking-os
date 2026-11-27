#include "memory.h"

#include <algorithm>
#include <fstream>
#include <iostream>

namespace {

    std::mutex memMtx;

    // represents a single memory frame
    struct Frame {
        bool used = false;              // true if frame is allocated to a page
        Process* owner = nullptr;       // pointer to process whose page owns this frame
        int page = -1;                  // page number of owner
        uint64_t lastUsed = 0;          // timestamp of last access (for LRU page replacement)
    };

    std::vector<uint8_t> physicalMem;                                       // emulated physical memory (numFrames * frameSize bytes)
    std::vector<Frame> frames;                                              // frame table, one entry per physical frame
}

