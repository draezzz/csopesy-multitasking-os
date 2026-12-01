#include <iostream>
#include <sstream>
#include <algorithm>
#include <cstdint>
#include "emulator.h"
#include "memory.h"
#include <cctype>
#include <iomanip>
#include <stdexcept>

// max for loop nesting depth
static const int MAX_FOR_DEPTH = 3;

// max variables in the 64-byte symbol table segment (32 * 2 bytes = 64 bytes)
static const size_t MAX_SYMBOL_VARS = 32;

// variable names pool to be used by the randomly generated instructions
static const char* VAR_POOL[] = {"var", "x", "y", "z"};

// returns a random variable name from the pool
static std::string randomVar() {
    return VAR_POOL[randomInt(0, 3)];
}

static std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) 
        ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) 
        --end;
    return s.substr(start, end - start);
}

// size of the symbol table segment; it occupies virtual addresses [0, 64) of every process
static const uint32_t SYMBOL_TABLE_BYTES = 64;

// reads a variable from the symbol table segment (in paged memory). Undeclared variables read as 0.
static uint16_t getVar(Process& p, const std::string& var) {
    auto it = p.symbolTable.find(var);
    if (it == p.symbolTable.end()) return 0;
    return memRead16(p, it->second);
}

// writes a variable while keeping the 32-variable symbol table cap
// (declarations past the cap are ignored)
static void setVar(Process& p, const std::string& var, uint16_t val) {
    auto it = p.symbolTable.find(var);
    if (it != p.symbolTable.end()) {
        memWrite16(p, it->second, val);
    } else if (p.symbolTable.size() < MAX_SYMBOL_VARS) {
        uint32_t addr = static_cast<uint32_t>(p.symbolTable.size()) * sizeof(uint16_t);
        p.symbolTable[var] = addr;
        memWrite16(p, addr, val);
    }
}

// checks if a 2-byte uint16 read/write at addr fits inside [0, p.memSize)
static bool isValidMemAddr(const Process& p, uint32_t addr) {
    return addr <= p.memSize && (p.memSize - addr) >= sizeof(uint16_t);
}

static std::string formatHexAddr(uint32_t addr) {
    std::ostringstream ss;
    ss << "0x" << std::hex << std::uppercase << addr;
    return ss.str();
}

static bool parseUint16Clamped(const std::string& tok, uint16_t& out) {
    if (tok.empty()) return false;
    try {
        size_t idx = 0;
        long long val = std::stoll(tok, &idx, 10);
        if (idx != tok.size()) return false;
        if (val < 0) val = 0;
        if (val > UINT16_MAX) val = UINT16_MAX;
        out = static_cast<uint16_t>(val);
        return true;
    } catch (...) {
        return false;
    }
}

static bool parseHexAddr(const std::string& tok, uint32_t& out) {
    if (tok.empty() || tok[0] == '-' || tok[0] == '+') return false;
    try {
        size_t idx = 0;
        unsigned long long val = std::stoull(tok, &idx, 16);
        if (idx != tok.size()) return false;
        out = val > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(val);
        return true;
    } catch (const std::out_of_range&) {
        out = UINT32_MAX;   // if too large, then invalid address (access violation)
        return true;
    } catch (...) {
        return false;
    }
}

// randomly makes add/subtract operand
static void setOperand(std::string& var, uint16_t& val, bool& isVal) {
    if (randomInt(0, 1) == 0) {
        var = randomVar();
        isVal = false;
    } else {
        val = static_cast<uint16_t>(randomInt(0, 100));
        isVal = true;
    }
}

// generates a valid 2-byte aligned virtual address.
// Uses the area after the 64-byte symbol table when the process has one, so random
// WRITEs do not overwrite the process's own variables.
static uint32_t randomAlignedAddr(uint32_t memSize) {
    if (memSize < 2) return 0;
    uint32_t base = (memSize > SYMBOL_TABLE_BYTES) ? SYMBOL_TABLE_BYTES : 0;
    uint32_t slots = (memSize - base) / 2;
    return base + static_cast<uint32_t>(randomInt(0, static_cast<int>(slots - 1))) * 2;
}

// creates one random instruction (except for loop)
static Instruction createRandomInstruction(uint32_t memSize) {
    Instruction inst;
    int type = randomInt(0, 6);

    switch (type) {
        case 0:
            // PRINT
            inst.op = OpCode::PRINT;
            if (randomInt(0, 1) == 0) {
                inst.msg = "Hello world from ";
                inst.var1 = "";
            } else {
                inst.msg = "Value from var: ";
                inst.var1 = "var";
                inst.hasCustomMsg = true;
            }
            break;
        case 1:
            // DECLARE
            inst.op = OpCode::DECLARE;
            inst.var1 = randomVar();
            inst.val1 = static_cast<uint16_t>(randomInt(1, 100));
            break;
        case 2:
        case 3:
            // ADD / SUBTRACT
            inst.op = (type == 2) ? OpCode::ADD : OpCode::SUBTRACT;
            inst.var1 = randomVar();
            setOperand(inst.var2, inst.val2, inst.isVal2);
            setOperand(inst.var3, inst.val3, inst.isVal3);
            break;
        case 4:
            // SLEEP
            inst.op = OpCode::SLEEP;
            inst.val1 = static_cast<uint16_t>(randomInt(1, 5));
            break;
        case 5:
            // READ (var, memory_address)
            inst.op = OpCode::READ;
            inst.var1 = randomVar();
            inst.addr = randomAlignedAddr(memSize);
            break;
        default:
            // WRITE (memory_address, value)
            inst.op = OpCode::WRITE;
            inst.addr = randomAlignedAddr(memSize);
            setOperand(inst.var2, inst.val2, inst.isVal2);
            break;
    }
    return inst;
}
// creates a random for instruction
static Instruction createForInstruction(int depth, uint32_t memSize) {
    Instruction inst;
    inst.op = OpCode::FOR_LOOP;
    inst.repeats = randomInt(1, 3);
    int n = randomInt(1, 3);
    for (int i = 0; i < n; ++i) {
        if (depth < MAX_FOR_DEPTH && randomInt(0, 4) == 0)
            inst.body.push_back(createForInstruction(depth + 1, memSize));
        else
            inst.body.push_back(createRandomInstruction(memSize));
    }
    return inst;
}

// returns how many instructions was contributed once expanded
// all instructions aside from for count as 1, for counts as body size multiplied by repeats
static int expandedSize(const Instruction& inst) {
    if (inst.op != OpCode::FOR_LOOP) return 1;
    int s = 0;
    for (const auto& b : inst.body) s += expandedSize(b);
    return s * inst.repeats;
}

// expands for loop into flat sequence (body repeated by repeats value)
// all other instructions are appended without changes
static void flatten(const Instruction& inst, std::vector<Instruction>& out) {
    if (inst.op != OpCode::FOR_LOOP) {
        out.push_back(inst);
        return;
    }
    for (int r = 0; r < inst.repeats; ++r)
        for (const auto& b : inst.body) flatten(b, out);
}

// TODO: build the process's instruction list (PRINT, DECLARE, ADD,
// SUBTRACT, SLEEP, FOR). Called once when a process is created.
// Set p.total to the number of instructions.
void generateInstructions(Process& p) {
    p.instructions.clear();
    p.symbolTable.clear();
    p.sleepTicks = 0;

    int count = randomInt(cfg.minIns, cfg.maxIns);
    while (static_cast<int>(p.instructions.size()) < count) {
        int remaining = count - static_cast<int>(p.instructions.size());
        Instruction inst;
        if (randomInt(0, 5) == 0) {
            inst = createForInstruction(1, p.memSize);
            if (expandedSize(inst) > remaining) inst = createRandomInstruction(p.memSize);
        } else {
            inst = createRandomInstruction(p.memSize);
        }
        flatten(inst, p.instructions);
    }

    p.total = static_cast<int>(p.instructions.size());
    p.done = 0;
}

static std::vector<std::string> splitStatements(const std::string& raw) {
    std::vector<std::string> parts;
    std::string cur;
    bool inQuotes = false;
    int bracketDepth = 0;

    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c == '"' && (i == 0 || raw[i - 1] != '\\')) {
            inQuotes = !inQuotes;
            cur += c;
        } else if (!inQuotes && c == '[') {
            ++bracketDepth;
            cur += c;
        } else if (!inQuotes && c == ']') {
            --bracketDepth;
            cur += c;
        } else if (!inQuotes && bracketDepth == 0 && c == ';') {
            std::string trimmed = trim(cur);
            if (!trimmed.empty()) parts.push_back(trimmed);
            cur.clear();
        } else {
            cur += c;
        }
    }
    std::string trimmed = trim(cur);
    if (!trimmed.empty()) parts.push_back(trimmed);
    return parts;
}

static bool parseSingleInstruction(const std::string& stmt, Instruction& inst) {
    std::string s = trim(stmt);
    if (s.empty()) return false;

    // Handle PRINT(...) syntax: PRINT("Result: " + varC) or PRINT("Hello")
    if (s.rfind("PRINT", 0) == 0 && (s.size() == 5 || s[5] == '(' || std::isspace(static_cast<unsigned char>(s[5])))) {
        size_t openParen = s.find('(');
        size_t closeParen = s.rfind(')');
        if (openParen == std::string::npos || closeParen == std::string::npos || closeParen <= openParen) {
            return false;
        }
        std::string inner = trim(s.substr(openParen + 1, closeParen - openParen - 1));
        if (inner.empty()) return false;

        inst.op = OpCode::PRINT;
        inst.hasCustomMsg = true;

        // Find '+' outside quotes
        bool inQuotes = false;
        size_t plusPos = std::string::npos;
        for (size_t i = 0; i < inner.size(); ++i) {
            if (inner[i] == '"' && (i == 0 || inner[i - 1] != '\\')) inQuotes = !inQuotes;
            else if (!inQuotes && inner[i] == '+') {
                plusPos = i;
                break;
            }
        }

        if (plusPos != std::string::npos) {
            std::string lhs = trim(inner.substr(0, plusPos));
            std::string rhs = trim(inner.substr(plusPos + 1));
            if (lhs.size() < 2 || lhs.front() != '"' || lhs.back() != '"' || rhs.empty()) return false;
            inst.msg = lhs.substr(1, lhs.size() - 2);
            inst.var1 = rhs;
        } else if (inner.size() >= 2 && inner.front() == '"' && inner.back() == '"') {
            inst.msg = inner.substr(1, inner.size() - 2);
            inst.var1 = "";
        } else {
            inst.msg = "";
            inst.var1 = inner;
        }
        return true;
    }

    // Handle FOR([inst1; inst2], repeats)
    if (s.rfind("FOR", 0) == 0 && (s.size() == 3 || s[3] == '(' || std::isspace(static_cast<unsigned char>(s[3])))) {
        size_t openBracket = s.find('[');
        size_t closeBracket = s.rfind(']');
        size_t closeParen = s.rfind(')');
        if (openBracket == std::string::npos || closeBracket == std::string::npos ||
            closeParen == std::string::npos || closeBracket <= openBracket || closeParen <= closeBracket) {
            return false;
        }
        std::string bodyStr = s.substr(openBracket + 1, closeBracket - openBracket - 1);
        std::string afterBracket = trim(s.substr(closeBracket + 1, closeParen - closeBracket - 1));
        if (afterBracket.empty() || afterBracket.front() != ',') return false;

        uint16_t reps = 0;
        if (!parseUint16Clamped(trim(afterBracket.substr(1)), reps) || reps == 0) return false;

        std::vector<std::string> bodyStmts = splitStatements(bodyStr);
        if (bodyStmts.empty()) return false;

        inst.op = OpCode::FOR_LOOP;
        inst.repeats = reps;
        for (const auto& bs : bodyStmts) {
            Instruction sub;
            if (!parseSingleInstruction(bs, sub)) return false;
            inst.body.push_back(sub);
        }
        return true;
    }

    // for handling commands following the format: COMMAND(var1, var2)
    for (char& c : s) if (c == '(' || c == ')' || c == ',') c = ' ';

    std::istringstream iss(s);
    std::vector<std::string> toks;
    std::string tok;
    while (iss >> tok) toks.push_back(tok);
    if (toks.empty()) return false;

    const std::string& op = toks[0];
    if (op == "DECLARE") {
        if (toks.size() != 3) return false;
        uint16_t val = 0;
        if (!parseUint16Clamped(toks[2], val)) return false;
        inst.op = OpCode::DECLARE;
        inst.var1 = toks[1];
        inst.val1 = val;
        return true;
    }
    if (op == "ADD" || op == "SUBTRACT") {
        if (toks.size() != 4) return false;
        inst.op = (op == "ADD") ? OpCode::ADD : OpCode::SUBTRACT;
        inst.var1 = toks[1];
        if (parseUint16Clamped(toks[2], inst.val2)) {
            inst.isVal2 = true;
        } else {
            inst.var2 = toks[2];
            inst.isVal2 = false;
        }
        if (parseUint16Clamped(toks[3], inst.val3)) {
            inst.isVal3 = true;
        } else {
            inst.var3 = toks[3];
            inst.isVal3 = false;
        }
        return true;
    }
    if (op == "READ") {
        if (toks.size() != 3) return false;
        uint32_t addr = 0;
        if (!parseHexAddr(toks[2], addr)) return false;
        inst.op = OpCode::READ;
        inst.var1 = toks[1];
        inst.addr = addr;
        return true;
    }
    if (op == "WRITE") {
        if (toks.size() != 3) return false;
        uint32_t addr = 0;
        if (!parseHexAddr(toks[1], addr)) return false;
        inst.op = OpCode::WRITE;
        inst.addr = addr;
        if (parseUint16Clamped(toks[2], inst.val2)) {
            inst.isVal2 = true;
        } else {
            inst.var2 = toks[2];
            inst.isVal2 = false;
        }
        return true;
    }
    if (op == "SLEEP") {
        if (toks.size() != 2) return false;
        uint16_t ticks = 0;
        if (!parseUint16Clamped(toks[1], ticks)) return false;
        if (ticks > 255) ticks = 255;   // sleep is uint8
        inst.op = OpCode::SLEEP;
        inst.val1 = ticks;
        return true;
    }

    return false;
}

bool parseInstructions(const std::string& raw, std::vector<Instruction>& outInstructions) {
    outInstructions.clear();
    std::vector<std::string> stmts = splitStatements(raw);
    if (stmts.empty() || stmts.size() > 50) return false;

    for (const auto& stmt : stmts) {
        Instruction inst;
        if (!parseSingleInstruction(stmt, inst)) {
            outInstructions.clear();
            return false;
        }
        flatten(inst, outInstructions);
    }

    return !outInstructions.empty() && outInstructions.size() <= 50;
}

// reads an add/subtract operand
static uint16_t getOperand(Process& p, bool isVal, const std::string& var, uint16_t val) {
    if (isVal) return val;
    return getVar(p, var);
}

// true if the instruction reads or writes a variable (needs the symbol table page)
static bool usesSymbolTable(const Instruction& inst) {
    switch (inst.op) {
        case OpCode::PRINT:    return !inst.var1.empty();
        case OpCode::DECLARE:
        case OpCode::ADD:
        case OpCode::SUBTRACT:
        case OpCode::READ:     return true;
        case OpCode::WRITE:    return !inst.isVal2;
        default:               return false;
    }
}

// lists the virtual pages the instruction will touch
static std::vector<int> neededPages(const Process& p, const Instruction& inst) {
    std::vector<int> pages;
    if (usesSymbolTable(inst)) pages.push_back(memPageOf(0));   // symbol table segment lives at [0, 64)
    if ((inst.op == OpCode::READ || inst.op == OpCode::WRITE) && isValidMemAddr(p, inst.addr)) {
        pages.push_back(memPageOf(inst.addr));
        pages.push_back(memPageOf(inst.addr + 1));
    }
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    return pages;
}

// Called by a CPU worker (mtx held) before execInstruction.
// Returns true when every page the next instruction needs is in physical memory.
// Otherwise a page fault occurs: the demand pager brings the pages in (evicting
// victims to the backing store if there are no free frames), this CPU tick is
// spent on the fault, and the instruction is restarted on the next tick.
bool prepareInstruction(Process& p) {
    if (p.finished || p.done >= p.total) return true;
    std::vector<int> pages = neededPages(p, p.instructions[p.done]);

    // fewer frames than the instruction needs: pages are faulted in one at a time during execution
    if (static_cast<int>(pages.size()) > memTotalFrames()) return true;

    // pages we already have are marked recently used so they are not picked as victims
    for (int pg : pages) memTouch(p, pg);

    bool faulted = false;
    for (int pg : pages) {
        if (!memIsResident(p, pg)) {
            memHandlePageFault(p, pg);
            faulted = true;
        }
    }
    if (!faulted) {
        p.faultStreak = 0;
        return true;
    }
    // other cores may keep stealing our frames between ticks; after a few retries run the
    // instruction now while the pages are guaranteed resident (we still hold the lock)
    if (++p.faultStreak >= 3) {
        p.faultStreak = 0;
        return true;
    }
    return false;
}

// Executes the next instruction of p on the given core.
// Called by a CPU worker with mtx already locked. PRINT output goes into p.logs
// as "(timestamp) Core:N "msg"". Advances p.done.
void execInstruction(Process& p, int core) {
    if (p.done >= p.total || p.finished) return;

    const Instruction& inst = p.instructions[p.done];

    switch (inst.op) {
        case OpCode::PRINT: {
            std::ostringstream ss;
            ss << "(" << now() << ") Core:" << core << " \"";

            if (inst.hasCustomMsg) {
                ss << inst.msg;
                if (!inst.var1.empty()) {
                    ss << getVar(p, inst.var1);
                }
            } else if (!inst.var1.empty() && p.symbolTable.count(inst.var1)) {
                ss << inst.msg << getVar(p, inst.var1);
            } else {
                ss << inst.msg << p.name << "!";
            }

            ss << "\"";
            p.logs.push_back(ss.str());
            break;
        }
        case OpCode::DECLARE: {
            setVar(p, inst.var1, inst.val1);
            break;
        }
        case OpCode::ADD: {
            uint32_t a = getOperand(p, inst.isVal2, inst.var2, inst.val2);
            uint32_t b = getOperand(p, inst.isVal3, inst.var3, inst.val3);
            setVar(p, inst.var1, static_cast<uint16_t>(std::min<uint32_t>(a + b, UINT16_MAX)));
            break;
        }
        case OpCode::SUBTRACT: {
            uint16_t a = getOperand(p, inst.isVal2, inst.var2, inst.val2);
            uint16_t b = getOperand(p, inst.isVal3, inst.var3, inst.val3);
            setVar(p, inst.var1, (a > b) ? static_cast<uint16_t>(a - b) : 0);
            break;
        }
        case OpCode::SLEEP: {
            p.sleepTicks = static_cast<uint8_t>(inst.val1);
            break;
        }
        case OpCode::READ: {
            if (!isValidMemAddr(p, inst.addr)) {
                p.memViolation = true;
                p.violationTime = nowTimeOnly();
                p.violationAddr = formatHexAddr(inst.addr);
                p.finished = true;
                p.endTime = now();
                return;
            }
            uint16_t val = memRead16(p, inst.addr);   // uninitialized memory is zero-filled -> 0
            setVar(p, inst.var1, val);
            break;
        }
        case OpCode::WRITE: {
            if (!isValidMemAddr(p, inst.addr)) {
                p.memViolation = true;
                p.violationTime = nowTimeOnly();
                p.violationAddr = formatHexAddr(inst.addr);
                p.finished = true;
                p.endTime = now();
                return;
            }
            uint16_t val = getOperand(p, inst.isVal2, inst.var2, inst.val2);
            memWrite16(p, inst.addr, val);
            break;
        }
        case OpCode::FOR_LOOP:
            break;
    }

    p.done++;
}