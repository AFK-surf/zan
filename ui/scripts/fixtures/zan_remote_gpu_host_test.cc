// Compiled by remote_resize_test.py against the production RemoteHost methods.
void TestPeekReplacementBeforeCommit() {
  RemoteHost h;
  auto& s = h.surfaces_[1];
  s.visible = true;
  s.watch = std::make_unique<RailPresentation>();
  s.Resize({40, 132});
  h.Rebind(s, 1, true);

  const Lease key{1, 1, 1, 1, 0};
  auto& slot = s.slots[0];
  slot.image = std::make_shared<Texture>();
  slot.ticket = s.watch->ticket();
  assert(s.flow.Push(key, true, 1));
  h.SubmitNext(s);
  h.Resolve({key, Action::kDraw}, true, false, {13});
  assert(s.watch->begins == 1 && s.layer.pending == 13);

  h.Watch(1, base::RepeatingClosure{[] {}});
  assert(s.dirty && s.watch && s.watch->ticket() != slot.ticket);
  int resource = 0;
  assert(!s.layer.PrepareTransferableResource(resource));
  assert(!resource && h.sent.back() == Action::kRelease && !h.api.retired);

  h.Rebind(s, 1, true);
  h.Resolve({key, Action::kUnbind}, true, false, {});
  h.Rebind(s, 1, true);
  const Lease fresh{1, 2, 1, 1, 0};
  slot.image = std::make_shared<Texture>();
  slot.ticket = s.watch->ticket();
  assert(s.flow.Push(fresh, true, 1));
  h.SubmitNext(s);
  h.Resolve({fresh, Action::kDraw}, true, false, {14});
  assert(s.layer.PrepareTransferableResource(resource) && resource == 14);
  assert(!s.layer.PrepareTransferableResource(resource));

  // Once presented, resetting the rail issues a new ticket. Drop any
  // unsampled update that still belongs to the previous presentation.
  s.watch->requested = 0;
  const Lease update{1, 2, 2, 1, 1};
  s.slots[1].image = std::make_shared<Texture>();
  assert(s.flow.Push(update, true, 1));
  h.SubmitNext(s);
  h.Resolve({update, Action::kDraw}, true, false, {15});
  assert(s.layer.pending == 15);
  s.Resize({40, 140});
  h.Rebind(s, 1, true);
  assert(s.dirty && s.watch->ticket() == 11);
  assert(!s.layer.PrepareTransferableResource(resource));
}
