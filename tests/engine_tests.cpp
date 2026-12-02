#include "simulation.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace std::chrono_literals;
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Reconstruct every pickup, grant, release and waiting interval independently of snapshots.
void audit(const Snapshot& s) {
    const int n = s.config.count;
    const Policy policy = s.config.policy;
    std::deque<int> queue;
    std::vector<int> owners(n, -1), meals(n);
    std::vector<double> hungry(n), acquired(n), waits(n), longest(n);
    double occupied = 0, previousTime = 0;
    int concurrent = 0, peak = 0, headBypasses = 0, bypasses = 0, preemptions = 0;
    std::size_t seq = 0;
    for (const auto& e : s.events) {
        check(e.seq == ++seq && e.ms >= previousTime, "event ordering");
        previousTime = e.ms;
        int id = e.id, right = (id + 1) % n;
        const auto forks = forkOrder(policy, n, std::max(id, 0));
        if (e.action == "hungry") {
            queue.push_back(id);
            hungry[id] = e.ms;
        } else if (e.action == "pickup") {
            check(picksForksSeparately(policy) && owners[forks.first] == -1, "pickup of an owned fork");
            owners[forks.first] = id;
        } else if (e.action == "preempt") {
            check(owners[forks.first] == id && owners[forks.second] != id, "preempt of a non-holder");
            owners[forks.first] = -1;
            ++preemptions;
        } else if (e.action == "bypass") {
            check(policy == Policy::Bypass && !queue.empty() && queue.front() != id, "bypass outside policy");
            check(++headBypasses <= s.config.bypass, "bypass bound exceeded");
            ++bypasses;
        } else if (e.action == "acquire") {
            auto it = std::find(queue.begin(), queue.end(), id);
            check(it != queue.end(), "grant without request");
            if (policy == Policy::Fifo) check(it == queue.begin(), "FIFO order");
            if (it == queue.begin()) headBypasses = 0;
            queue.erase(it);
            if (picksForksSeparately(policy))
                check(owners[forks.first] == id && owners[forks.second] == -1, "second fork ownership");
            else
                check(owners[id] == -1 && owners[right] == -1, "adjacent or double ownership");
            owners[id] = owners[right] = id;
            acquired[id] = e.ms;
            waits[id] += e.ms - hungry[id];
            longest[id] = std::max(longest[id], e.ms - hungry[id]);
            peak = std::max(peak, ++concurrent);
        } else if (e.action == "release") {
            check(owners[id] == id && owners[right] == id, "release by non-owner");
            owners[id] = owners[right] = -1;
            occupied += 2 * (e.ms - acquired[id]);
            ++meals[id];
            --concurrent;
        }
    }
    check(s.status == Status::Completed && queue.empty() && s.queue.empty(), "completion");
    check(s.owners == owners && s.eaters == 0 && concurrent == 0, "fork cleanup");
    check(s.peak == peak && peak <= n / 2, "peak concurrency");
    check(s.bypasses == bypasses && s.preemptions == preemptions, "bypass and preemption counters");
    check(s.utilization >= 0 && s.utilization <= 100.000001, "utilization bounds");
    check(std::abs(s.utilization - 100 * occupied / (n * s.elapsed)) < 1e-6, "fork time");
    for (int i = 0; i < n; ++i) {
        const auto& p = s.people[i];
        check(p.state == State::Finished && p.meals == s.config.rounds &&
              p.meals == meals[i] && p.meals == p.grants, "fair completion");
        check(std::abs(waits[i] - p.waitSum) < 1e-6 && longest[i] == p.waitMax, "wait metrics");
    }
}
Snapshot run(const Config& c) {
    Simulation sim(c);
    sim.start();
    auto s = sim.snapshot();
    while (s.status != Status::Completed && s.status != Status::Deadlocked) {
        sim.waitForEvent(s.sequence);
        s = sim.snapshot();
    }
    sim.join();
    return sim.snapshot();
}
void policyTests() {
    const Policy all[] = {Policy::Fifo, Policy::Bypass, Policy::Hierarchy, Policy::Waiter, Policy::Naive};
    for (Policy policy : all) for (int n : {2, 5, 10}) for (unsigned seed : {0u, 7u}) {
        Config c{n, 20, 2, 2, policy, 2, 1, true, seed};
        const auto s = run(c);
        audit(s);
        if (policy == Policy::Hierarchy || policy == Policy::Waiter)
            check(s.deadlocks == 0, "deadlock-free policy produced a wait-for cycle");
    }
    std::cout << "PASS all 5 policies x 2/5/10 philosophers x fixed and jittered timing\n";

    // The textbook algorithm: everyone grabs the left fork, pauses, then reaches right.
    const auto dead = run({5, 3, 0, 10, Policy::Naive, 3, 60, false, 0});
    check(dead.status == Status::Deadlocked && dead.deadlocks == 1 && dead.cycle.size() == 5,
          "naive deadlock detected as a 5-cycle");
    for (int i = 0; i < 5; ++i) check(dead.owners[i] == i, "each philosopher holds its left fork");
    const auto healed = run({5, 3, 0, 10, Policy::Naive, 3, 60, true, 0});
    audit(healed);
    check(healed.deadlocks >= 1 && healed.preemptions == healed.deadlocks, "deadlock recovery");
    std::cout << "PASS wait-for-graph deadlock detection and preemption recovery\n";

    // Bounded bypass, driven by hand so the arrival order is scheduler-independent.
    ResourceManager table({7, 1, 0, 0, Policy::Bypass, 1, 0, true, 0});
    table.begin();
    check(table.request(0) && table.acquire(0), "P0 eats with F0 and F1");
    check(table.request(1), "P1 waits behind P0 for F1");
    check(table.request(3) && table.acquire(3), "P3 bypasses the blocked head");
    check(table.request(5), "P5 requests a free pair");
    std::thread p1([&] { table.acquire(1); }), p5([&] { table.acquire(5); });
    std::this_thread::sleep_for(50ms);
    auto s = table.snapshot();
    check(s.eaters == 2 && s.bypasses == 1 && s.people[5].state == State::Hungry,
          "bypass limit of 1 holds P5 back");
    table.finishMeal(0);
    p1.join();
    p5.join();
    s = table.snapshot();
    check(s.people[1].state == State::Eating && s.people[5].state == State::Eating, "head then P5 served");
    table.stop();
    std::cout << "PASS bounded bypass limit\n";
}
void controlTests() {
    Simulation sim({5, 3, 0, 30});
    sim.start();
    auto s = sim.snapshot();
    while (!s.eaters) {
        sim.waitForEvent(s.sequence);
        s = sim.snapshot();
        check(s.status == Status::Running, "expected active meal");
    }
    check(sim.pause() && !sim.pause(), "pause");
    auto before = sim.snapshot();
    std::this_thread::sleep_for(75ms);
    auto after = sim.snapshot(before.sequence);
    check(after.events.empty() && after.elapsed == before.elapsed && before.owners == after.owners,
          "pause freezes all workers and the clock");
    check(sim.resume() && !sim.resume(), "resume");
    sim.join();
    audit(sim.snapshot());

    Simulation longRun({10, 100, 0, 60000});
    longRun.start();
    longRun.pause();
    longRun.stop();
    s = longRun.snapshot();
    check(s.status == Status::Stopped && s.eaters == 0 && s.queue.empty(), "cancel while paused");
    check(std::all_of(s.owners.begin(), s.owners.end(), [](int owner){ return owner < 0; }),
          "cancel releases forks");
}
int main() {
    try {
        for (int n : {2, 5, 10}) for (int rounds : {3, 5, 100}) {
            Simulation sim({n, rounds, 0, 1});
            sim.start();
            sim.join();
            audit(sim.snapshot());
            std::cout << "PASS " << n << " philosophers x " << rounds << " rounds\n";
        }
        // A controlled arrival order guarantees that this overlap test is scheduler-independent.
        ResourceManager table({5, 1, 0, 0});
        table.begin();
        for (int id : {0, 2}) check(table.request(id) && table.acquire(id), "disjoint grant");
        check(table.snapshot().eaters == 2, "non-adjacent simultaneous grants");
        table.finishMeal(0);
        table.finishMeal(2);
        table.stop();
        controlTests();
        policyTests();
        for (Config cfg : {Config{1,1,0,0}, {11,1,0,0}, {5,0,0,0}, {5,101,0,0},
                           {5,3,-1,0}, {5,3,0,60001}}) {
            bool rejected = false;
            try { Simulation invalid(cfg); } catch (const std::invalid_argument&) { rejected = true; }
            check(rejected, "invalid configuration accepted");
        }
        for (const char* value : {"", "-1", "2.5", "5x", "9999999999999"}) {
            bool rejected = false;
            try { integer(value); } catch (const std::invalid_argument&) { rejected = true; }
            check(rejected, "invalid integer accepted");
        }
        std::cout << "PASS concurrency, lifecycle and invalid inputs\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
