#pragma once

// The small pieces around ipc::ControlBlock that both processes use -- bounded text fields, the
// helper's log ring and the header check.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>

#include "ipc/protocol.hpp"

namespace nexus::ipc {

// Copies `text` into a fixed field: cut at a UTF-8 character boundary when it does not fit, and always terminated.
void CopyTextBytes(char* out, size_t capacity, std::string_view text);

template <size_t N>
void CopyText(char (&out)[N], std::string_view text) {
  CopyTextBytes(out, N, text);
}

// The field's text: up to its first NUL, never past the array (a corrupt or unterminated field cannot run on).
template <size_t N>
[[nodiscard]] std::string_view TextOf(const char (&in)[N]) {
  const void* const end = std::memchr(in, 0, N);
  return {in, end == nullptr ? N : static_cast<size_t>(static_cast<const char*>(end) - in)};
}

// The log ring: one producer (the helper), one consumer (the add-on), both interlocked on the two byte counters. A line is
// written whole and read whole; when the ring is full the writer drops the oldest lines to make room. The first byte of a
// line is the record's own (the helper's log level), the rest its message.
// A newline inside `line` becomes a space, so one line is one record; a line longer than half the ring is cut.
void LogWrite(LogRing* ring, std::string_view line);
// Every complete line written since the last call, oldest first, without its newline.
void LogDrain(LogRing* ring, const std::function<void(std::string_view line)>& sink);

// The helper's check of the block the add-on made, before it touches D3D12: the magic, the protocol version, the block's
// size and the build id all match. On a mismatch `why` reads "XY-Nexus-helper64.exe (build X) does not match the Nexus add-on next to
// it (build Y): copy both files from one Nexus build" (X is `build_id`, this side's; Y is the header's).
// Only the header's first fields are read, so a block from another protocol version is safe to check.
[[nodiscard]] bool HeaderMatches(const ControlBlock& block, std::string_view build_id, std::string* why);

}  // namespace nexus::ipc
