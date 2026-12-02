#include "resource_manager.h"
#include <algorithm>
#include <stdexcept>

void Config::validate() const {
    if (count < 2 || count > 10 || rounds < 1 || rounds > 100 ||
        thinkMs < 0 || thinkMs > 60000 || eatMs < 0 || eatMs > 60000)
        throw std::invalid_argument("Use 2-10 philosophers, 1-100 rounds and 0-60000 ms durations.");
    if (bypass < 0 || bypass > 100 || gapMs < 0 || gapMs > 60000)
        throw std::invalid_argument("Use a 0-100 bypass limit and a 0-60000 ms pickup gap.");
}

int integer(const std::string& text) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos)
        throw std::invalid_argument("Expected a non-negative whole number.");
    try { return std::stoi(text); }
    catch (const std::out_of_range&) { throw std::invalid_argument("Number is too large."); }
}

const char* name(State state) {
    constexpr const char* labels[] = {"Ready", "Thinking", "Hungry", "Eating", "Finished"};
    return labels[static_cast<int>(state)];
}
const char* name(Status status) {
    constexpr const char* labels[] = {"Idle", "Running", "Paused", "Completed", "Stopped", "Deadlocked"};
    return labels[static_cast<int>(status)];
}
const char* name(Policy policy) {
    constexpr const char* labels[] = {"fifo", "bypass", "hierarchy", "waiter", "naive"};
    return labels[static_cast<int>(policy)];
}
Policy parsePolicy(const std::string& text) {
    for (Policy p : {Policy::Fifo, Policy::Bypass, Policy::Hierarchy, Policy::Waiter, Policy::Naive})
        if (text == name(p)) return p;
    throw std::invalid_argument("Policy must be fifo, bypass, hierarchy, waiter or naive.");
}
bool picksForksSeparately(Policy policy) {
    return policy == Policy::Hierarchy || policy == Policy::Waiter || policy == Policy::Naive;
}
std::pair<int, int> forkOrder(Policy policy, int count, int id) {
    const int left = id, right = (id + 1) % count;
    // Resource hierarchy: always take the lower-numbered fork first (breaks circular wait).
    if (policy == Policy::Hierarchy) return {std::min(left, right), std::max(left, right)};
    return {left, right};
}

ResourceManager::ResourceManager(Config config) : config_(config) {
    config_.validate();
    const int n = config.count;
    people_.resize(n);
    owners_.assign(n, -1);
    waitingFor_.assign(n, -1);
    preempt_.assign(n, 0);
    phase_.assign(n, 0);
    for (int i = 0; i < n; ++i) rng_.emplace_back(config.seed * 7919u + static_cast<unsigned>(i));
}
double ResourceManager::now() const {
    if (status_ != Status::Running) return accumulated_;
    return accumulated_ + std::chrono::duration<double, std::milli>(Clock::now() - epoch_).count();
}
double ResourceManager::duration(int id, int base) {
    if (!config_.seed) return base;
    return std::uniform_real_distribution<double>(0.5 * base, 1.5 * base)(rng_[id]);
}
void ResourceManager::record(double time, int id, const char* action, const std::string& message) {
    history_.push_back({history_.size() + 1, time, id, action, message});
    changed_.notify_all();
}
std::string ResourceManager::forkNames(int id) const {
    return "F" + std::to_string(id) + " and F" + std::to_string((id + 1) % config_.count);
}
void ResourceManager::begin() {
    Lock lock(mutex_);
    if (status_ != Status::Idle) throw std::logic_error("Session already started.");
    epoch_ = Clock::now();
    status_ = Status::Running;
    record(0, -1, "start", std::string("Simulation started, policy ") + name(config_.policy));
    for (int i = 0; i < config_.count; ++i) {
        people_[i].state = State::Thinking;
        phase_[i] = duration(i, config_.thinkMs);
        record(0, i, "think", "Thinking");
    }
}
bool ResourceManager::pause() {
    Lock lock(mutex_);
    if (status_ != Status::Running) return false;
    accumulated_ = now();
    status_ = Status::Paused;
    record(accumulated_, -1, "pause", "Simulation paused");
    return true;
}
bool ResourceManager::resume() {
    Lock lock(mutex_);
    if (status_ != Status::Paused) return false;
    epoch_ = Clock::now();
    status_ = Status::Running;
    record(accumulated_, -1, "resume", "Simulation resumed");
    return true;
}
void ResourceManager::stop() {
    Lock lock(mutex_);
    if (status_ != Status::Running && status_ != Status::Paused) return;
    accumulated_ = now();
    for (auto& p : people_) {
        if (p.state == State::Eating) occupied_ += 2 * (accumulated_ - p.since);
        if (p.state != State::Finished) p.state = State::Ready;
    }
    status_ = Status::Stopped;
    fifo_.clear();
    std::fill(owners_.begin(), owners_.end(), -1);
    std::fill(waitingFor_.begin(), waitingFor_.end(), -1);
    eating_ = seated_ = 0;
    record(accumulated_, -1, "stop", "Stopped and released all forks");
}
// Both condition-variable waits unlock the mutex while the philosopher sleeps.
bool ResourceManager::waitPhase(Lock& lock, double deadline) {
    for (;;) {
        changed_.wait(lock, [&] { return status_ != Status::Paused; });
        if (status_ != Status::Running) return false;
        const double remaining = deadline - now();
        if (remaining <= 0) return true;
        changed_.wait_for(lock, std::chrono::duration<double, std::milli>(remaining),
                          [&] { return status_ != Status::Running; });
    }
}
bool ResourceManager::request(int id) {
    Lock lock(mutex_);
    auto& p = people_[id];
    if (!waitPhase(lock, p.since + phase_[id])) return false;
    p.state = State::Hungry;
    p.since = now();
    fifo_.push_back(id);
    record(p.since, id, "hungry", "Hungry, joined request queue");
    return true;
}
bool ResourceManager::acquire(int id) {
    Lock lock(mutex_);
    return picksForksSeparately(config_.policy) ? acquireSeparately(lock, id) : acquirePair(lock, id);
}

// ---- Atomic pair policies: strict FIFO and bounded-bypass FIFO -------------------------
bool ResourceManager::pairFree(int id) const {
    return owners_[id] == -1 && owners_[(id + 1) % config_.count] == -1;
}
// Bounded bypass: a later request whose forks are free may overtake a blocked queue head,
// but only `bypass` times in a row. After that the head must be served first, so every
// request still waits a bounded number of grants (starvation freedom is kept) while idle
// forks are no longer wasted behind a blocked head (head-of-line blocking is reduced).
bool ResourceManager::eligible(int id) const {
    if (status_ != Status::Running || fifo_.empty() || !pairFree(id)) return false;
    if (fifo_.front() == id) return true;
    if (config_.policy != Policy::Bypass || headBypasses_ >= config_.bypass) return false;
    for (int j : fifo_) {           // earlier grantable requests keep their priority
        if (j == id) return true;
        if (pairFree(j)) return false;
    }
    return false;
}
bool ResourceManager::acquirePair(Lock& lock, int id) {
    changed_.wait(lock, [&] { return halted() || eligible(id); });
    if (halted()) return false;
    const int head = fifo_.front();
    if (head == id) {
        headBypasses_ = 0;
    } else {
        ++headBypasses_;
        ++bypasses_;
        record(now(), id, "bypass", "Overtook blocked P" + std::to_string(head) + " (" +
               std::to_string(headBypasses_) + "/" + std::to_string(config_.bypass) + ")");
    }
    owners_[id] = owners_[(id + 1) % config_.count] = id;
    grant(id);
    return true;
}

// ---- Per-fork policies: resource hierarchy, waiter (N-1 seats) and naive ------------------
bool ResourceManager::acquireSeparately(Lock& lock, int id) {
    const auto forks = forkOrder(config_.policy, config_.count, id);
    if (config_.policy == Policy::Waiter) {   // the waiter is a counting semaphore of N-1 seats
        changed_.wait(lock, [&] { return halted() || (status_ == Status::Running &&
                                                       seated_ < config_.count - 1); });
        if (halted()) return false;
        ++seated_;
        record(now(), id, "seat", "Waiter granted a seat (" + std::to_string(seated_) + "/" +
               std::to_string(config_.count - 1) + ")");
    }
    for (;;) {
        changed_.wait(lock, [&] { return halted() ||
                                         (status_ == Status::Running && owners_[forks.first] == -1); });
        if (halted()) return false;
        owners_[forks.first] = id;
        record(now(), id, "pickup", "Picked up F" + std::to_string(forks.first) + ", reaching for F" +
               std::to_string(forks.second));
        if (config_.gapMs && !waitPhase(lock, now() + config_.gapMs)) return false;
        waitingFor_[id] = forks.second;
        detectDeadlock();
        changed_.wait(lock, [&] { return halted() || preempt_[id] ||
                                         (status_ == Status::Running && owners_[forks.second] == -1); });
        waitingFor_[id] = -1;
        if (halted()) return false;
        if (preempt_[id]) {             // our first fork was taken away to break a deadlock
            preempt_[id] = 0;
            // Yield: let the neighbour that was waiting for this fork take it before we retry,
            // otherwise the victim could grab it straight back and livelock the table.
            changed_.wait(lock, [&] { return halted() || owners_[forks.first] != -1; });
            continue;
        }
        owners_[forks.second] = id;
        break;
    }
    fifo_.erase(std::find(fifo_.begin(), fifo_.end(), id));
    grant(id);
    return true;
}

// Wait-for graph: philosopher i -> owner of the fork i is waiting for. Every node has at most
// one outgoing edge, so a deadlock is exactly a cycle reachable by following those edges.
void ResourceManager::detectDeadlock() {
    const int n = config_.count;
    auto next = [&](int i) {
        const int fork = waitingFor_[i];
        const int owner = fork < 0 ? -1 : owners_[fork];
        return owner == i ? -1 : owner;
    };
    for (int start = 0; start < n; ++start) {
        std::vector<int> path;
        std::vector<char> onPath(n, 0);
        int node = start;
        while (node >= 0 && !onPath[node]) {
            onPath[node] = 1;
            path.push_back(node);
            node = next(node);
        }
        if (node < 0) continue;
        std::vector<int> cycle(std::find(path.begin(), path.end(), node), path.end());
        cycle_ = cycle;
        ++deadlocks_;
        std::string text = "Deadlock detected: ";
        for (int i : cycle) text += "P" + std::to_string(i) + " -> ";
        text += "P" + std::to_string(cycle.front());
        const double time = now();
        record(time, -1, "deadlock", text);
        if (!config_.recover) {
            accumulated_ = time;
            status_ = Status::Deadlocked;
            record(time, -1, "halt", "Run halted in deadlock (recovery disabled)");
            return;
        }
        // Recovery by preemption. The victim is the best-fed philosopher in the cycle, so the
        // rollback cost falls on whoever has made the most progress, not on a starving one.
        int victim = cycle.front();
        for (int i : cycle)
            if (people_[i].meals > people_[victim].meals ||
                (people_[i].meals == people_[victim].meals && i > victim)) victim = i;
        const int held = forkOrder(config_.policy, n, victim).first;
        owners_[held] = -1;
        waitingFor_[victim] = -1;
        preempt_[victim] = 1;
        ++preemptions_;
        ++people_[victim].preempted;
        record(time, victim, "preempt", "Preempted: released F" + std::to_string(held) +
               " to break the deadlock");
        return;
    }
}

void ResourceManager::grant(int id) {
    const double time = now();
    auto& p = people_[id];
    const double wait = time - p.since;
    p.waitSum += wait;
    p.waitMax = std::max(p.waitMax, wait);
    ++p.grants;
    if (!picksForksSeparately(config_.policy)) fifo_.erase(std::find(fifo_.begin(), fifo_.end(), id));
    p.state = State::Eating;
    p.since = time;
    phase_[id] = duration(id, config_.eatMs);
    peak_ = std::max(peak_, ++eating_);
    record(time, id, "acquire", "Eating, acquired " + forkNames(id));
}
bool ResourceManager::finishMeal(int id) {
    Lock lock(mutex_);
    auto& p = people_[id];
    if (!waitPhase(lock, p.since + phase_[id])) return false;
    const double time = now();
    occupied_ += 2 * (time - p.since);
    owners_[id] = owners_[(id + 1) % config_.count] = -1;
    --eating_;
    if (config_.policy == Policy::Waiter) --seated_;
    ++p.meals;
    record(time, id, "release", "Released " + forkNames(id) + ", meal " + std::to_string(p.meals));
    p.since = time;
    if (p.meals == config_.rounds) {
        p.state = State::Finished;
        record(time, id, "finish", "Finished");
        if (++finished_ == config_.count) {
            accumulated_ = time;
            status_ = Status::Completed;
            record(time, -1, "complete", "All philosophers finished");
        }
    } else {
        p.state = State::Thinking;
        phase_[id] = duration(id, config_.thinkMs);
        record(time, id, "think", "Thinking");
    }
    return true;
}
Snapshot ResourceManager::snapshot(std::size_t after) const {
    Lock lock(mutex_);
    const double elapsed = now();
    double occupied = occupied_;
    for (const auto& p : people_)
        if (p.state == State::Eating) occupied += 2 * (elapsed - p.since);
    const double utilization = elapsed ? 100 * occupied / (config_.count * elapsed) : 0;
    return {config_, status_, elapsed, utilization, eating_, peak_, people_, owners_,
            {fifo_.begin(), fifo_.end()}, {history_.begin() + std::min(after, history_.size()),
            history_.end()}, history_.size(), deadlocks_, preemptions_, bypasses_, cycle_};
}
void ResourceManager::waitForEvent(std::size_t after) const {
    Lock lock(mutex_);
    changed_.wait(lock, [&] { return history_.size() > after || status_ == Status::Completed ||
                                    halted(); });
}
