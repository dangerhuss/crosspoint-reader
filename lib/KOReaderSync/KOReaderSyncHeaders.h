#pragma once

#include <ReaderEgress.h>

#include <string_view>

namespace koReaderSyncHeaders {

inline constexpr char MAC[] = "X-Crusty-Sync-Mac";
inline constexpr char BOARD[] = "X-Crusty-Sync-Board";
inline constexpr char FIRMWARE[] = "X-Crusty-Sync-Firmware";

constexpr bool canSendCustomHeader(std::string_view name, std::string_view value) {
  return readerEgress::isAllowedHeader(name, value) && !readerEgress::equalsIgnoreCase(name, MAC) &&
         !readerEgress::equalsIgnoreCase(name, BOARD) && !readerEgress::equalsIgnoreCase(name, FIRMWARE);
}

}  // namespace koReaderSyncHeaders
