#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_RAIL_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_RAIL_POLICY_H_

#include <cstdint>

namespace zan {

// What Peek's header buttons are: Invar's transparent stand-ins once its
// surface told it drew them (its first frame's receipt) and while it still
// draws, else stock buttons: attached, they stay stock till that receipt. A
// surface lost while shown (its popup gone, its view gone or moved) is not
// attached again till Peek hides: stock buttons meanwhile, never a
// transparent one over nothing. `look` counts every
// change of what the buttons look like (Invar <-> stock), and every time Peek
// hides (shown again, nothing begun before counts).
class PeekRailMode {
 public:
  bool ShouldAttach() const { return !attached_ && !lost_; }
  // Attached: its lease begun, the buttons still stock.
  void OnAttached() { attached_ = true; }
  // Its first frame's receipt (valid for this lease): the caller syncs next.
  void OnDrawn() { drawn_ = true; }
  void SetRemotePresented(bool presented) { drawn_ = presented; }

  // On every sync, given whether the surface draws now: whether the buttons
  // are transparent. True in `lost` the once it is found no longer drawing:
  // then the caller stops watching it and ends its lease.
  bool Sync(bool drawing, bool* lost = nullptr, bool at_rest = true) {
    const bool now_lost = attached_ && !lost_ && !drawing;
    lost_ = lost_ || now_lost;
    if (lost) {
      *lost = now_lost;
    }
    const bool transparent = at_rest && attached_ && drawn_ && !lost_;
    if (transparent != transparent_) {
      transparent_ = transparent;
      ++look_;
    }
    return transparent_;
  }
  // Whether the buttons show now: stock, or Invar's and its surface draws.
  bool Shows(bool drawing) const { return !transparent_ || drawing; }

  // The lost surface let go.
  void OnDropped() {
    attached_ = false;
    drawn_ = false;
  }
  // Peek hidden: the surface goes with it, attached anew when shown again.
  void Reset() {
    const uint64_t look = look_ + 1;
    *this = PeekRailMode();
    look_ = look;
  }

  bool lost() const { return lost_; }
  bool transparent() const { return transparent_; }
  uint64_t look() const { return look_; }

 private:
  bool attached_ = false;
  bool drawn_ = false;
  bool lost_ = false;
  bool transparent_ = false;
  uint64_t look_ = 0;
};

// One gesture on one header button: begun by a pointer press, a touch's tap
// down or a click key's press (not its auto-repeat, which the button eats
// before views sees it: each button acts once per press) on a button that
// can be pressed then (laid out, enabled, of the Peek shown now; else nothing
// is begun), noted before the button's state change syncs anything; ended
// by the click of the same kind (a pointer's release, the tap, that key's
// press or release). It acts only
// if the button showed at its start, shows at its end and looked the same all
// along (Peek not hidden meanwhile either). Anything that ends a press without
// a click goes through Cancel(): the button hidden or disabled, its focus
// lost, its capture lost, a click cancelled, a tap cancelled or ended, Peek
// or its page changed. Nothing carries over to the next gesture.
class PeekGesture {
 public:
  enum class Source { kPointer, kTouch, kKey };

  void Begin(Source source,
             int key,
             const PeekRailMode& mode,
             bool drawing,
             bool can_press) {
    armed_ = can_press;
    source_ = source;
    key_ = key;
    seen_ = mode.Shows(drawing);
    look_ = mode.look();
  }
  void Cancel() { armed_ = false; }
  bool armed() const { return armed_; }

  // At a click, after the button synced what it shows: whether it acts.
  // `laid_out_and_enabled`: the button is shown by the layout and enabled.
  bool Acts(Source source,
            int key,
            const PeekRailMode& mode,
            bool drawing,
            bool laid_out_and_enabled) {
    const bool acts = armed_ && source == source_ &&
                      (source != Source::kKey || key == key_) &&
                      laid_out_and_enabled && seen_ && mode.Shows(drawing) &&
                      look_ == mode.look();
    armed_ = false;
    return acts;
  }

 private:
  bool armed_ = false;
  Source source_ = Source::kPointer;
  int key_ = 0;
  bool seen_ = false;
  uint64_t look_ = 0;
};

// A screen reader's default action (kDoDefault), which the button takes
// itself, once, instead of letting views make a press and release of it: it
// names the button, not a place on the screen, so it acts whether Invar
// draws it or not, but only on the Peek shown now, on a button drawn, not
// empty and enabled with all it is in.
inline bool AccessibleDefaultActs(bool current_peek,
                                  bool drawn,
                                  bool non_empty,
                                  bool enabled_within) {
  return current_peek && drawn && non_empty && enabled_within;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_RAIL_POLICY_H_
