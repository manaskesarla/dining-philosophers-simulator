#pragma once
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>

// Fork-allocation strategies. Fifo and Bypass grant both forks atomically;
// Hierarchy, Waiter and Naive pick the two forks up one at a time.
enum class Policy { Fifo, Bypass, Hierarchy, Waiter, Naive };
const char* name(Policy policy);
Policy parsePolicy(const std::string& text);
bool picksForksSeparately(Policy policy);
// The order in which philosopher `id` picks up its forks under a per-fork policy.
std::pair<int, int> forkOrder(Policy policy, int count, int id);

struct Config {
    int count = 5, rounds = 3, thinkMs = 700, eatMs = 450;
    Policy policy = Policy::Fifo;
    int bypass = 3;          // Bypass: how often the queue head may be overtaken
    int gapMs = 0;           // per-fork policies: delay between first and second pickup
    bool recover = true;     // on deadlock: preempt a victim (true) or halt the run (false)
    unsigned seed = 0;       // 0 = fixed durations, otherwise +/-50% seeded jitter
    void validate() const;
};
int integer(const std::string& text);

enum class State { Ready, Thinking, Hungry, Eating, Finished };
enum class Status { Idle, Running, Paused, Completed, Stopped, Deadlocked };
const char* name(State state);
const char* name(Status status);

struct Event {
    std::size_t seq;
    double ms;
    int id; // -1 denotes a session event
    std::string action, message;
};
struct Result {
    State state = State::Ready;
    int meals = 0, grants = 0, preempted = 0;
    double waitSum = 0, waitMax = 0, since = 0;
};
struct Snapshot {
    Config config;
    Status status;
    double elapsed, utilization;
    int eaters, peak;
    std::vector<Result> people;
    std::vector<int> owners, queue;
    std::vector<Event> events;
    std::size_t sequence;
    int deadlocks, preemptions, bypasses;
    std::vector<int> cycle; // most recent wait-for cycle, empty if none was ever found
};

class ResourceManager {
public:
    explicit ResourceManager(Config config);
    void begin();
    bool pause();
    bool resume();
    void stop();
    bool request(int id);
    bool acquire(int id);
    bool finishMeal(int id);
    Snapshot snapshot(std::size_t after = 0) const;
    void waitForEvent(std::size_t after) const;

private:
    using Clock = std::chrono::steady_clock;
    using Lock = std::unique_lock<std::mutex>;
    double now() const; // active milliseconds, called with mutex held
    bool halted() const { return status_ == Status::Stopped || status_ == Status::Deadlocked; }
    bool waitPhase(Lock& lock, double deadline);
    bool pairFree(int id) const;
    bool eligible(int id) const;
    bool acquirePair(Lock& lock, int id);
    bool acquireSeparately(Lock& lock, int id);
    void grant(int id);
    void detectDeadlock();
    double duration(int id, int base);
    void record(double time, int id, const char* action, const std::string& message);
    std::string forkNames(int id) const;
    const Config config_;
    mutable std::mutex mutex_;
    mutable std::condition_variable changed_;
    Status status_ = Status::Idle;
    Clock::time_point epoch_;
    double accumulated_ = 0, occupied_ = 0;
    int eating_ = 0, peak_ = 0, finished_ = 0;
    int seated_ = 0, headBypasses_ = 0, bypasses_ = 0, deadlocks_ = 0, preemptions_ = 0;
    std::vector<Result> people_;
    std::vector<int> owners_, waitingFor_;
    std::vector<char> preempt_;
    std::vector<double> phase_;      // length of each philosopher's current think/eat phase
    std::vector<std::mt19937> rng_;
    std::vector<int> cycle_;
    std::deque<int> fifo_;           // hungry philosophers in arrival order
    std::vector<Event> history_;
};
