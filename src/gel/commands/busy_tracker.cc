// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/commands/busy_tracker.h"

#include <algorithm>

BusyTracker& BusyTracker::Get() {
  static BusyTracker tracker;
  return tracker;
}

void BusyTracker::Set(const void* owner, std::string command) {
  {
    std::scoped_lock lock(lock_);
    auto [it, inserted] = entries_.try_emplace(owner);
    // Nothing changed: skip waking the main loop, so a worker re-asserting its
    // entry on every iteration of its loop doesn't wake it each time.
    if (!inserted && it->second.command == command)
      return;
    // A worker replacing its command keeps its place in the list.
    if (inserted)
      it->second.order = next_order_++;
    it->second.command = std::move(command);
    count_.store(static_cast<int>(entries_.size()), std::memory_order_relaxed);
  }
  if (on_changed_)
    on_changed_();
}

void BusyTracker::Clear(const void* owner) {
  {
    std::scoped_lock lock(lock_);
    if (!entries_.erase(owner))
      return;
    count_.store(static_cast<int>(entries_.size()), std::memory_order_relaxed);
  }
  if (on_changed_)
    on_changed_();
}

std::vector<std::string> BusyTracker::Commands() const {
  std::vector<const Entry*> sorted;
  std::vector<std::string> commands;
  std::scoped_lock lock(lock_);
  sorted.reserve(entries_.size());
  for (const auto& [owner, entry] : entries_)
    sorted.push_back(&entry);
  std::sort(sorted.begin(), sorted.end(),
            [](const Entry* a, const Entry* b) { return a->order < b->order; });
  commands.reserve(sorted.size());
  for (const Entry* entry : sorted)
    commands.push_back(entry->command);
  return commands;
}
