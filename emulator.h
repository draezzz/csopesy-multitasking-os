#pragma once

#include <mutex>
#include <string>
#include <vector>
#include <map>
#include <cstdint>

// process instructions
enum class OpCode { PRINT, DECLARE, ADD, SUBTRACT, SLEEP, FOR_LOOP, READ, WRITE };

// a single process instruction
struct Instruction {
    OpCode op;
    std::string addrText;           // address token exactly as typed (for violation message)
    std::string var1;               // target variable / print variable name
    std::string var2;               // left operand variable for add/subtract
    std::string var3;               // right operand variable for add/subtract
    uint16_t val1 = 0;              // declare value / sleep ticks
    uint16_t val2 = 0;              // left operand literal for add/subtract
    uint16_t val3 = 0;              // right operand literal for add/subtract
    uint32_t addr = 0;              // virtual memory address for READ / WRITE
    bool isVal2 = false;            // if true, use val2 literal, else use var2 variable
    bool isVal3 = false;            // if true, use val3 literal, else use var3 variable
    bool hasCustomMsg = false;      // true if PRINT uses custom message from screen -c
    int repeats = 1;                // for loop iteration count
    std::vector<Instruction> body;  // for loop body, nestable (max depth = 3)
    std::string msg;                // print message text
};

// schedule params loaded from config.txt
struct Config {
    int numCpu = 4;
    std::string scheduler = "fcfs";
    int quantumCycles = 10;
    int batchFreq = 20;
    int minIns = 100;
    int maxIns = 200;
    int delayPerExec = 0;
    uint32_t maxOverallMem = 16384;
    uint32_t memPerFrame = 64;
    uint32_t minMemPerProc = 64;
    uint32_t maxMemPerProc = 16384;
};

// one entry of a process's page table (demand paging)
struct PageEntry {
    bool valid = false;             // true if the page is currently loaded in a physical frame
    int frame = -1;                 // physical frame index when valid
};

// process control block
struct Process {
    std::string name;
    int id = 0;
    int total = 0;
    int done = 0;
    int core = -1;                  // current core running the process
    int sleepTicks = 0;
    int delayLeft = 0;
    bool finished = false;
    std::string startTime;
    std::string endTime;
    uint32_t memSize = 64;          // allocated virtual memory size in bytes
    bool memViolation = false;      // true if shut down by invalid READ/WRITE
    std::string violationTime;      // HH:MM:SS when violation occurred
    std::string violationAddr;      // hex address that triggered violation
    std::vector<std::string> logs;                  // print output
    std::map<std::string, uint32_t> symbolTable;    // var name -> virtual address inside the 64-byte symbol table segment
    std::vector<PageEntry> pageTable;               // virtual page -> physical frame (filled lazily by memory.cpp)
    int faultStreak = 0;                            // consecutive page faults on the current instruction
    std::vector<Instruction> instructions;          // instruction stream to execute
};

extern Config cfg;
extern std::mutex mtx;
extern uint64_t activeTicks;
extern uint64_t idleTicks;

// main.cpp
std::string now();
std::string nowTimeOnly();
int randomInt(int lo, int hi);
std::string buildReport();

// config.cpp
void loadConfig();

// instructions.cpp
void generateInstructions(Process& p);
bool parseInstructions(const std::string& raw, std::vector<Instruction>& outInstructions);
bool prepareInstruction(Process& p);
void execInstruction(Process& p, int core);

// report.cpp
void handleReportUtil();