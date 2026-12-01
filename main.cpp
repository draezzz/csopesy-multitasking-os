#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <queue>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "emulator.h"
#include "memory.h"

using namespace std;

// one cpu tick (in ms)
const int TICK_MS = 50;

using ProcPtr = shared_ptr<Process>;

Config cfg;
mutex mtx;
bool initialized = false;
condition_variable cv;
queue<ProcPtr> readyQueue;
vector<ProcPtr> allProcs;
vector<bool> coreBusy;              // busy flag for each core
vector<thread> workers;
thread generator;                   // dummy process generator
thread sleeper;                     // counts down sleep ticks
vector<ProcPtr> sleepers;           // processes currently blocked on sleep
atomic<bool> stopAll{false};        // signals all threads to terminate
atomic<bool> generating{false};     // true while scheduler-start is active
int nextId = 1;

// new MO2 additions
uint64_t activeTicks = 0;             // number of ticks wherein CPU cores are actually executing instructions
uint64_t idleTicks = 0;               // number of ticks wherein CPU cores remained idle

// returns current local time (MM/DD/YYYY HH:MM:SSAM/PM)
string now() {
    time_t t = time(nullptr);
    char buf[32];
    strftime(buf, sizeof(buf), "%m/%d/%Y %I:%M:%S%p", localtime(&t));
    return buf;
}

string nowTimeOnly() {
    time_t t = time(nullptr);
    char buf[16];
    strftime(buf, sizeof(buf), "%H:%M:%S", localtime(&t));
    return buf;
}

int randomInt(int lo, int hi) {
    static thread_local mt19937 rng{random_device{}()};
    return uniform_int_distribution<int>(lo, hi)(rng);
}

void clearScreen() {
// #ifdef _WIN32
//     system("cls");
// #else
//     cout << "\033[2J\033[H";
// #endif
    cout << string(50, '\n');
}

ProcPtr findProcess(const string& name) {
    lock_guard<mutex> lk(mtx);
    for (auto& p : allProcs)
        if (p->name == name) return p;
    return nullptr;
}

// validates that memory size is a power of 2 within [64, 65536] bytes
bool parseValidMemSize(const string& tok, uint32_t& outMem) {
    if (tok.empty() || tok[0] == '-') return false;
    try {
        size_t idx = 0;
        unsigned long long val = stoull(tok, &idx, 10);
        if (idx != tok.size()) return false;
        if (val < 64 || val > 65536) return false;
        if ((val & (val - 1)) != 0) return false; // must be a power of 2
        outMem = static_cast<uint32_t>(val);
        return true;
    } catch (...) {
        return false;
    }
}

// rolls a random power-of-2 memory size between cfg.minMemPerProc and cfg.maxMemPerProc
uint32_t rollProcessMemory() {
    uint32_t lo = max<uint32_t>(64, cfg.minMemPerProc);
    uint32_t hi = min<uint32_t>(65536, max(lo, cfg.maxMemPerProc));
    vector<uint32_t> choices;
    for (uint32_t m = 64; m <= 65536; m <<= 1) {
        if (m >= lo && m <= hi) choices.push_back(m);
    }
    if (choices.empty()) return lo;
    return choices[randomInt(0, static_cast<int>(choices.size() - 1))];
}

ProcPtr makeProcess(const string& name, uint32_t memSize, const vector<Instruction>* customInsts = nullptr) {
    auto p = make_shared<Process>();
    p->name = name;
    p->memSize = memSize;

    if (customInsts != nullptr) {
        p->instructions = *customInsts;
        p->total = static_cast<int>(p->instructions.size());
        p->done = 0;
    } else {
        generateInstructions(*p);
    }

    p->startTime = now();
    lock_guard<mutex> lk(mtx);
    p->id = nextId++;
    allProcs.push_back(p);
    readyQueue.push(p);
    cv.notify_one();
    return p;
}

// the cpu core thread
// waits for process in ready queue then executes one instruction per tick
void workerLoop(int core) {
    while (true) {
        ProcPtr p;
        {
            unique_lock<mutex> lk(mtx);
            while (!stopAll && readyQueue.empty()) {
                if (cv.wait_for(lk, chrono::milliseconds(TICK_MS)) == cv_status::timeout) {
                    if (!stopAll && readyQueue.empty()) {
                        idleTicks++;
                    }
                }
            }
            if (stopAll) return;
            p = readyQueue.front();
            readyQueue.pop();
            p->core = core;
            coreBusy[core] = true;
        }

        int cyclesUsed = 0;
        int delayedForInst = -1;

        while (!stopAll) {
            if (delayedForInst != p->done) {
                for (int d = 0; d < cfg.delayPerExec && !stopAll; ++d) {
                    this_thread::sleep_for(chrono::milliseconds(TICK_MS));
                    lock_guard<mutex> lk(mtx);
                    activeTicks++;
                }
                if (stopAll) break;
                delayedForInst = p->done;
            }

            this_thread::sleep_for(chrono::milliseconds(TICK_MS));
            lock_guard<mutex> lk(mtx);
            activeTicks++;
            cyclesUsed++;

            // page fault -> pages are loaded this tick, the instruction restarts next tick
            if (prepareInstruction(*p)) execInstruction(*p, core);

            if (p->finished || p->done >= p->total) break; // stop burst if process finished/violated, went to sleep, or hit RR quantum limit
            if (p->sleepTicks > 0) break; // sleep -> relinquish cpu
            if (cfg.scheduler == "rr" && cyclesUsed >= cfg.quantumCycles) break;
        }

        lock_guard<mutex> lk(mtx);
        p->core = -1;
        coreBusy[core] = false;

        if (stopAll) return;

        if (p->finished || p->done >= p->total) {
            p->finished = true;
            if (p->endTime.empty()) p->endTime = now();
            memReleaseProcess(*p);   // free its frames and backing store pages
        } else if (p->sleepTicks > 0) {
            sleepers.push_back(p);
        } else {
            readyQueue.push(p);
            cv.notify_one();
        }
    }
}

// sleep manager
// decrements remaining sleep ticks every tick then returns process back to ready queue when it reaches 0
void sleeperLoop() {
    while (!stopAll) {
        this_thread::sleep_for(chrono::milliseconds(TICK_MS));
        lock_guard<mutex> lk(mtx);
        for (auto it = sleepers.begin(); it != sleepers.end();) {
            if (--(*it)->sleepTicks <= 0) {
                (*it)->sleepTicks = 0;
                readyQueue.push(*it);
                cv.notify_one();
                it = sleepers.erase(it);
            } else {
                ++it;
            }
        }
    } 
}

// process generator
void generatorLoop() {
    while (!stopAll) {
        for (int t = 0; t < cfg.batchFreq && !stopAll; t++)
            this_thread::sleep_for(chrono::milliseconds(TICK_MS));
        if (stopAll) return;
        if (!generating) continue;
        int id;
        string name;
        do {
            {
                lock_guard<mutex> lk(mtx);
                id = nextId;
            }
            ostringstream n;
            n << "p" << setw(2) << setfill('0') << id;
            name = n.str();
            if (findProcess(name)) {
                lock_guard<mutex> lk(mtx);
                nextId++;
            }
        } while (findProcess(name));
        makeProcess(name, rollProcessMemory());
    }
}

// builds cpu utilizization report
string buildReport() {
    lock_guard<mutex> lk(mtx);
    int busy = 0;
    for (bool b : coreBusy) busy += b;
    int util = cfg.numCpu ? busy * 100 / cfg.numCpu : 0;
    ostringstream out;
    out << "CPU utilization: " << util << "%\n";
    out << "Cores used: " << busy << "\n";
    out << "Cores available: " << cfg.numCpu - busy << "\n\n";
    out << "--------------------------------------\n";
    out << "Running processes:\n";
    for (auto& p : allProcs)
        if (!p->finished && p->core >= 0)
            out << left << setw(10) << p->name << " (" << p->startTime << ")  Core: " << p->core
                << "  " << p->done << " / " << p->total << "\n";
    // displays sleeping processes as well
    for (auto& p : allProcs)
        if (!p->finished && p->core < 0)
            out << left << setw(10) << p->name << " (" << p->startTime << ")  "
                << (p->sleepTicks > 0 ? "Sleeping" : "Ready") << "  "
                << p->done << " / " << p->total << "\n";
    out << "\nFinished processes:\n";
    for (auto& p : allProcs)
        if (p->finished) {
            out << left << setw(10) << p->name << " (" << p->endTime << ")  Finished  " << p->done
                << " / " << p->total;
            if (p->memViolation) out << "  [memory access violation at " << p->violationAddr << "]";
            out << "\n";
        }
    out << "--------------------------------------\n";
    return out.str();
}

// new process smi
void printSystemProcessSmi() {
    lock_guard<mutex> lk(mtx);
    int busy = 0;
    for (bool b : coreBusy) busy += b;
    int cpuUtil = cfg.numCpu ? (busy * 100 / cfg.numCpu) : 0;

    MemStats ms = memGetStats();
    int memUtil = ms.totalBytes ? static_cast<int>((ms.usedBytes * 100) / ms.totalBytes) : 0;

    cout << "--------------------------------------------\n";
    cout << "| PROCESS-SMI V01.00 Driver Version: 01.00 |\n";
    cout << "--------------------------------------------\n";
    cout << "CPU-Util: " << cpuUtil << "%\n";
    cout << "Memory Usage: " << ms.usedBytes << "B / " << ms.totalBytes << "B\n";
    cout << "Memory Util: " << memUtil << "%\n\n";
    cout << "============================================\n";
    cout << "Running processes and memory usage:\n";
    cout << "--------------------------------------------\n";
    for (const auto& p : allProcs) {
        int pages = memResidentPages(*p);
        if (!p->finished && pages > 0) {
            cout << left << setw(12) << p->name << " " << (static_cast<uint64_t>(pages) * ms.frameSize) << "B\n";
        }
    }
    cout << "--------------------------------------------\n";
    cout << right;
}

// vmstat feature, detailed memory, CPU tick, and paging counters
void printVmstat() {
    lock_guard<mutex> lk(mtx);
    MemStats ms = memGetStats();
    uint64_t totalTicks = activeTicks + idleTicks;
    cout << right;   // process-smi / screen -ls leave cout left-aligned

    cout << setw(12) << ms.totalBytes << " B total memory\n";
    cout << setw(12) << ms.usedBytes  << " B used memory\n";
    cout << setw(12) << ms.freeBytes  << " B free memory\n";
    cout << setw(12) << idleTicks     << " idle cpu ticks\n";
    cout << setw(12) << activeTicks   << " active cpu ticks\n";
    cout << setw(12) << totalTicks    << " total cpu ticks\n";
    cout << setw(12) << ms.pagedIn    << " pages paged in\n";
    cout << setw(12) << ms.pagedOut   << " pages paged out\n";

    int running = 0, finished = 0;
    for (const auto& p : allProcs) (p->finished ? finished : running)++;
    cout << "\n";
    cout << setw(12) << ms.frameSize   << " B per frame/page\n";
    cout << setw(12) << ms.totalFrames << " total frames\n";
    cout << setw(12) << ms.usedFrames  << " used frames\n";
    cout << setw(12) << (ms.totalFrames - ms.usedFrames) << " free frames\n";
    cout << setw(12) << running        << " active processes\n";
    cout << setw(12) << finished       << " inactive (finished) processes\n";
}

// prints process name, id, print logs, finished or current instruction line, and total lines of code
void processSmi(const ProcPtr& p) {
    lock_guard<mutex> lk(mtx);
    cout << "Process name: " << p->name << "\n";
    cout << "ID: " << p->id << "\n";
    cout << "Logs:\n";
    for (auto& l : p->logs) cout << l << "\n";
    cout << "\n";
    if (p->memViolation) {
        cout << "Process shut down due to memory access violation error that occurred at "
             << p->violationTime << ". " << p->violationAddr << " invalid.\n";
    } else if (p->finished) {
        cout << "Finished!\n";
    } else {
        cout << "Current instruction line: " << p->done << "\n";
        cout << "Lines of code: " << p->total << "\n";
    }
}

// process screen loop
void enterScreen(const ProcPtr& p) {
    clearScreen();
    processSmi(p);
    string line;
    while (true) {
        cout << "\nroot:\\> ";
        if (!getline(cin, line)) return;
        istringstream iss(line);
        string cmd;
        iss >> cmd;
        if (cmd.empty()) continue;
        if (cmd == "exit") break;
        if (cmd == "process-smi") processSmi(p);
        else cout << "Unknown command: " << cmd << "\n";
    }
    clearScreen();
}

// loads config.txt and starts generator and sleeper threads
void initialize() {
    loadConfig();
    memInit();
    coreBusy.assign(cfg.numCpu, false);
    for (int i = 0; i < cfg.numCpu; i++) workers.emplace_back(workerLoop, i);
    generator = thread(generatorLoop);
    sleeper = thread(sleeperLoop);
    initialized = true;
}

// stops and joins all worker, generator, and sleeper threads
void shutdown() {
    stopAll = true;
    cv.notify_all();
    for (auto& w : workers) w.join();
    if (generator.joinable()) generator.join();
    if (sleeper.joinable()) sleeper.join();
}

void printBanner() {
    cout << R"ART(
  ___ ___  ___  ___ ___ ___ __   __
 / __/ __|/ _ \| _ \ __/ __\ \ / /
| (__\__ \ (_) |  _/ _|\__ \\ V /
 \___|___/\___/|_| |___|___/ |_|
)ART";
    cout << "----------------------------------------\n";
    cout << "Welcome to CSOPESY Emulator!\n\n";
    cout << "Developers:\nGuillermo, Lee, Lim\n\n";
    cout << "Last updated: 10-31-2026\n";
    cout << "----------------------------------------\n";
}

// screen -c <process_name> <process_memory_size> "<instructions>"
// (the memory size may be omitted, then max-mem-per-proc is used)
void handleScreenCreateCustom(const string& rawLine) {
    istringstream iss(rawLine);
    string cmd, flag, name;
    if (!(iss >> cmd >> flag >> name)) {
        cout << "invalid command\n";
        return;
    }

    string rest;
    getline(iss, rest);
    size_t firstNonSpace = rest.find_first_not_of(" \t\r\n");
    if (firstNonSpace == string::npos) {
        cout << "invalid command\n";
        return;
    }
    rest = rest.substr(firstNonSpace);

    uint32_t memSize = 0;
    if (rest[0] == '"') { cout << "invalid command\n"; return; }          // size missing
    size_t sp = rest.find_first_of(" \t");
    if (sp == string::npos) { cout << "invalid command\n"; return; }      // no instructions
    if (!parseValidMemSize(rest.substr(0, sp), memSize)) {
        cout << "invalid memory allocation\n";
        return;
    }
    rest = rest.substr(sp);

    size_t first = rest.find_first_not_of(" \t\r\n");
    size_t last = rest.find_last_not_of(" \t\r\n");
    if (first == string::npos) {
        cout << "invalid command\n";
        return;
    }
    string quoted = rest.substr(first, last - first + 1);
    if (quoted.size() < 2 || quoted.front() != '"' || quoted.back() != '"') {
        cout << "invalid command\n";
        return;
    }

    // strip the outer quotes and turn \" into "
    string inner = quoted.substr(1, quoted.size() - 2);
    string rawInsts;
    for (size_t i = 0; i < inner.size(); ++i) {
        if (inner[i] == '\\' && i + 1 < inner.size() && inner[i + 1] == '"') continue;
        rawInsts += inner[i];
    }
    vector<Instruction> parsedInsts;
    if (!parseInstructions(rawInsts, parsedInsts)) {
        cout << "invalid command\n";
        return;
    }

    if (findProcess(name)) {
        cout << "Process " << name << " already exists.\n";
        return;
    }

    enterScreen(makeProcess(name, memSize, &parsedInsts));
    printBanner();
}

// handles the screen commands
void handleScreen(const vector<string>& args, const string& rawLine) {
    if (args.size() >= 2 && args[1] == "-s") {
        if (args.size() != 4) {
            cout << "invalid memory allocation\n";
            return;
        }
        uint32_t memSize = 0;
        if (!parseValidMemSize(args[3], memSize)) {
            cout << "invalid memory allocation\n";
            return;
        }
        if (findProcess(args[2])) {
            cout << "Process " << args[2] << " already exists.\n";
            return;
        }
        enterScreen(makeProcess(args[2], memSize));
        printBanner();
    } else if (args.size() >= 2 && args[1] == "-c") {
        handleScreenCreateCustom(rawLine);
    } else if (args.size() == 3 && args[1] == "-r") {
        auto p = findProcess(args[2]);
        bool done = false;
        bool violated = false;
        string vTime, vAddr;
        {
            lock_guard<mutex> lk(mtx);
            if (p) {
                done = p->finished;
                violated = p->memViolation;
                vTime = p->violationTime;
                vAddr = p->violationAddr;
            }
        }
        if (!p) {
            cout << "Process " << args[2] << " not found.\n";
            return;
        }
        if (violated) {
            cout << "Process " << args[2]
                 << " shut down due to memory access violation error that occurred at "
                 << vTime << ". " << vAddr << " invalid.\n";
            return;
        }
        if (done) {
            cout << "Process " << args[2] << " not found.\n";
            return;
        }
        enterScreen(p);
        printBanner();
    } else if (args.size() == 2 && args[1] == "-ls") {
        cout << buildReport();
    } else {
        cout << "Usage: screen -s <name> <mem> | screen -c <name> <mem> \"<ins>\" | screen -r <name> | screen -ls\n";
    }
}

int main() {
    printBanner();
    string line;
    while (true) {
        cout << "\nroot:\\> ";
        if (!getline(cin, line)) break;
        istringstream iss(line);
        vector<string> args;
        string tok;
        while (iss >> tok) args.push_back(tok);
        if (args.empty()) continue;
        const string& cmd = args[0];

        if (cmd == "exit") break;
        if (cmd == "initialize") {
            if (initialized) cout << "Already initialized.\n";
            else {
                initialize();
                cout << "Initialized with " << cfg.numCpu << " CPU cores.\n";
            }
            continue;
        }
        if (!initialized) {
            cout << "Run 'initialize' first.\n";
            continue;
        }
        if (cmd == "screen") handleScreen(args, line);
        else if (cmd == "scheduler-start" || cmd == "scheduler-test") {
            generating = true;
            cout << "Generating dummy processes...\n";
        } else if (cmd == "scheduler-stop") {
            generating = false;
            cout << "Stopped generating dummy processes.\n";
        } else if (cmd == "report-util") handleReportUtil();
        else if (cmd == "process-smi") printSystemProcessSmi();
        else if (cmd == "vmstat") printVmstat();
        else cout << "Unknown command: " << cmd << "\n";
    }
    shutdown();
    return 0;
}