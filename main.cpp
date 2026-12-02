#include "simulation.h"
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>

namespace {
const char* usage =
    "Usage: dining [options] [philosophers [rounds [think_ms [eat_ms]]]]\n"
    "  --policy=fifo|bypass|hierarchy|waiter|naive   fork-allocation strategy (default fifo)\n"
    "  --bypass=K      bypass policy: times a blocked queue head may be overtaken (default 3)\n"
    "  --gap=MS        per-fork policies: delay between picking up the two forks\n"
    "  --seed=S        randomise each think/eat phase by +/-50% (S > 0)\n"
    "  --no-recover    halt on deadlock instead of preempting a victim\n"
    "  --quiet         print only the summary\n"
    "  --bench[=FILE]  compare every policy and write CSV (default bench.csv)\n";

// Jain's fairness index over per-philosopher mean waits: 1 = perfectly even, 1/n = worst.
double jain(const Snapshot& s) {
    double sum = 0, squares = 0;
    for (const auto& p : s.people) {
        const double w = p.grants ? p.waitSum / p.grants : 0;
        sum += w;
        squares += w * w;
    }
    return squares ? sum * sum / (s.people.size() * squares) : 1;
}
double meanWait(const Snapshot& s) {
    double sum = 0;
    int grants = 0;
    for (const auto& p : s.people) { sum += p.waitSum; grants += p.grants; }
    return grants ? sum / grants : 0;
}
double maxWait(const Snapshot& s) {
    double m = 0;
    for (const auto& p : s.people) m = std::max(m, p.waitMax);
    return m;
}
int meals(const Snapshot& s) {
    return std::accumulate(s.people.begin(), s.people.end(), 0,
                           [](int a, const Result& p) { return a + p.meals; });
}
Snapshot runQuietly(const Config& c) {
    Simulation sim(c);
    sim.start();
    std::size_t cursor = 0;
    for (;;) {
        sim.waitForEvent(cursor);
        auto s = sim.snapshot(cursor);
        cursor = s.sequence;
        if (s.status == Status::Completed || s.status == Status::Deadlocked) {
            sim.join();
            return sim.snapshot(cursor);
        }
    }
}

int bench(const std::string& file) {
    constexpr int trials = 5;
    std::ofstream csv(file);
    csv << "policy,philosophers,trial,runtime_ms,throughput_meals_per_s,utilization_pct,"
           "mean_wait_ms,max_wait_ms,jain_fairness,peak_eaters,deadlocks,preemptions,bypasses\n";
    std::cout << std::fixed << std::setprecision(2)
              << "Benchmark: 30 rounds, think 20 ms, eat 20 ms, +/-50% jitter, 1 ms pickup gap, "
              << trials << " seeded trials each\n\n"
              << std::left << std::setw(11) << "Policy" << std::right << std::setw(4) << "N"
              << std::setw(12) << "Runtime" << std::setw(11) << "Meals/s" << std::setw(9) << "Util%"
              << std::setw(11) << "MeanWait" << std::setw(10) << "MaxWait" << std::setw(8) << "Jain"
              << std::setw(6) << "Peak" << std::setw(7) << "Dlock" << std::setw(7) << "Bypass" << '\n';
    for (int n : {5, 10})
        for (Policy policy : {Policy::Fifo, Policy::Bypass, Policy::Hierarchy, Policy::Waiter, Policy::Naive}) {
            double runtime = 0, util = 0, mean = 0, worst = 0, fair = 0, peak = 0, dl = 0, by = 0, rate = 0;
            for (int t = 1; t <= trials; ++t) {
                Config c{n, 30, 20, 20, policy, 3, 1, true, static_cast<unsigned>(t)};
                const auto s = runQuietly(c);
                const double throughput = 1000.0 * meals(s) / s.elapsed;
                csv << name(policy) << ',' << n << ',' << t << ',' << s.elapsed << ',' << throughput << ','
                    << s.utilization << ',' << meanWait(s) << ',' << maxWait(s) << ',' << jain(s) << ','
                    << s.peak << ',' << s.deadlocks << ',' << s.preemptions << ',' << s.bypasses << '\n';
                runtime += s.elapsed; util += s.utilization; mean += meanWait(s); rate += throughput;
                worst = std::max(worst, maxWait(s)); fair += jain(s); peak += s.peak;
                dl += s.deadlocks; by += s.bypasses;
            }
            std::cout << std::left << std::setw(11) << name(policy) << std::right << std::setw(4) << n
                      << std::setw(12) << runtime / trials << std::setw(11) << rate / trials
                      << std::setw(9) << util / trials << std::setw(11) << mean / trials
                      << std::setw(10) << worst << std::setw(8) << std::setprecision(3) << fair / trials
                      << std::setprecision(2) << std::setw(6) << peak / trials << std::setw(7) << dl / trials
                      << std::setw(7) << by / trials << '\n';
        }
    // How often does the textbook left-then-right algorithm actually deadlock?
    int halted = 0;
    constexpr int attempts = 20;
    for (int t = 1; t <= attempts; ++t) {
        Config c{5, 10, 5, 5, Policy::Naive, 3, 2, false, static_cast<unsigned>(t)};
        halted += runQuietly(c).status == Status::Deadlocked;
    }
    std::cout << "\nNaive policy without recovery (5 philosophers, 10 rounds, 2 ms gap): "
              << halted << " of " << attempts << " runs deadlocked\nCSV written to " << file << '\n';
    csv << "# naive_no_recovery_deadlocked," << halted << ',' << attempts << '\n';
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        Config c;
        bool quiet = false;
        std::string benchFile;
        int* fields[] = {&c.count, &c.rounds, &c.thinkMs, &c.eatMs};
        int positional = 0;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            auto value = [&](const char* flag) { return arg.substr(std::string(flag).size()); };
            if (arg.rfind("--policy=", 0) == 0) c.policy = parsePolicy(value("--policy="));
            else if (arg.rfind("--bypass=", 0) == 0) c.bypass = integer(value("--bypass="));
            else if (arg.rfind("--gap=", 0) == 0) c.gapMs = integer(value("--gap="));
            else if (arg.rfind("--seed=", 0) == 0) c.seed = integer(value("--seed="));
            else if (arg == "--no-recover") c.recover = false;
            else if (arg == "--quiet") quiet = true;
            else if (arg == "--bench") benchFile = "bench.csv";
            else if (arg.rfind("--bench=", 0) == 0) benchFile = value("--bench=");
            else if (arg.rfind("--", 0) == 0) throw std::invalid_argument("Unknown option " + arg);
            else if (positional < 4) *fields[positional++] = integer(arg);
            else throw std::invalid_argument("Too many arguments.");
        }
        if (!benchFile.empty()) return bench(benchFile);
        Simulation sim(c);
        std::cout << "Dining Philosophers | policy " << name(c.policy) << " | " << c.count
                  << " philosophers | " << c.rounds << " rounds | think " << c.thinkMs << " ms | eat "
                  << c.eatMs << " ms";
        if (c.policy == Policy::Bypass) std::cout << " | bypass limit " << c.bypass;
        if (picksForksSeparately(c.policy)) std::cout << " | pickup gap " << c.gapMs << " ms";
        if (c.seed) std::cout << " | jitter seed " << c.seed;
        std::cout << '\n';
        sim.start();
        std::size_t cursor = 0;
        std::cout << std::fixed << std::setprecision(2);
        for (;;) {
            sim.waitForEvent(cursor);
            const auto s = sim.snapshot(cursor);
            for (const auto& event : s.events) {
                if (quiet) continue;
                std::cout << "[" << event.ms << " ms] ";
                if (event.id >= 0) std::cout << "P" << event.id << " ";
                std::cout << event.message << '\n';
            }
            cursor = s.sequence;
            if (s.status != Status::Completed && s.status != Status::Deadlocked) continue;
            sim.join();
            if (s.status == Status::Deadlocked) {
                std::cout << "\nDEADLOCK: every philosopher in the cycle holds one fork and waits for "
                             "the next.\nFork owners:";
                for (int i = 0; i < c.count; ++i) std::cout << " F" << i << "=P" << s.owners[i];
                std::cout << "\nMeals completed before the deadlock: " << meals(s) << " of "
                          << c.count * c.rounds << '\n';
                return 2;
            }
            std::cout << "\nPhilosopher   Meals   Avg wait (ms)   Max wait (ms)   Preempted\n";
            for (int i = 0; i < c.count; ++i) {
                const auto& p = s.people[i];
                std::cout << "P" << i << std::setw(16) << p.meals << std::setw(16)
                          << p.waitSum / p.grants << std::setw(16) << p.waitMax << std::setw(12)
                          << p.preempted << '\n';
            }
            std::cout << "Total duration: " << s.elapsed << " ms\nThroughput: "
                      << 1000.0 * meals(s) / s.elapsed << " meals/s\nFork utilization: "
                      << s.utilization << "%\nMaximum simultaneous eaters: " << s.peak
                      << "\nJain fairness index (mean waits): " << std::setprecision(3) << jain(s)
                      << std::setprecision(2) << "\nDeadlocks detected: " << s.deadlocks
                      << " | Preemptions: " << s.preemptions << " | Bypasses: " << s.bypasses << '\n';
            return 0;
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n' << usage;
        return 1;
    }
}
