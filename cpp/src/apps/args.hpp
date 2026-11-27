#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "lle/core/affinity.hpp"

namespace lle::app {

// Minimal "--key value" / "--flag" command-line parser for the bundled tools.
class Args {
 public:
  Args(int argc, char** argv, std::string usage) : usage_(std::move(usage)) {
    for (int i = 1; i < argc; ++i) {
      std::string a = argv[i];
      if (a == "-h" || a == "--help") {
        std::printf("%s\n", usage_.c_str());
        std::exit(0);
      }
      if (a.rfind("--", 0) != 0) {
        positional_.push_back(a);
        continue;
      }
      a = a.substr(2);
      const auto eq = a.find('=');
      if (eq != std::string::npos) {
        kv_[a.substr(0, eq)] = a.substr(eq + 1);
      } else if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) {
        kv_[a] = argv[++i];
      } else {
        kv_[a] = "1";
      }
    }
  }

  bool has(const std::string& k) const { return kv_.count(k) != 0; }
  std::string str(const std::string& k, const std::string& def = "") const {
    auto it = kv_.find(k);
    return it == kv_.end() ? def : it->second;
  }
  long long num(const std::string& k, long long def) const {
    auto it = kv_.find(k);
    return it == kv_.end() ? def : std::strtoll(it->second.c_str(), nullptr, 10);
  }
  double real(const std::string& k, double def) const {
    auto it = kv_.find(k);
    return it == kv_.end() ? def : std::strtod(it->second.c_str(), nullptr);
  }
  const std::vector<std::string>& positional() const { return positional_; }

  [[noreturn]] void fail(const std::string& msg) const {
    std::fprintf(stderr, "error: %s\n\n%s\n", msg.c_str(), usage_.c_str());
    std::exit(2);
  }

 private:
  std::string usage_;
  std::map<std::string, std::string> kv_;
  std::vector<std::string> positional_;
};

// Pins the calling thread and, if rt_priority > 0, switches it to SCHED_FIFO.
// A busy-polling FIFO thread is subject to RT throttling (kernel.sched_rt_runtime_us,
// default 950ms per 1s), so set that to -1 on the host when using --rt.
inline void pin_thread(int cpu, int rt_priority, const char* name) {
  pin_current_thread(cpu);
  set_thread_name(name);
  if (rt_priority > 0 && !set_realtime_priority(rt_priority))
    std::fprintf(stderr, "warning: SCHED_FIFO %d not granted for %s (needs CAP_SYS_NICE / Linux)\n", rt_priority,
                 name);
}

inline std::string fmt_price(uint32_t p) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%u.%04u", p / 10000, p % 10000);
  return buf;
}

}  // namespace lle::app
