#pragma once

#include <string>

namespace lle {

// Pins the calling thread to a single CPU. Returns false where the OS does not
// support hard affinity (macOS on Apple Silicon); in that case a high QoS
// class is requested instead so the scheduler prefers performance cores.
bool pin_current_thread(int cpu);

// Requests SCHED_FIFO at the given priority (Linux, needs CAP_SYS_NICE).
bool set_realtime_priority(int priority = 80);

// Sets the thread name shown in top/perf/Instruments.
void set_thread_name(const std::string& name);

int num_cpus();

// Human-readable summary of what pinning is possible on this platform.
std::string affinity_support();

}  // namespace lle
