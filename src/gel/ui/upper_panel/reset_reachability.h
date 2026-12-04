// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_UPPER_PANEL_RESET_REACHABILITY_H
#define GEL_UI_UPPER_PANEL_RESET_REACHABILITY_H

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

#include "gel/commands/git_log.h"

// After HEAD is reset to a listed commit without reloading the history, finds
// the listed commits the commit doesn't reach, which a reload would drop. They
// aren't simply the ones listed above it: a branch merged after it may have
// commits listed below it. They are found by walking the listed commits'
// parents from the commit, keeping a bit per commit and the hashes of the
// parents not reached yet. The walk is spread over Update() calls, each
// within a time budget, so a huge list doesn't stall a frame.
class ResetReachability {
 public:
  // Starts finding the commits |commit| doesn't reach, from the top of the
  // list. Keeps the memory used for the last target, as a new one reuses it.
  void SetTarget(std::string commit);

  // Forgets the target and frees all the memory used. Must be called before
  // the list is reloaded, as what is kept is indexed by position in it.
  void Clear();

  // Starts over on a list that was cleared, keeping the target. Does nothing
  // without a target.
  void Restart();

  // Scans the commits in |commits| not scanned yet, within a time budget.
  // |complete| is whether the list has loaded completely, after which commits
  // listed before a child, as with skewed commit dates, are picked up by
  // another pass. Returns true if commits already listed are left to scan, so
  // it should be called again even if the list doesn't change.
  bool Update(std::span<const GitLog::CommitInfo> commits, bool complete);

  // Whether the commit at index |ci| is listed but not reached from the
  // target. False for a commit not scanned yet.
  bool IsUnreachable(int ci) const {
    return target_found_ && static_cast<size_t>(ci) < reachable_.size() &&
           !reachable_[ci];
  }

 private:
  // Empty when there is no target.
  std::string target_;
  // Whether |target_| was found in the list, from which on the commits are
  // scanned.
  bool target_found_ = false;
  // For each commit scanned, by index: whether |target_| reaches it.
  std::vector<bool> reachable_;
  // Hashes of the parents of the reachable commits, not scanned yet.
  std::unordered_set<uint64_t> wanted_;
  // The list size the last pass for parents listed before a child was started
  // for.
  size_t rescanned_size_ = 0;
  // Whether that pass is in progress, the index it continues from, and
  // whether its current round found a parent, which starts another round.
  bool rescanning_ = false;
  size_t rescan_pos_ = 0;
  bool rescan_found_ = false;
};

#endif  // GEL_UI_UPPER_PANEL_RESET_REACHABILITY_H
