#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_RAIL_LEASE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_RAIL_LEASE_H_

#include <cstdint>
#include <limits>

namespace zan {

// The tokens Peek rails attach with (their surface's lease, which the bridge
// hands Pion): 1 to INT32_MAX, each given once in the process. Once none is
// left, 0: the rail stays stock.
class PeekRailTokens {
 public:
  int32_t Next() {
    if (next_ > std::numeric_limits<int32_t>::max()) {
      return 0;
    }
    return static_cast<int32_t>(next_++);
  }
  // Tests: how far the tokens have gone.
  void SkipTo(int64_t next) { next_ = next; }

 private:
  int64_t next_ = 1;
};

// One rail surface's lease, from its attach to its end (Invar's ownership
// contract: whoever attached a surface owns it, always). The surface is the
// rail's to write to while the lease is live (not ended by the rail, nor by
// Invar's "gone", told before Invar gives the id to anything else) and the
// loader still names, for the id, the view it was attached with. Its view is
// the rail's to touch only where the rail mounted it.
class PeekRailLease {
 public:
  // What ending the lease leaves the rail to do.
  enum class End {
    kNone,      // never begun, or ended already
    kDetach,    // its own and mounted where the rail put it: unmount it and
                // detach the id
    kHostOnly,  // let go of the rail's own host only, no view touched, no id
                // detached: Invar closed it ("gone": the id may be another's
                // now), or it is not where the rail put it (taken, an
                // orphan: not a return, the id stays registered)
  };

  void Begin(int32_t token, uintptr_t view) {
    *this = PeekRailLease();
    token_ = token;
    view_ = view;
    live_ = token > 0 && view != 0;
  }

  int32_t token() const { return live_ ? token_ : 0; }
  bool live() const { return live_; }
  bool drawn() const { return drawn_; }

  // Every write (a push, bounds) on the surface: only while it is the rail's.
  bool Owns(uintptr_t view_of_id) const {
    return live_ && view_of_id == view_;
  }

  // Invar told the surface closed, as `lease`: the rail's own lease ends at
  // once; any other lease's close (an earlier surface's, late) changes
  // nothing.
  bool OnGone(int32_t lease) {
    if (!live_ || lease != token_) {
      return false;
    }
    live_ = false;
    return true;
  }

  // The receipt of its next frame presented was asked as `ticket` (Invar's,
  // unique in the process; 0: none). Asked again, the newer counts.
  void Asked(uint64_t ticket) { ticket_ = live_ && !drawn_ ? ticket : 0; }
  uint64_t ticket() const { return ticket_; }

  // That receipt, checked again on its posted task: the ticket asked last,
  // still live, the id still naming the rail's view, mounted where the rail
  // put it. Once.
  bool OnPresented(uint64_t ticket, uintptr_t view_of_id, bool mounted) {
    if (drawn_ || ticket == 0 || ticket != ticket_ || !Owns(view_of_id) ||
        !mounted) {
      return false;
    }
    drawn_ = true;
    ticket_ = 0;
    return true;
  }

  // The rail ends the lease (Peek hidden, its popup or parent going, the
  // surface lost, the rail destroyed): what is its to do.
  End EndLease(uintptr_t view_of_id, bool mounted) {
    if (token_ == 0) {
      return End::kNone;
    }
    const End end =
        Owns(view_of_id) && mounted ? End::kDetach : End::kHostOnly;
    *this = PeekRailLease();
    return end;
  }

 private:
  int32_t token_ = 0;
  uintptr_t view_ = 0;
  bool live_ = false;
  bool drawn_ = false;
  uint64_t ticket_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_RAIL_LEASE_H_
