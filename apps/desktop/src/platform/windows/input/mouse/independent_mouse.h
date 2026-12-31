// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <optional>

namespace crossdesk {

// A desktop view or an application window may span multiple monitors.
// Keep the original physical hit anchored within both the output and HWND.
template <typename Rect>
bool ContainsDisplayHit(const Rect& display, const Rect& window, long x, long y) {
  return display.left <= x && x < display.right &&
         display.top <= y && y < display.bottom &&
         window.left <= x && x < window.right &&
         window.top <= y && y < window.bottom;
}

enum class MouseMessage { move, down, up, vertical, horizontal, leave };

// One display-local pointer. A held button pins all drag and release messages
// to the initial target. This state never contributes to system button state.
template <typename Target, typename Point>
class IndependentMouse {
 public:
  const std::optional<Target>& clicked() const { return clicked_; }
  const std::optional<Target>& keyboard_target() const {
    return clicked_ || !hover_delivered_ ? clicked_ : hover_;
  }
  const std::optional<Point>& position() const { return position_; }
  unsigned pressed() const { return pressed_; }

  template <typename Route>
  bool Dispatch(Route& route, MouseMessage message, Point point,
                unsigned button = 0, int delta = 0) {
    const bool down = message == MouseMessage::down;
    const bool up = message == MouseMessage::up;
    if ((down || up) && button >= 3) return false;
    const unsigned bit = (down || up) ? 1u << button : 0;
    if ((up && !(pressed_ & bit)) || (down && (pressed_ & bit))) return true;
    if (pressed_ && !route.Current(*hover_)) {
      // Never redirect a stale gesture to whichever window is now underneath.
      Reset();
      return false;
    }
    // A full window queue may reject an up. Retry that exact release before
    // accepting further motion, which must not extend a completed drag.
    if (!up && pending_up_) {
      const unsigned pending = pending_up_;
      if (Release(route, pending) != pending) return false;
    }
    if (!pressed_) {
      auto hit = route.Hit(point);
      // A window can briefly disappear from WindowFromPhysicalPoint while a
      // popup is being created or the target thread is processing the prior
      // move.  Retry activation events once against the same display point.
      // This never falls back to the physical pointer and never reuses a stale
      // target.  If the second probe also misses, the event remains explicitly
      // unavailable and the caller can retry from the browser stream.
      if (!hit && (down || message == MouseMessage::vertical ||
                   message == MouseMessage::horizontal))
        hit = route.Hit(point);
      if (hover_ && (!hit || !(*hit == *hover_))) Leave(route);
      hover_ = hit;
      hover_delivered_ = false;
      if (down) clicked_.reset();
    }
    if (!hover_) {
      position_ = point;
      return message == MouseMessage::move;
    }
    const unsigned next = down ? pressed_ | bit : up ? pressed_ & ~bit : pressed_;
    if (!route.Post(*hover_, message, point, next, button, delta)) {
      if (up) pending_up_ |= bit;
      return false;
    }
    if (up) pending_up_ &= ~bit;
    position_ = point;
    pressed_ = next;
    if (down) clicked_ = hover_;
    if (message == MouseMessage::move && !pressed_) hover_delivered_ = true;
    return true;
  }

  template <typename Route>
  unsigned Release(Route& route, unsigned mask) {
    if (hover_ && !route.Current(*hover_)) Reset();
    for (unsigned i = 0; i < 3; ++i) {
      if (pressed_ & mask & (1u << i))
        Dispatch(route, MouseMessage::up, *position_, i);
    }
    if (!pressed_) {
      Leave(route);
      Reset();
    }
    return mask & ~pressed_;
  }

 private:
  template <typename Route>
  void Leave(Route& route) {
    if (hover_ && position_ && route.Current(*hover_))
      route.Post(*hover_, MouseMessage::leave, *position_, 0, 0, 0);
    hover_.reset();
    hover_delivered_ = false;
  }
  void Reset() {
    hover_.reset();
    clicked_.reset();
    position_.reset();
    hover_delivered_ = false;
    pressed_ = 0;
    pending_up_ = 0;
  }
  std::optional<Target> hover_, clicked_;
  std::optional<Point> position_;
  unsigned pressed_ = 0;
  bool hover_delivered_ = false;
  unsigned pending_up_ = 0;
};

}  // namespace crossdesk
