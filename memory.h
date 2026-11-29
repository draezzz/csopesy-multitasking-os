#pragma once

#include <cstdint>
#include "emulator.h"

// file that mirrors the backing store (pages that were evicted from physical memory)
extern const char* BACKING_STORE_FILE;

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

// Demand paging memory manager.
// Every function below must be called with the global mtx already held.

void memInit();                                         // allocates frames from cfg, clears the backing store file
int memTotalFrames();
int memPageOf(uint32_t vaddr);                          // virtual address -> page number
bool memIsResident(Process& p, int page);               // is the page in a physical frame?
void memTouch(Process& p, int page);                    // mark a resident page as recently used (LRU)
void memHandlePageFault(Process& p, int page);          // bring a page into a frame, evicting a victim if needed
uint16_t memRead16(Process& p, uint32_t vaddr);         // read uint16 (faults pages in if needed)
void memWrite16(Process& p, uint32_t vaddr, uint16_t);  // write uint16 (faults pages in if needed)
void memReleaseProcess(Process& p);                     // frees frames + backing store pages of a finished process
int memResidentPages(const Process& p);
MemStats memGetStats();
