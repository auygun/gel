// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_COMMANDS_GIT_LOCAL_STATUS_H
#define GEL_COMMANDS_GIT_LOCAL_STATUS_H

#include <mutex>
#include <string>
#include <vector>

#include "gel/commands/git.h"

// Checks for local changes (unstaged or staged) in the background.
// Runs "git status --porcelain" and parses the two-character status prefix.
class GitLocalStatus final : public Git {
 public:
  explicit GitLocalStatus(std::function<void(bool)> busy_callback);
  ~GitLocalStatus() final;

  GitLocalStatus(GitLocalStatus const&) = delete;
  GitLocalStatus& operator=(GitLocalStatus const&) = delete;

  // Sets a path filter (e.g. {"src/foo.cc"}) appended to every command.
  void SetPathFilter(std::vector<std::string> args);
  void ClearPathFilter() { path_filter_.clear(); }
  bool HasPathFilter() const { return !path_filter_.empty(); }

  // Start a local changes check.
  bool Run();

  // Main thread: returns true if a check completed since the last call.
  // Swaps results from the worker thread into the main-thread accessors below.
  bool Update();

  bool has_unstaged() const { return has_tracked_unstaged_ || has_untracked_; }
  // Unstaged changes split into those to tracked files, unmerged ones
  // included, and untracked files.
  bool has_tracked_unstaged() const { return has_tracked_unstaged_; }
  bool has_untracked() const { return has_untracked_; }
  bool has_staged() const { return has_staged_; }

 private:
  std::vector<std::string> path_filter_;

  // Main-thread state, updated by Update().
  bool has_tracked_unstaged_ = false;
  bool has_untracked_ = false;
  bool has_staged_ = false;

  // Worker-thread state of the running check.
  bool run_has_tracked_unstaged_ = false;
  bool run_has_untracked_ = false;
  bool run_has_staged_ = false;
  // Set once the result has been handed over, before the check ended if all
  // kinds of changes were found, as the rest of the output can't change it.
  bool run_result_handed_over_ = false;

  // The result of the last completed check, handed over from the worker
  // thread, protected by result_lock_.
  std::mutex result_lock_;
  bool has_result_ = false;
  bool result_has_tracked_unstaged_ = false;
  bool result_has_untracked_ = false;
  bool result_has_staged_ = false;

  // Hands the running check's result over to the main thread.
  void HandOverResult();

  void OnStarted() final;
  void OnOutput(std::string line) final;
  void OnError(std::string) final {}
  void OnFinished(Exec::Status status, int result) final;
  void OnKilled() final {}
};

#endif  // GEL_COMMANDS_GIT_LOCAL_STATUS_H
