#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace lle {

// Read-only memory-mapped file. Used for raw ITCH files and pcaps so replay
// never copies payload bytes.
class MappedFile {
 public:
  MappedFile() = default;
  explicit MappedFile(const std::string& path, bool sequential = true);
  ~MappedFile();

  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;
  MappedFile(MappedFile&& o) noexcept;
  MappedFile& operator=(MappedFile&& o) noexcept;

  const uint8_t* data() const noexcept { return data_; }
  std::size_t size() const noexcept { return size_; }
  bool valid() const noexcept { return data_ != nullptr || size_ == 0; }

  // Touches every page so later passes are not dominated by page faults.
  void prefault() const;

 private:
  void close() noexcept;
  const uint8_t* data_{nullptr};
  std::size_t size_{0};
};

}  // namespace lle
