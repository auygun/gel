// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/upper_panel/reset_reachability.h"

#include <functional>
#include <string_view>
#include <utility>

#include "third_party/kaliber/base/timer.h"

namespace {

// Time budget for an Update().
constexpr double kBudgetSeconds = 0.008;

// Hashes are kept as their 64-bit hash, which doesn't allocate a string for
// each commit in huge histories. A collision, at odds of 1 in 2^64, would only
// misjudge whether a commit is reachable.
uint64_t Key(const std::string& hash) {
  return static_cast<uint64_t>(std::hash<std::string_view>()(hash));
}

}  // namespace

void ResetReachability::SetTarget(std::string commit) {
  target_ = std::move(commit);
  target_found_ = false;
  reachable_.clear();
  wanted_.clear();
  rescanned_size_ = 0;
  rescanning_ = false;
  rescan_pos_ = 0;
  rescan_found_ = false;
}

void ResetReachability::Clear() {
  SetTarget({});
  // clear() keeps the containers' memory for the next target to reuse. Swap
  // in empty ones instead, so none is held until then.
  std::string().swap(target_);
  std::vector<bool>().swap(reachable_);
  std::unordered_set<uint64_t>().swap(wanted_);
}

void ResetReachability::Restart() {
  if (!target_.empty())
    SetTarget(std::move(target_));
}

bool ResetReachability::Update(std::span<const GitLog::CommitInfo> commits,
                               bool complete) {
  if (target_.empty())
    return false;
  // Every ancestor of a commit is listed after it, but where commit dates are
  // skewed: walking the list once from the target, a commit is reachable if a
  // reachable commit scanned before it asked for it as a parent.
  auto mark_reachable = [&](size_t i) {
    reachable_[i] = true;
    for (const auto& parent : commits[i].parents)
      wanted_.insert(Key(parent));
  };
  base::ElapsedTimer timer;
  size_t checked = 0;
  // Checks the time budget every 1024 commits to amortize the clock call.
  auto out_of_time = [&] {
    return (++checked & 1023u) == 0 && timer.Elapsed() >= kBudgetSeconds;
  };
  while (reachable_.size() < commits.size()) {
    size_t i = reachable_.size();
    bool reachable;
    if (!target_found_)
      reachable = target_found_ = commits[i].commit == target_;
    else
      reachable = !wanted_.empty() && wanted_.erase(Key(commits[i].commit)) > 0;
    reachable_.push_back(false);
    if (reachable)
      mark_reachable(i);
    if (out_of_time())
      break;
  }
  if (reachable_.size() < commits.size())
    return true;

  // Once the list is complete, the parents still wanted are either not listed
  // (e.g. past --max-count) or, with skewed dates, were listed before a child
  // and scanned as unreachable. Rescan for the latter, and their ancestors,
  // in rounds until a round finds none. Only once per list size, as the
  // former stay wanted.
  if (!complete || wanted_.empty()) {
    rescanning_ = false;
    return false;
  }
  if (rescanned_size_ != commits.size()) {
    rescanned_size_ = commits.size();
    rescanning_ = true;
    rescan_pos_ = 0;
    rescan_found_ = false;
  }
  while (rescanning_) {
    size_t i = rescan_pos_++;
    if (!reachable_[i] && wanted_.erase(Key(commits[i].commit)) > 0) {
      mark_reachable(i);
      rescan_found_ = true;
    }
    if (wanted_.empty()) {
      rescanning_ = false;
    } else if (rescan_pos_ == commits.size()) {
      // A round that found a parent may have asked for more listed before.
      rescanning_ = rescan_found_;
      rescan_pos_ = 0;
      rescan_found_ = false;
    }
    if (out_of_time())
      break;
  }
  return rescanning_;
}
