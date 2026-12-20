// trace.hpp - lightweight I/O and execution tracing hooks (M1/M2).
//
// The bus and CPUs do not call these hooks yet; M0 only defines the interface
// so the debug options (`[debug].trace_io`) have a stable target. The concrete
// wiring happens when the SH-2 interpreter lands (TODO(M1)).
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "runtime/types.hpp"

namespace wach {

struct TraceEvent {
    u32 frame = 0;
    CpuRole cpu = CpuRole::Master;
    bool is_write = false;
    u32 address = 0;
    u32 value = 0;
    u8 size = 0;  // 1, 2 or 4 bytes
};

// Sink interface for memory-access traces.
class TraceSink {
public:
    virtual ~TraceSink() = default;
    virtual void on_memory_access(const TraceEvent& event) = 0;
};

// Discards every event (default when `[debug].trace_io = false`).
class NullTraceSink final : public TraceSink {
public:
    void on_memory_access(const TraceEvent&) override {}
};

// Records events in memory up to a fixed capacity; used by tests and short
// diagnostic captures. Ordering is deterministic (append order).
class MemoryTraceSink final : public TraceSink {
public:
    explicit MemoryTraceSink(std::size_t capacity = 4096) : capacity_(capacity) {}

    void on_memory_access(const TraceEvent& event) override {
        if (events_.size() < capacity_) {
            events_.push_back(event);
        } else {
            ++dropped_;
        }
    }

    const std::vector<TraceEvent>& events() const { return events_; }
    std::size_t dropped() const { return dropped_; }
    void clear() {
        events_.clear();
        dropped_ = 0;
    }

private:
    std::size_t capacity_;
    std::vector<TraceEvent> events_;
    std::size_t dropped_ = 0;
};

}  // namespace wach
