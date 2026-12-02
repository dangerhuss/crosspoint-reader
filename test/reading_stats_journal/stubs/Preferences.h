#pragma once
#include <cstddef>
class Preferences {
 public:
  bool begin(const char*, bool) { return true; }
  bool getBool(const char*, bool) { return enabled; }
  size_t putBool(const char*, bool value) {
    enabled = value;
    return 1;
  }

 private:
  static inline bool enabled = false;
};
