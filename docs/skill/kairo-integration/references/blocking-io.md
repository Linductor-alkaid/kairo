# Blocking I/O Workers

## Use It For

One long-lived, interruptible socket, serial, CAN, or transport wait. Do not run such a loop inside a pool task or realtime callback.

## Minimal Usage

```cpp
kairo::BlockingWorkerSpec spec;
spec.name = "transport";
spec.config.thread_name = "transport";
spec.worker = std::make_unique<MyInterruptibleWorker>();

auto worker = executor.start_worker(std::move(spec));
if (!worker.started()) return 1;
worker.stop();
```

Implement `IBlockingIoWorker::run(std::stop_token)` and `wakeup()`. `wakeup()` must release the current external wait and must not throw.

## Integration Pitfalls

- A stop token alone cannot interrupt an arbitrary third-party `read`, `poll`, or SDK call. Make `wakeup()` close/signal the underlying wait or use a bounded transport timeout.
- `WorkerHandle::started()` reports startup admission, not connection, protocol, or first-message readiness. Use `status()` and application health checks for those states.
- `request_stop()` wakes without joining; `stop()` requests stop, wakes, and joins. Do not retain worker references after Executor shutdown.
- Workers run under ordinary scheduling. Set `spec.config.thread_priority` (`1`–`99`, Linux `SCHED_FIFO`) only for an event-driven worker whose work after each wakeup is bounded computation, pinned to a core isolated from higher-priority real-time threads and kept below the periodic control loops. The request is best-effort, so check `status().priority_applied`.

## Related Guide

`website/en/realtime-and-communication/blocking-io-workers.md`.
