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

void GitLocalChanges::SetStagedBase(std::string ref) {
  staged_base_ = std::move(ref);
}

bool GitLocalChanges::Run() {
  std::vector<std::string> args = {"status", "--porcelain", "-uall",
                                   "--no-renames"};
  if (!path_filter_.empty()) {
    args.emplace_back("--");
    args.insert(args.end(), path_filter_.begin(), path_filter_.end());
  }
  {
    // The follow-up's arguments are built here, on the main thread, and read
    // by the worker from OnFinished(): a run started while amending lists the
    // index against the base. A run superseded before its follow-up was queued
    // drops it, as the worker drops any queued follow-up for a new process.
    std::scoped_lock lock(followup_lock_);
    pending_followup_.clear();
    if (!staged_base_.empty()) {
      std::vector<std::string> followup = {"diff-index",    "--cached",
                                           "--name-status", "-z",
                                           "--no-renames",  staged_base_};
      if (!path_filter_.empty()) {
        followup.emplace_back("--");
        followup.insert(followup.end(), path_filter_.begin(),
                        path_filter_.end());
      }
      pending_followup_ = std::move(followup);
    }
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
  if (is_followup()) {
    // The follow-up replaces the index column with the one over the staged
    // base: remember where each status entry sits, and which of them the base
    // listing turns up in.
    in_diff_index_ = true;
    entry_positions_.clear();
    for (size_t i = 0; i < run_entries_.size(); ++i)
      entry_positions_[run_entries_[i].path] = i;
    in_base_.assign(run_entries_.size(), false);
    return;
  }
  run_entries_.clear();
  in_diff_index_ = false;
}

void GitLocalChanges::ParseDiffIndex(std::string_view data) {
  size_t pos = 0;
  while (pos < data.size()) {
    size_t end = data.find('\0', pos);
    if (end == data.npos)
      break;
    std::string status(data.substr(pos, end - pos));
    pos = end + 1;
    end = data.find('\0', pos);
    if (end == data.npos)
      break;
    std::string path(data.substr(pos, end - pos));
    pos = end + 1;
    if (status.empty() || path.empty())
      continue;
    // The status is a single character: --no-renames leaves out the scored R
    // and C ones, leaving A, D, M, T and U.
    char c = status[0];
    auto it = entry_positions_.find(path);
    if (it != entry_positions_.end()) {
      run_entries_[it->second].index = c;
      in_base_[it->second] = true;
    } else {
      // A file the index shares with HEAD but not with the base: git status
      // does not list it, the staged list does, with no working tree change.
      entry_positions_.emplace(path, run_entries_.size());
      run_entries_.push_back(LocalChangeEntry{c, ' ', std::move(path)});
      in_base_.push_back(true);
    }
  }
}

void GitLocalChanges::OnOutput(std::string line) {
  if (in_diff_index_) {
    ParseDiffIndex(line);
    return;
  }
  // "XY <path>", the path starting at column 3. RunWithArgs() turns
  // core.quotePath off, and UnquoteGitPath() unwraps the few paths git still
  // quotes (with quotes, backslashes or control characters).
  if (line.size() < 4)
    return;

  run_entries_.push_back(
      LocalChangeEntry{line[0], line[1], UnquoteGitPath(line.substr(3))});
}

void GitLocalChanges::OnFinished(Exec::Status status, int exit_code) {
  if (is_followup()) {
    in_diff_index_ = false;
    // A file the base listing does not have is not staged against it,
    // whatever the status listing's index column said about it against HEAD.
    for (size_t i = 0; i < run_entries_.size(); ++i)
      if (!in_base_[i])
        run_entries_[i].index = ' ';
    HandOverResult();
    return;
  }
  {
    std::scoped_lock lock(followup_lock_);
    if (!pending_followup_.empty()) {
      // Copied, not moved: the next Run() rewrites the pending follow-up
      // under the same lock.
      RunFollowup(pending_followup_);
      return;
    }
  }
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
