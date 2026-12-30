// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <mutex>
#include <optional>
#include <set>

namespace crossdesk::mao {

struct CursorBounds {
  long left, top, right, bottom;

  bool operator==(const CursorBounds& other) const {
    return left == other.left && top == other.top &&
           right == other.right && bottom == other.bottom;
  }
  bool Contains(long x, long y) const {
    return x >= left && x < right && y >= top && y < bottom;
  }
  bool Overlaps(const CursorBounds& other) const {
    return left < other.right && top < other.bottom &&
           right > other.left && bottom > other.top;
  }
};

// Allow travel across physical screens when their common rectangle contains
// no VDD. For an interleaved layout, stay on the current physical screen.
// Never choose a rectangle that would force the cursor to a new position.
template <typename Displays>
std::optional<CursorBounds> PhysicalCursorBounds(const Displays& displays, long x, long y) {
  std::optional<CursorBounds> current, physical;
  for (const auto& d : displays) {
    if (d.kind != "physical" || d.width <= 0 || d.height <= 0) continue;
    const CursorBounds bounds{d.left, d.top, d.left + d.width, d.top + d.height};
    if (bounds.Contains(x, y)) current = bounds;
    if (!physical) physical = bounds;
    physical->left = std::min(physical->left, bounds.left);
    physical->top = std::min(physical->top, bounds.top);
    physical->right = std::max(physical->right, bounds.right);
    physical->bottom = std::max(physical->bottom, bounds.bottom);
  }
  if (!current) return std::nullopt;
  bool has_virtual = false;
  for (const auto& d : displays) {
    if (d.kind != "virtual" || d.width <= 0 || d.height <= 0) continue;
    has_virtual = true;
    const CursorBounds bounds{d.left, d.top, d.left + d.width, d.top + d.height};
    if (physical->Overlaps(bounds)) return current;
  }
  return has_virtual ? physical : std::nullopt;
}

// ClipCursor is desktop-wide. The inventory owner and its child surfaces
// must share one saved boundary and only the last user may restore it.
class PhysicalCursorIsolation {
 public:
  template <typename Cursor>
  bool Update(const void* owner, std::optional<CursorBounds> target, Cursor& cursor) {
    std::lock_guard lock(mutex_);
    if (target) {
      owners_.insert(owner);
    } else {
      owners_.erase(owner);
      if (!owners_.empty() || !applied_) return true;
    }
    const auto current = cursor.Read();
    if (!current) return false;
    if (applied_ && !(*current == *applied_)) {
      // A topology change or another application replaced our clip.
      applied_.reset();
    }
    if (!target) {
      if (applied_ && !cursor.Write(std::nullopt)) return false;
      applied_.reset();
      return true;
    }
    if (*current == *target) return true;
    const auto desktop = cursor.Desktop();
    // Never override a game or another application's private clip.
    if (!applied_ && !(*current == desktop)) return true;
    if (!cursor.Write(target)) return false;
    applied_ = target;
    return true;
  }

 private:
  std::mutex mutex_;
  std::set<const void*> owners_;
  std::optional<CursorBounds> applied_;
};

}  // namespace crossdesk::mao
