#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>

#include <kairo/blocking_io.hpp>
#include <kairo/executor.hpp>

#define private public
#include "kairo/blocking_io_executor.hpp"
#undef private
#include "kairo/util/thread_utils.hpp"

#if defined(__linux__)
#include <sched.h>
#endif

using namespace kairo;

#define TEST_ASSERT(condition, message)                                      \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::cerr << "FAILED: " << message << " at " << __FILE__      \
                      << ':' << __LINE__ << '\n';                          \
            return false;                                                    \
        }                                                                    \
    } while (0)

namespace {

// GCC 9 无 <latch>（libstdc++ 11 才有）：本测试只用单次闸门的
// count_down/wait，mutex+cv 等价实现即可。
class Latch {
public:
    explicit Latch(std::ptrdiff_t expected) : remaining_(expected) {}

    void count_down(std::ptrdiff_t update = 1) {
        bool ready = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            remaining_ -= update;
            ready = remaining_ <= 0;
        }
        if (ready) {
            cv_.notify_all();
        }
    }

    void wait() const {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return remaining_ <= 0; });
    }

private:
    mutable std::mutex mutex_;
    mutable std::condition_variable cv_;
    std::ptrdiff_t remaining_;
};

// 有界轮询（约 3 秒）：执行器在 worker 线程上异步完成的收尾对测试可见。
bool wait_until(const std::function<bool()>& predicate) {
    for (int i = 0; i < 3000; ++i) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return predicate();
}

struct WorkerState {
    Latch entered{1};
    Latch exited{1};
    std::mutex mutex;
    std::condition_variable cv;
    bool woken = false;
    std::atomic<unsigned> wakeup_count{0};
};

class BlockingWorker final : public IBlockingIoWorker {
public:
    explicit BlockingWorker(std::shared_ptr<WorkerState> state)
        : state_(std::move(state)) {}

    void run(StopToken stop_token) override {
        state_->entered.count_down();
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->cv.wait(lock, [this, stop_token] {
            return state_->woken || stop_token.stop_requested();
        });
        state_->exited.count_down();
    }

    void wakeup() noexcept override {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->woken = true;
        }
        state_->wakeup_count.fetch_add(1, std::memory_order_relaxed);
        state_->cv.notify_all();
    }

private:
    std::shared_ptr<WorkerState> state_;
};

class ThrowingWorker final : public IBlockingIoWorker {
public:
    explicit ThrowingWorker(std::shared_ptr<Latch> failed)
        : failed_(std::move(failed)) {}

    void run(StopToken) override {
        failed_->count_down();
        throw std::runtime_error("transport failed");
    }

    void wakeup() noexcept override {}

private:
    std::shared_ptr<Latch> failed_;
};

class SelfStoppingWorker final : public IBlockingIoWorker {
public:
    explicit SelfStoppingWorker(std::shared_ptr<Latch> stopped)
        : stopped_(std::move(stopped)) {}

    void set_executor(BlockingIoExecutor* executor) {
        executor_ = executor;
    }

    void run(StopToken) override {
        executor_->stop();
        stopped_->count_down();
    }

    void wakeup() noexcept override {}

private:
    BlockingIoExecutor* executor_ = nullptr;
    std::shared_ptr<Latch> stopped_;
};

class ReturningWorker final : public IBlockingIoWorker {
public:
    explicit ReturningWorker(std::shared_ptr<Latch> returned)
        : returned_(std::move(returned)) {}

    void run(StopToken) override {
        returned_->count_down();
    }

    void wakeup() noexcept override {}

private:
    std::shared_ptr<Latch> returned_;
};

// 记录 run() 入口处的调度属性：执行器在调用 worker_->run() 之前完成全部
// 线程属性设置，所以 run() 开头的读数就是应用结果。
class SchedulingProbeWorker final : public IBlockingIoWorker {
public:
    explicit SchedulingProbeWorker(std::shared_ptr<WorkerState> state)
        : state_(std::move(state)) {}

    void run(StopToken stop_token) override {
        priority_readback.store(kairo::util::get_current_thread_priority());
#if defined(__linux__)
        policy_readback.store(sched_getscheduler(0));
#endif
        state_->entered.count_down();
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->cv.wait(lock, [this, stop_token] {
            return state_->woken || stop_token.stop_requested();
        });
        state_->exited.count_down();
    }

    void wakeup() noexcept override {
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->woken = true;
        }
        state_->cv.notify_all();
    }

    std::atomic<int> priority_readback{-1};
#if defined(__linux__)
    std::atomic<int> policy_readback{-1};
#endif

private:
    std::shared_ptr<WorkerState> state_;
};

// 独立于被测执行器探测本进程能否申请优先级 80：与用例请求同一数值，
// RLIMIT_RTPRIO 的上限语义才一致。在一次性线程里探测，成败都随线程结束，
// 不改测试主线程的调度。
bool can_request_priority_80() {
    bool granted = false;
    std::thread probe([&] { granted = kairo::util::set_current_thread_priority(80); });
    probe.join();
    return granted;
}

BlockingIoConfig valid_config() {
    BlockingIoConfig config;
    config.thread_name = "io_test";
    return config;
}

bool test_facade_lifecycle_and_wakeup() {
    std::cout << "Testing blocking I/O facade lifecycle...\n";

    Executor executor;
    auto state = std::make_shared<WorkerState>();
    TEST_ASSERT(executor.register_blocking_io_worker(
                    "lcm_rx", valid_config(), std::make_unique<BlockingWorker>(state)),
                "worker registration should succeed");
    TEST_ASSERT(executor.start_blocking_io_worker("lcm_rx"),
                "worker start should succeed");
    state->entered.wait();

    auto status = executor.get_blocking_io_worker_status("lcm_rx");
    TEST_ASSERT(status.name == "lcm_rx", "status name should match");
    TEST_ASSERT(status.is_running, "worker should be running");
    TEST_ASSERT(status.ready, "worker should be ready after entering run");
    TEST_ASSERT(!executor.start_blocking_io_worker("lcm_rx"),
                "second start should be rejected");

    executor.stop_blocking_io_worker("lcm_rx");
    state->exited.wait();
    status = executor.get_blocking_io_worker_status("lcm_rx");
    TEST_ASSERT(!status.is_running, "worker should stop after wakeup and join");
    TEST_ASSERT(status.stop_requested, "stop should be observable");
    TEST_ASSERT(status.stop_reason == BlockingIoStopReason::Requested,
                "requested stop should retain its reason");
    TEST_ASSERT(status.wakeup_count >= 1, "executor should invoke worker wakeup");
    TEST_ASSERT(state->wakeup_count.load(std::memory_order_relaxed) >= 1,
                "worker should observe at least one wakeup");

    const uint64_t wakeups_after_stop = status.wakeup_count;
    executor.stop_blocking_io_worker("lcm_rx");
    TEST_ASSERT(executor.get_blocking_io_worker_status("lcm_rx").wakeup_count ==
                    wakeups_after_stop,
                "repeated stop should not wake an already joined worker again");

    executor.shutdown();
    return true;
}

bool test_registration_validation_and_worker_failure() {
    std::cout << "Testing blocking I/O validation and worker failure...\n";

    Executor executor;
    BlockingIoConfig invalid;
    invalid.thread_name = "";
    auto invalid_failed = std::make_shared<Latch>(1);
    auto invalid_result = executor.register_blocking_io_worker(
        "invalid", invalid, std::make_unique<ThrowingWorker>(invalid_failed));
    TEST_ASSERT(!invalid_result.ok && invalid_result.error_code == ExecutorErrorCode::InvalidConfig,
                "empty thread name should fail validation");
    TEST_ASSERT(executor.get_failure_status().submit_rejected_count == 1,
                "registration validation failure should be visible through facade diagnostics");
    const auto missing_result = executor.start_blocking_io_worker("missing_io");
    TEST_ASSERT(!missing_result.ok && missing_result.error_code == ExecutorErrorCode::NotFound,
                "starting an unknown I/O worker should report NotFound");
    TEST_ASSERT(executor.get_blocking_io_worker_status("missing_io").name == "missing_io",
                "missing I/O worker status should retain the requested name");

    auto failed = std::make_shared<Latch>(1);
    auto result = executor.register_blocking_io_worker(
        "throwing", valid_config(), std::make_unique<ThrowingWorker>(failed));
    TEST_ASSERT(result.ok, "throwing worker should register");
    TEST_ASSERT(executor.start_blocking_io_worker("throwing"),
                "worker thread creation should still succeed");

    failed->wait();
    executor.stop_blocking_io_worker("throwing");
    const auto status = executor.get_blocking_io_worker_status("throwing");
    TEST_ASSERT(!status.is_running, "throwing worker should stop itself");
    TEST_ASSERT(status.stop_reason == BlockingIoStopReason::WorkerException,
                "worker exception should be recorded separately from task exceptions");
    TEST_ASSERT(status.last_error_message == "transport failed",
                "worker exception message should be retained");
    TEST_ASSERT(executor.get_failure_status().task_exception_count == 0,
                "runtime transport failure must not become a task exception");

    executor.shutdown();
    return true;
}

bool test_cross_executor_name_conflicts() {
    std::cout << "Testing blocking I/O cross-executor name conflicts...\n";

    Executor executor;
    auto state = std::make_shared<WorkerState>();
    TEST_ASSERT(executor.register_blocking_io_worker(
                    "shared_name", valid_config(), std::make_unique<BlockingWorker>(state)),
                "I/O worker registration should succeed");

    RealtimeThreadConfig realtime_config;
    realtime_config.thread_name = "name_conflict_rt";
    realtime_config.cycle_period_ns = 1'000'000;
    realtime_config.cycle_callback = [] {};
    const auto realtime_result =
        executor.register_realtime_task("shared_name", realtime_config);
    TEST_ASSERT(!realtime_result.ok &&
                    realtime_result.error_code == ExecutorErrorCode::DuplicateName,
                "realtime registration must reject an I/O worker name");

    executor.stop_blocking_io_worker("shared_name");
    executor.shutdown();
    return true;
}

bool test_concurrent_stop_is_serialized() {
    std::cout << "Testing concurrent blocking I/O stop...\n";

    Executor executor;
    auto state = std::make_shared<WorkerState>();
    TEST_ASSERT(executor.register_blocking_io_worker(
                    "can_rx", valid_config(), std::make_unique<BlockingWorker>(state)),
                "worker registration should succeed");
    TEST_ASSERT(executor.start_blocking_io_worker("can_rx"),
                "worker start should succeed");
    state->entered.wait();

    std::thread first([&] { executor.stop_blocking_io_worker("can_rx"); });
    std::thread second([&] { executor.stop_blocking_io_worker("can_rx"); });
    first.join();
    second.join();
    state->exited.wait();

    const auto status = executor.get_blocking_io_worker_status("can_rx");
    TEST_ASSERT(!status.is_running, "concurrent stop should leave worker stopped");
    TEST_ASSERT(status.wakeup_count == 1,
                "concurrent stop should issue one wakeup for the active worker");
    executor.shutdown();
    return true;
}

bool test_start_failure_and_timeout_rollback() {
    std::cout << "Testing blocking I/O start rollback...\n";

    auto state = std::make_shared<WorkerState>();
    BlockingIoExecutor creation_failure(
        "creation_failure", valid_config(), std::make_unique<BlockingWorker>(state));
    creation_failure.thread_factory_ = [](std::function<void(StopToken)>) -> kairo::detail::JThread {
        throw std::system_error(
            std::make_error_code(std::errc::resource_unavailable_try_again),
            "test thread creation failure");
    };
    TEST_ASSERT(!creation_failure.start(), "thread creation failure should reject start");
    auto status = creation_failure.get_status();
    TEST_ASSERT(!status.is_running && status.stop_reason == BlockingIoStopReason::StartFailed,
                "thread creation failure should roll status back to StartFailed");

    auto timeout_state = std::make_shared<WorkerState>();
    auto timeout_config = valid_config();
    timeout_config.startup_timeout = std::chrono::milliseconds(1);
    BlockingIoExecutor timeout_executor(
        "startup_timeout", timeout_config, std::make_unique<BlockingWorker>(timeout_state));
    timeout_executor.thread_factory_ = [](std::function<void(StopToken)>) {
        return kairo::detail::JThread([](StopToken stop_token) {
            while (!stop_token.stop_requested()) {
                std::this_thread::yield();
            }
        });
    };
    TEST_ASSERT(!timeout_executor.start(), "missing ready signal should time out startup");
    status = timeout_executor.get_status();
    TEST_ASSERT(!status.is_running && status.stop_reason == BlockingIoStopReason::StartFailed,
                "startup timeout should stop and roll status back");
    TEST_ASSERT(status.wakeup_count == 1,
                "startup timeout should wake the owned worker before join");
    return true;
}

bool test_worker_self_stop_defers_join() {
    std::cout << "Testing blocking I/O worker self-stop...\n";

    auto stopped = std::make_shared<Latch>(1);
    auto worker = std::make_unique<SelfStoppingWorker>(stopped);
    auto* worker_ptr = worker.get();
    BlockingIoExecutor executor("self_stop", valid_config(), std::move(worker));
    worker_ptr->set_executor(&executor);

    TEST_ASSERT(executor.start(), "self-stopping worker should start");
    stopped->wait();
    executor.stop();
    const auto status = executor.get_status();
    TEST_ASSERT(!status.is_running, "external stop should join a self-stopped worker");
    TEST_ASSERT(status.stop_reason == BlockingIoStopReason::Requested,
                "self-stop should retain the requested stop reason");
    return true;
}

bool test_unrequested_worker_return_is_observable() {
    std::cout << "Testing blocking I/O unexpected worker return...\n";

    Executor executor;
    auto returned = std::make_shared<Latch>(1);
    TEST_ASSERT(executor.register_blocking_io_worker(
                    "returning", valid_config(), std::make_unique<ReturningWorker>(returned)),
                "returning worker registration should succeed");
    TEST_ASSERT(executor.start_blocking_io_worker("returning"),
                "returning worker should start");
    returned->wait();
    // worker 的 count_down 发生在 run() 内部，早于执行器写入 stop_reason：
    // 此时立刻 stop()，停止请求会赶在收尾之前落地，原因被如实判成
    // Requested。等执行器收尾完成（running 落下）再 stop，断言的才是
    // "收尾结果不被后续 stop 覆盖"。
    TEST_ASSERT(wait_until([&] {
            return !executor.get_blocking_io_worker_status("returning").is_running;
        }),
        "executor should finish its exit bookkeeping after the worker returns");
    executor.stop_blocking_io_worker("returning");
    const auto status = executor.get_blocking_io_worker_status("returning");
    TEST_ASSERT(status.stop_reason == BlockingIoStopReason::WorkerReturned,
                "unrequested worker return should remain observable after join");
    executor.shutdown();
    return true;
}

bool test_shutdown_false_joins_io_worker() {
    std::cout << "Testing shutdown(false) joins blocking I/O worker...\n";

    Executor executor;
    auto state = std::make_shared<WorkerState>();
    TEST_ASSERT(executor.register_blocking_io_worker(
                    "serial_rx", valid_config(), std::make_unique<BlockingWorker>(state)),
                "worker registration should succeed");
    TEST_ASSERT(executor.start_blocking_io_worker("serial_rx"),
                "worker start should succeed");
    state->entered.wait();

    executor.shutdown(false);
    state->exited.wait();
    TEST_ASSERT(state->wakeup_count.load(std::memory_order_relaxed) >= 1,
                "shutdown(false) must wake and join owned I/O workers");
    TEST_ASSERT(executor.get_blocking_io_worker_list().empty(),
                "shutdown should remove I/O executors from the registry");
    return true;
}

bool test_instance_destructor_joins_io_worker() {
    std::cout << "Testing blocking I/O instance destructor...\n";

    auto state = std::make_shared<WorkerState>();
    {
        Executor executor;
        TEST_ASSERT(executor.register_blocking_io_worker(
                        "raii_rx", valid_config(), std::make_unique<BlockingWorker>(state)),
                    "worker registration should succeed");
        TEST_ASSERT(executor.start_blocking_io_worker("raii_rx"),
                    "worker start should succeed");
        state->entered.wait();
    }
    state->exited.wait();
    TEST_ASSERT(state->wakeup_count.load(std::memory_order_relaxed) == 1,
                "Executor destructor should wake and join an owned I/O worker once");
    return true;
}

bool test_mixed_executor_shutdown() {
    std::cout << "Testing mixed executor shutdown...\n";

    Executor executor;
    auto state = std::make_shared<WorkerState>();
    TEST_ASSERT(executor.register_blocking_io_worker(
                    "mixed_io", valid_config(), std::make_unique<BlockingWorker>(state)),
                "I/O worker registration should succeed");

    RealtimeThreadConfig realtime_config;
    realtime_config.thread_name = "mixed_rt";
    realtime_config.cycle_period_ns = 1'000'000;
    realtime_config.enable_process_memory_lock = false;
    realtime_config.timer_slack_ns = 0;
    realtime_config.cycle_callback = [] {};
    TEST_ASSERT(executor.register_realtime_task("mixed_rt", realtime_config),
                "realtime executor registration should succeed");
    TEST_ASSERT(executor.start_realtime_task("mixed_rt"),
                "realtime executor start should succeed");
    TEST_ASSERT(executor.start_blocking_io_worker("mixed_io"),
                "I/O worker start should succeed");
    state->entered.wait();
    TEST_ASSERT(executor.submit_periodic(1, [] {}).valid(),
                "periodic task should start the timer and async executor");

    executor.shutdown(false);
    state->exited.wait();
    TEST_ASSERT(executor.get_blocking_io_worker_list().empty(),
                "mixed shutdown should clear I/O registry");
    return true;
}

bool test_thread_priority_default_keeps_inherited_scheduling() {
    std::cout << "Testing blocking I/O default scheduling...\n";
#if defined(__linux__)
    const int inherited_policy = sched_getscheduler(0);
#endif

    Executor executor;
    auto state = std::make_shared<WorkerState>();
    auto worker = std::make_unique<SchedulingProbeWorker>(state);
    [[maybe_unused]] auto* probe = worker.get();
    TEST_ASSERT(executor.register_blocking_io_worker(
                    "plain_io", valid_config(), std::move(worker)),
                "worker registration should succeed");
    TEST_ASSERT(executor.start_blocking_io_worker("plain_io"),
                "worker start should succeed");
    state->entered.wait();

    TEST_ASSERT(!executor.get_blocking_io_worker_status("plain_io").priority_applied,
                "default thread_priority=0 must not report a priority change");
#if defined(__linux__)
    TEST_ASSERT(probe->policy_readback.load() == inherited_policy,
                "default worker must keep the scheduling policy it inherited");
#endif
    executor.stop_blocking_io_worker("plain_io");
    executor.shutdown();
    return true;
}

bool test_thread_priority_range_is_validated() {
    std::cout << "Testing blocking I/O thread_priority validation...\n";

    Executor executor;
    for (const int out_of_range : {-1, 100}) {
        auto config = valid_config();
        config.thread_priority = out_of_range;
        const auto result = executor.register_blocking_io_worker(
            "bad_priority", config,
            std::make_unique<BlockingWorker>(std::make_shared<WorkerState>()));
        TEST_ASSERT(!result.ok && result.error_code == ExecutorErrorCode::InvalidConfig,
                    "thread_priority outside 0-99 should fail validation");
    }
    // 边界值合法。只注册不启动：99 是系统最高实时优先级，测试里不真申请。
    for (const int boundary : {1, 99}) {
        auto config = valid_config();
        config.thread_priority = boundary;
        TEST_ASSERT(executor.register_blocking_io_worker(
                        "boundary_" + std::to_string(boundary), config,
                        std::make_unique<BlockingWorker>(std::make_shared<WorkerState>())),
                    "thread_priority 1 and 99 should pass validation");
    }

    // ExecutorManager 直连入口不经 facade 校验，必须自己拒绝越界值。
    ExecutorManager manager;
    auto config = valid_config();
    config.thread_priority = 100;
    TEST_ASSERT(manager.create_blocking_io_executor(
                    "bad_priority", config,
                    std::make_unique<BlockingWorker>(std::make_shared<WorkerState>())) == nullptr,
                "ExecutorManager must reject an out-of-range thread_priority");
    config.thread_priority = 80;
    TEST_ASSERT(manager.create_blocking_io_executor(
                    "in_range", config,
                    std::make_unique<BlockingWorker>(std::make_shared<WorkerState>())) != nullptr,
                "ExecutorManager must accept a thread_priority within 0-99");

    // 直连构造绕过上面两处入口校验，执行器自己必须守住范围：越界值既不
    // 提权，也不得落到 util 的 nice 分支把 worker 降成 nice 19。
#if defined(__linux__)
    const int inherited_priority = kairo::util::get_current_thread_priority();
#endif
    for (const int out_of_range : {-1, 100}) {
        auto direct_config = valid_config();
        direct_config.thread_priority = out_of_range;
        auto state = std::make_shared<WorkerState>();
        auto worker = std::make_unique<SchedulingProbeWorker>(state);
        [[maybe_unused]] auto* probe = worker.get();
        BlockingIoExecutor direct_executor(
            "direct_bad_priority", direct_config, std::move(worker));
        TEST_ASSERT(direct_executor.start(),
                    "an out-of-range priority must not stop a directly built executor from starting");
        state->entered.wait();
        TEST_ASSERT(!direct_executor.get_status().priority_applied,
                    "an out-of-range priority must never be reported as applied");
#if defined(__linux__)
        TEST_ASSERT(probe->priority_readback.load() == inherited_priority,
                    "an out-of-range priority must leave the worker's nice value untouched");
#endif
        direct_executor.stop();
    }
    executor.shutdown();
    return true;
}

bool test_thread_priority_application_matches_capability() {
    std::cout << "Testing blocking I/O thread_priority application...\n";

    // 能力探测独立于被测执行器，两种环境都有可判定的断言：有权限时
    // applied 必须为 true 且 worker 线程确实是 SCHED_FIFO 80；无权限
    //（EPERM）时启动不得失败，applied 必须为 false 且 worker 保持继承的调度。
    const bool granted = can_request_priority_80();
    std::cout << "  priority 80 grantable in this environment: "
              << std::boolalpha << granted << std::noboolalpha << '\n';
#if defined(__linux__)
    const int inherited_policy = sched_getscheduler(0);
#endif

    auto config = valid_config();
    config.thread_priority = 80;
    auto state = std::make_shared<WorkerState>();
    auto worker = std::make_unique<SchedulingProbeWorker>(state);
    [[maybe_unused]] auto* probe = worker.get();
    BlockingIoExecutor executor("fifo_io", config, std::move(worker));

    TEST_ASSERT(executor.start(), "a priority request must never make start fail");
    state->entered.wait();
    const auto status = executor.get_status();
    TEST_ASSERT(status.priority_applied == granted,
                "priority_applied must report whether priority 80 was actually granted");
#if defined(__linux__)
    if (granted) {
        TEST_ASSERT(probe->policy_readback.load() == SCHED_FIFO,
                    "granted worker must run under SCHED_FIFO");
        TEST_ASSERT(probe->priority_readback.load() == 80,
                    "granted worker must read back the requested priority");
    } else {
        TEST_ASSERT(probe->policy_readback.load() == inherited_policy,
                    "denied worker must keep the inherited scheduling policy");
    }
#endif
    executor.stop();

    // 上一轮结果不得带入下一轮：这次让线程创建失败，applied 必须已随
    // start() 清零，而不是沿用上一轮的成功。
    executor.thread_factory_ = [](std::function<void(StopToken)>) -> kairo::detail::JThread {
        throw std::system_error(
            std::make_error_code(std::errc::resource_unavailable_try_again),
            "test thread creation failure");
    };
    TEST_ASSERT(!executor.start(), "second start should fail when thread creation throws");
    TEST_ASSERT(!executor.get_status().priority_applied,
                "a failed start must not report the previous run's priority result");
    return true;
}

bool test_thread_priority_stale_flag_is_reset_on_restart() {
    std::cout << "Testing blocking I/O priority flag reset on restart...\n";

    auto state = std::make_shared<WorkerState>();
    BlockingIoExecutor executor(
        "restart_io", valid_config(), std::make_unique<BlockingWorker>(state));
    // 无权限环境里真实启动永远不会置位，这里直接植入上一轮的 applied=true：
    // 默认配置的新一轮启动必须先清零，不能把旧结果报给本轮。
    executor.priority_applied_.store(true);

    TEST_ASSERT(executor.start(), "worker with default priority should start");
    state->entered.wait();
    TEST_ASSERT(!executor.get_status().priority_applied,
                "start() must reset a stale priority_applied before the new run");
    executor.stop();
    return true;
}

} // namespace

int main() {
    bool ok = true;
    ok &= test_facade_lifecycle_and_wakeup();
    ok &= test_registration_validation_and_worker_failure();
    ok &= test_cross_executor_name_conflicts();
    ok &= test_concurrent_stop_is_serialized();
    ok &= test_start_failure_and_timeout_rollback();
    ok &= test_worker_self_stop_defers_join();
    ok &= test_unrequested_worker_return_is_observable();
    ok &= test_shutdown_false_joins_io_worker();
    ok &= test_instance_destructor_joins_io_worker();
    ok &= test_mixed_executor_shutdown();
    ok &= test_thread_priority_default_keeps_inherited_scheduling();
    ok &= test_thread_priority_range_is_validated();
    ok &= test_thread_priority_application_matches_capability();
    ok &= test_thread_priority_stale_flag_is_reset_on_restart();
    std::cout << (ok ? "All blocking I/O tests PASSED\n" : "Blocking I/O tests FAILED\n");
    return ok ? 0 : 1;
}
