// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/commands/git_local_status.h"

using namespace base;

GitLocalStatus::GitLocalStatus(std::function<void(bool)> busy_callback)
    : Git(std::move(busy_callback)) {
  // Refresh is triggered rapidly, e.g. by holding F5, and only needs to know
  // about changes: let git skip the index refresh, which would need
  // .git/index.lock. Git before 2.15 (2017) ignores the variable.
  set_environment({{"GIT_OPTIONAL_LOCKS", "0"}});
}

GitLocalStatus::~GitLocalStatus() {
  TerminateWorkerThread();
}

void GitLocalStatus::SetPathFilter(std::vector<std::string> args) {
  path_filter_ = std::move(args);
}

bool GitLocalStatus::Run() {
  // Only whether there are changes is needed, not which: an untracked
  // directory is listed as one entry rather than each of its files, and
  // staged renames are not looked for.
  std::vector<std::string> args = {"status", "--porcelain", "-unormal",
                                   "--no-renames"};
  if (!path_filter_.empty()) {
    args.emplace_back("--");
    args.insert(args.end(), path_filter_.begin(), path_filter_.end());
  }
  return RunWithArgs(std::move(args));
}

bool GitLocalStatus::Update() {
  std::scoped_lock lock(result_lock_);
  if (!has_result_)
    return false;
  has_result_ = false;
  has_tracked_unstaged_ = result_has_tracked_unstaged_;
  has_untracked_ = result_has_untracked_;
  has_staged_ = result_has_staged_;
  return true;
}

void GitLocalStatus::OnStarted() {
  run_has_tracked_unstaged_ = false;
  run_has_untracked_ = false;
  run_has_staged_ = false;
  run_result_handed_over_ = false;
}

void GitLocalStatus::OnOutput(std::string line) {
  if (run_result_handed_over_ || line.size() < 4)
    return;

  char x = line[0];
  char y = line[1];

  bool is_conflict =
      x == 'U' || y == 'U' || (x == 'A' && y == 'A') || (x == 'D' && y == 'D');

  if (is_conflict) {
    run_has_tracked_unstaged_ = true;
  } else if (y == '?') {
    run_has_untracked_ = true;
  } else {
    if (x != ' ')
      run_has_staged_ = true;
    if (y != ' ')
      run_has_tracked_unstaged_ = true;
  }

  if (run_has_tracked_unstaged_ && run_has_untracked_ && run_has_staged_)
    HandOverResult();
}

void GitLocalStatus::OnFinished(Exec::Status status, int exit_code) {
  if (!run_result_handed_over_)
    HandOverResult();
}

void GitLocalStatus::HandOverResult() {
  // Handed over complete, so that the main thread never sees the partial
  // result of a check still running.
  run_result_handed_over_ = true;
  std::scoped_lock lock(result_lock_);
  result_has_tracked_unstaged_ = run_has_tracked_unstaged_;
  result_has_untracked_ = run_has_untracked_;
  result_has_staged_ = run_has_staged_;
  has_result_ = true;
}
