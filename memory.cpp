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

    std::vector<uint8_t> physicalMem;   // emulated physical memory (numFrames * frameSize bytes)
    std::vector<Frame> frames;          // frame table, one entry per physical frame
    std::vector<uint8_t> backingStore;  // backing store for paged-out pages

    uint64_t clockTick = 0;         // logical clock, bumped on every page access (LRU ordering)
    uint64_t pagedInCnt = 0;        // num paged in
    uint64_t pagedOutCnt = 0;       // num paged out
    uint64_t faultCnt = 0;          // total page faults
    uint32_t frameSize = 256;       // bytes per frame/page (from config)
    int numFrames = 1;              // total frames (from config)
    const char* STORE_FILE = "csopesy-backing-store.txt";
}

void memInit() {
    std::lock_guard<std::mutex> lock(memMtx);
    frameSize = cfg.memPerFrame;
    numFrames = (int)std::max<uint32_t>(1, cfg.maxOverallMem / frameSize);
    physicalMem.assign((size_t)numFrames * frameSize, 0);
    frames.assign(numFrames, Frame());
    backingStore.clear();
    clockTick = pagedInCnt = pagedOutCnt = faultCnt = 0;
}