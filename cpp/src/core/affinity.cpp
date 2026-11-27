#include "lle/core/affinity.hpp"

#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <thread>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <pthread/qos.h>
#endif

namespace lle {

bool pin_current_thread(int cpu) {
  if (cpu < 0) return false;
#if defined(__linux__)
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#elif defined(__APPLE__)
  // Affinity tags are only a hint and are rejected on Apple Silicon. Ask for
  // the highest QoS so the thread lands on a performance core.
  thread_affinity_policy_data_t policy{cpu + 1};
  const kern_return_t kr =
      thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_AFFINITY_POLICY,
                        reinterpret_cast<thread_policy_t>(&policy), THREAD_AFFINITY_POLICY_COUNT);
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  return kr == KERN_SUCCESS;
#else
  return false;
#endif
}

bool set_realtime_priority(int priority) {
#if defined(__linux__)
  sched_param sp{};
  sp.sched_priority = priority;
  return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0;
#else
  (void)priority;
  return false;
#endif
}

void set_thread_name(const std::string& name) {
#if defined(__linux__)
  pthread_setname_np(pthread_self(), name.substr(0, 15).c_str());
#elif defined(__APPLE__)
  pthread_setname_np(name.c_str());
#endif
}

int num_cpus() { return static_cast<int>(std::thread::hardware_concurrency()); }

std::string affinity_support() {
#if defined(__linux__)
  return "linux: pthread_setaffinity_np";
#elif defined(__APPLE__)
  return "macos: no hard affinity; QOS_CLASS_USER_INTERACTIVE hint";
#else
  return "unsupported";
#endif
}

}  // namespace lle
