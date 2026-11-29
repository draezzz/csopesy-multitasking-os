#include "emulator.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <sstream>

// TODO: read config.txt and fill in cfg.
// Called once by "initialize". Add any new fields to Config in emulator.h.
static std::string cleanSchedulerName(std::string val) {
    val.erase(std::remove(val.begin(), val.end(), '"'), val.end());
    std::transform(val.begin(), val.end(), val.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return val;
}

void loadConfig() {
    std::ifstream file("config.txt");
    if (!file.is_open()) {
        std::cerr << "Warning: Could not open config.txt. Using default configuration.\n";
        return;
    }

    std::string key;
    while (file >> key) {
        if (key == "num-cpu") {
            file >> cfg.numCpu;
        } else if (key == "scheduler") {
            std::string sched;
            file >> sched;
            cfg.scheduler = cleanSchedulerName(sched);
        } else if (key == "quantum-cycles") {
            file >> cfg.quantumCycles;
        } else if (key == "batch-process-freq") {
            file >> cfg.batchFreq;
        } else if (key == "min-ins") {
            file >> cfg.minIns;
        } else if (key == "max-ins") {
            file >> cfg.maxIns;
        } else if (key == "delay-per-exec" || key == "delays-per-exec") {
            file >> cfg.delayPerExec;
        } else if (key == "max-overall-mem") {
            file >> cfg.maxOverallMem;
        } else if (key == "mem-per-frame") {
            file >> cfg.memPerFrame;
        } else if (key == "min-mem-per-proc") {
            file >> cfg.minMemPerProc;
        } else if (key == "max-mem-per-proc") {
            file >> cfg.maxMemPerProc;
        } else {
            std::string dummy;
            file >> dummy;
        }
    }
    file.close();
}