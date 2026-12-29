// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/commands/git_local_changes.h"

#include "gel/commands/git_ls_tree.h"

using namespace base;

GitLocalChanges::GitLocalChanges(std::function<void(bool)> busy_callback)
    : Git(std::move(busy_callback)) {
  // Like GitLocalStatus, this runs in the background and only needs the
  // listing, not an index side effect: let git skip the index refresh, which
  // would take .git/index.lock and contend with other operations on the
  // repository. Git before 2.15 (2017) ignores the variable.
  set_environment({{"GIT_OPTIONAL_LOCKS", "0"}});
}

GitLocalChanges::~GitLocalChanges() {
  TerminateWorkerThread();
}

void GitLocalChanges::SetPathFilter(std::vector<std::string> args) {
  path_filter_ = std::move(args);
}

bool GitLocalChanges::Run() {
  std::vector<std::string> args = {"status", "--porcelain", "-uall",
                                   "--no-renames"};
  if (!path_filter_.empty()) {
    args.emplace_back("--");
    args.insert(args.end(), path_filter_.begin(), path_filter_.end());
  }
  return RunWithArgs(std::move(args));
}

bool GitLocalChanges::Update() {
  std::scoped_lock lock(result_lock_);
  if (!has_result_)
    return false;
  has_result_ = false;
  entries_ = std::move(result_entries_);
  return true;
}

void GitLocalChanges::OnStarted() {
  run_entries_.clear();
}

void GitLocalChanges::OnOutput(std::string line) {
  // "XY <path>", the path starting at column 3. RunWithArgs() turns
  // core.quotePath off, and UnquoteGitPath() unwraps the few paths git still
  // quotes (with quotes, backslashes or control characters).
  if (line.size() < 4)
    return;

  run_entries_.push_back(
      LocalChangeEntry{line[0], line[1], UnquoteGitPath(line.substr(3))});
}

void GitLocalChanges::OnFinished(Exec::Status status, int exit_code) {
  // Handed over complete, so that the main thread never sees the partial
  // result of a listing still running. Only called once the output is done,
  // as the entry list is only complete then; a killed run is never finished,
  // so its partial list is never handed over.
  HandOverResult();
}

void GitLocalChanges::HandOverResult() {
  std::scoped_lock lock(result_lock_);
  result_entries_ = std::move(run_entries_);
  has_result_ = true;
}
