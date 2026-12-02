#pragma once
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>
inline constexpr int O_RDWR = 1;
inline constexpr int O_CREAT = 2;
inline std::string shortWritePath;
inline size_t shortWriteSize = 0;
inline std::string noWritePrefix;
inline std::string noOpenPath;
inline std::string noReadPath;
inline size_t noReadOffset = 0;
class HalFile {
 public:
  HalFile() = default;
  HalFile(std::string name, std::vector<uint8_t>& bytes) : name(std::move(name)), bytes(&bytes) {}
  operator bool() const { return bytes; }
  bool seek(size_t offset) {
    if (!bytes || offset > size()) return false;
    pos = offset;
    return true;
  }
  size_t size() const { return bytes ? bytes->size() : 0; }
  int read(void* out, size_t len) {
    if (!bytes || pos + len > size() || (name == noReadPath && pos == noReadOffset)) return -1;
    memcpy(out, bytes->data() + pos, len);
    pos += len;
    return static_cast<int>(len);
  }
  size_t write(const void* buffer, size_t count) {
    if (!bytes || (!noWritePrefix.empty() && name.starts_with(noWritePrefix))) return 0;
    if (name == shortWritePath) count = std::min(count, shortWriteSize);
    if (pos + count > size()) bytes->resize(pos + count);
    memcpy(bytes->data() + pos, buffer, count);
    pos += count;
    return count;
  }
  bool close() {
    bytes = nullptr;
    return true;
  }
  bool isDirectory() const { return false; }

 private:
  std::string name;
  std::vector<uint8_t>* bytes = nullptr;
  size_t pos = 0;
};
inline class StorageMock {
 public:
  std::map<std::string, std::vector<uint8_t>> files;
  HalFile open(const char* path, int mode = 0) {
    if (path == noOpenPath) return {};
    if (!exists(path) && !(mode & O_CREAT)) return {};
    return HalFile(path, files[path]);
  }
  bool exists(const char* path) { return files.count(path); }
  bool remove(const char* path) { return files.erase(path) != 0; }
  bool rename(const char* from, const char* to) {
    if (!exists(from) || exists(to)) return false;
    auto file = files.extract(from);
    file.key() = to;
    files.insert(std::move(file));
    return true;
  }
  bool ensureDirectoryExists(const char*) { return true; }
  void writeText(const char* path, const std::string& text) { files[path] = {text.begin(), text.end()}; }
} Storage;
