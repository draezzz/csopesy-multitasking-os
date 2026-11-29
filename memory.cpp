#include "memory.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <map>
#include <utility>

const char* BACKING_STORE_FILE = "csopesy-backing-store.txt";

namespace {

    // represents a single memory frame
    struct Frame {
        bool used = false;              // true if frame is allocated to a page
        Process* owner = nullptr;       // pointer to process whose page owns this frame
        int page = -1;                  // page number of owner
        uint64_t lastUsed = 0;          // timestamp of last access (for LRU page replacement)
    };

    // a page that was evicted to the backing store
    struct StoredPage {
        std::string procName;
        std::vector<uint8_t> data;
    };

    std::vector<uint8_t> physicalMem;                                       // emulated physical memory (numFrames * frameSize bytes)
    std::vector<Frame> frames;                                              // frame table, one entry per physical frame
    std::map<std::pair<int, int>, StoredPage> backingStore;                 // (pid, page) -> page contents, mirrored to BACKING_STORE_FILE
    uint32_t frameSize = 64;
    uint64_t useClock = 0;                                                  // logical clock for LRU
    uint64_t pagedIn = 0;
    uint64_t pagedOut = 0;
    uint64_t pageFaults = 0;

    // rewrites csopesy-backing-store.txt so it always shows the current backing store contents
    void flushBackingStore() {
        std::ofstream out(BACKING_STORE_FILE, std::ios::trunc);
        if (!out.is_open()) return;
        out << "CSOPESY BACKING STORE\n";
        out << "page size: " << frameSize << " bytes | pages stored: " << backingStore.size() << "\n";
        out << "format: <pid> <process> page <page#> : <page bytes in hex>\n";
        out << "------------------------------------------------------------\n";
        for (const auto& entry : backingStore) {
            out << entry.first.first << " " << entry.second.procName << " page " << entry.first.second << " :";
            out << std::hex << std::uppercase << std::setfill('0');
            for (uint8_t b : entry.second.data) out << ' ' << std::setw(2) << static_cast<int>(b);
            out << std::dec << std::setfill(' ') << "\n";
        }
    }

    void ensurePageTable(Process& p) {
        if (p.pageTable.empty()) {
            p.pageTable.resize((p.memSize + frameSize - 1) / frameSize);
        }
    }

    int findFreeFrame() {
        for (size_t i = 0; i < frames.size(); ++i)
            if (!frames[i].used) return static_cast<int>(i);
        return -1;
    }

    // LRU: victim is the frame that was used the longest time ago
    int pickVictim() {
        int victim = -1;
        for (size_t i = 0; i < frames.size(); ++i) {
            if (frames[i].used && (victim < 0 || frames[i].lastUsed < frames[victim].lastUsed))
                victim = static_cast<int>(i);
        }
        return victim;
    }

    // writes the page in frame f to the backing store and frees the frame
    void evictFrame(int f) {
        Frame& fr = frames[f];
        Process* owner = fr.owner;
        StoredPage& sp = backingStore[{owner->id, fr.page}];
        sp.procName = owner->name;
        auto start = physicalMem.begin() + static_cast<size_t>(f) * frameSize;
        sp.data.assign(start, start + frameSize);

        owner->pageTable[fr.page].valid = false;
        owner->pageTable[fr.page].frame = -1;
        pagedOut++;
        fr = Frame{};
    }

    uint8_t* bytePtr(Process& p, uint32_t vaddr) {
        int page = memPageOf(vaddr);
        if (!memIsResident(p, page)) memHandlePageFault(p, page);
        memTouch(p, page);
        size_t frame = static_cast<size_t>(p.pageTable[page].frame);
        return &physicalMem[frame * frameSize + (vaddr % frameSize)];
    }
}

void memInit() {
    frameSize = std::max<uint32_t>(1, cfg.memPerFrame);
    size_t numFrames = std::max<uint32_t>(1, cfg.maxOverallMem / frameSize);
    physicalMem.assign(numFrames * frameSize, 0);
    frames.assign(numFrames, Frame{});
    backingStore.clear();
    pagedIn = pagedOut = pageFaults = 0;
    flushBackingStore();
}

int memTotalFrames() {
    return static_cast<int>(frames.size());
}

int memPageOf(uint32_t vaddr) {
    return static_cast<int>(vaddr / frameSize);
}

bool memIsResident(Process& p, int page) {
    ensurePageTable(p);
    return page >= 0 && page < static_cast<int>(p.pageTable.size()) && p.pageTable[page].valid;
}

void memTouch(Process& p, int page) {
    if (memIsResident(p, page)) frames[p.pageTable[page].frame].lastUsed = ++useClock;
}

void memHandlePageFault(Process& p, int page) {
    ensurePageTable(p);
    if (page < 0 || page >= static_cast<int>(p.pageTable.size())) return;
    if (p.pageTable[page].valid) {
        memTouch(p, page);
        return;
    }

    pageFaults++;
    bool storeChanged = false;

    // find a free frame, otherwise evict the LRU victim to the backing store
    int f = findFreeFrame();
    if (f < 0) {
        f = pickVictim();
        evictFrame(f);
        storeChanged = true;
    }

    // load the page: from the backing store if it was swapped out before, else a fresh zero page
    uint8_t* dst = &physicalMem[static_cast<size_t>(f) * frameSize];
    auto it = backingStore.find({p.id, page});
    if (it != backingStore.end()) {
        std::copy(it->second.data.begin(), it->second.data.end(), dst);
        backingStore.erase(it);
        storeChanged = true;
    } else {
        std::fill(dst, dst + frameSize, 0);
    }
    pagedIn++;

    frames[f].used = true;
    frames[f].owner = &p;
    frames[f].page = page;
    frames[f].lastUsed = ++useClock;
    p.pageTable[page].valid = true;
    p.pageTable[page].frame = f;

    if (storeChanged) flushBackingStore();
}

uint16_t memRead16(Process& p, uint32_t vaddr) {
    uint16_t lo = *bytePtr(p, vaddr);
    uint16_t hi = *bytePtr(p, vaddr + 1);
    return static_cast<uint16_t>(lo | (hi << 8));
}

void memWrite16(Process& p, uint32_t vaddr, uint16_t val) {
    *bytePtr(p, vaddr) = static_cast<uint8_t>(val & 0xFF);
    *bytePtr(p, vaddr + 1) = static_cast<uint8_t>(val >> 8);
}

void memReleaseProcess(Process& p) {
    for (auto& fr : frames) {
        if (fr.used && fr.owner == &p) fr = Frame{};
    }
    for (auto& pe : p.pageTable) {
        pe.valid = false;
        pe.frame = -1;
    }

    bool storeChanged = false;
    for (auto it = backingStore.begin(); it != backingStore.end();) {
        if (it->first.first == p.id) {
            it = backingStore.erase(it);
            storeChanged = true;
        } else {
            ++it;
        }
    }
    if (storeChanged) flushBackingStore();
}

int memResidentPages(const Process& p) {
    int n = 0;
    for (const auto& pe : p.pageTable) n += pe.valid;
    return n;
}

MemStats memGetStats() {
    MemStats s;
    s.frameSize = frameSize;
    s.totalFrames = static_cast<int>(frames.size());
    for (const auto& fr : frames) s.usedFrames += fr.used;
    s.totalBytes = static_cast<uint64_t>(s.totalFrames) * frameSize;
    s.usedBytes = static_cast<uint64_t>(s.usedFrames) * frameSize;
    s.freeBytes = s.totalBytes - s.usedBytes;
    s.pagedIn = pagedIn;
    s.pagedOut = pagedOut;
    s.pageFaults = pageFaults;
    return s;
}
