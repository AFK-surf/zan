// Compiled by remote_resize_test.py against the production RemoteHost methods.
void TestPeekReplacementBeforeCommit() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.visible = true;
  s.watch = std::make_unique<RailPresentation>();
  s.Resize({40, 132});
  h.Rebind(s, 1, true);

  const Lease key{1, 1, 1, 1, 0};
  const auto ticket = s.watch->ticket();
  assert(s.flow.Push(key, true, 1, 0, ticket));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {13});
  assert(s.watch->begins == 1 && s.layer.pending == 13);

  h.Watch(1, base::RepeatingClosure{[] {}});
  assert(s.dirty && s.watch && s.watch->ticket() != ticket);
  int resource = 0;
  assert(!s.layer.PrepareTransferableResource(resource));
  assert(!resource && h.sent.back().action == Action::kRelease && !h.api.retired);

  h.Rebind(s, 1, true);
  h.Resolve(h.sent.back(), true, false, {});
  h.Rebind(s, 1, true);
  const Lease fresh{1, 2, 1, 1, 0};
  assert(s.flow.Push(fresh, true, 1, 0, s.watch->ticket()));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {14});
  assert(s.layer.PrepareTransferableResource(resource) && resource == 14);
  assert(!s.layer.PrepareTransferableResource(resource));

  // Once presented, resetting the rail issues a new ticket. Drop any
  // unsampled update that still belongs to the previous presentation.
  s.watch->requested = 0;
  const Lease update{1, 2, 2, 1, 1};
  assert(s.flow.Push(update, true, 1, 0, 0));
  h.SubmitNext(s);
  h.Resolve(h.sent.back(), true, false, {15});
  assert(s.layer.pending == 15);
  s.Resize({40, 140});
  h.Rebind(s, 1, true);
  assert(s.dirty && s.watch->ticket() == 11);
  assert(!s.layer.PrepareTransferableResource(resource));
}

void TestScanoutPressure() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.visible = true;
  s.Resize({240, 840});
  h.Rebind(s, 1, true);
  auto queue = [&](unsigned i) {
    assert(s.flow.Push({1, 1, i, 1, (i - 1) % 3}, i == 1, i, 0, 0));
    h.SubmitNext(s);
  };
  auto deliver = [&](int i) {
    auto draw = h.sent.back();
    assert(draw.action == Action::kDraw && int(draw.key.serial) == i);
    h.Resolve(draw, true, false, {i});
    int resource = 0;
    assert(s.layer.PrepareTransferableResource(resource) && resource == i);
    assert(h.api.retired == i && !s.NeedsBind());
  };
  for (unsigned i = 1; i <= 6; ++i) {
    queue(i);
    deliver(i);
  }
  for (unsigned i = 7; i <= 9; ++i)
    queue(i);
  assert(h.sent.size() == 6 && s.flow.ready() && !s.NeedsBind());

  // Return frame 4 before frame 1. Both and pending frame 7 use slot 0.
  s.layer.returns[3]({40}, false);
  const auto release = h.sent.back();
  assert(release.action == Action::kRelease && !release.retire_on_release);
  assert(s.flow.ready() && h.api.retired == 6);
  h.Resolve(release, true, false, {41});
  const auto resumed = h.sent.back();
  assert(resumed.buffer_id == release.buffer_id && s.flow.busy());
  assert(s.pool.FindInUse(resumed.buffer_id, resumed.key)->token.value == 41);
  h.Resolve(release, true, false, {99});
  assert(s.pool.FindInUse(resumed.buffer_id, resumed.key)->token.value == 41);
  deliver(7);
  for (unsigned i = 8; i <= 20; ++i) {
    if (i >= 10)
      queue(i);
    // Release oldest first, skipping the fourth frame returned above.
    const unsigned index = i < 11 ? i - 8 : i - 7;
    s.layer.returns[index]({50}, false);
    assert(h.sent.back().action == Action::kRelease);
    h.Resolve(h.sent.back(), true, false, {51});
    deliver(i);
  }
  assert(!s.flow.ready() && !s.flow.busy() && h.api.retired == 20);

  // A discarded draw never went through Viz and still owns its lease.
  queue(21);
  s.layer.returns[14]({60}, false);
  h.Resolve(h.sent.back(), true, false, {61});
  assert(h.sent.back().action == Action::kDraw);
  h.Resolve(h.sent.back(), true, false, {});
  assert(h.sent.back().action == Action::kRelease);
  assert(h.sent.back().retire_on_release && h.api.retired == 20);
  h.Resolve(h.sent.back(), true, false, {62});
  assert(h.api.retired == 21 && s.dirty);
}
