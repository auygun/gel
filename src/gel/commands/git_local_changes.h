// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_COMMANDS_GIT_LOCAL_CHANGES_H
#define GEL_COMMANDS_GIT_LOCAL_CHANGES_H

#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "gel/commands/git.h"

// One file's line from "git status --porcelain": the two-character status
// prefix (X is the index/staged state, Y the working tree/unstaged one, '?'
// for untracked) and the path relative to the top level, unquoted.
struct LocalChangeEntry {
  char index = ' ';
  char wctree = ' ';
  std::string path;

  bool operator==(const LocalChangeEntry&) const = default;
};

// Lists every locally changed file in the background, unlike GitLocalStatus,
// which only detects whether there are any, fast enough for the frequent
// checks behind the commit list's synthetic rows. Runs "git status
// --porcelain -uall --no-renames", listing untracked files one entry each,
// so a wholly untracked directory's files are not hidden in a "dir/" entry.
// Staged renames are not looked for. Feeds the commit window's file lists.
class GitLocalChanges final : public Git {
 public:
  explicit GitLocalChanges(std::function<void(bool)> busy_callback);
  ~GitLocalChanges() final;

  GitLocalChanges(GitLocalChanges const&) = delete;
  GitLocalChanges& operator=(GitLocalChanges const&) = delete;

  // Sets a path filter (e.g. {"src/foo.cc"}) appended to every command.
  void SetPathFilter(std::vector<std::string> args);
  void ClearPathFilter() { path_filter_.clear(); }
  bool HasPathFilter() const { return !path_filter_.empty(); }

  // Start listing the local changes.
  bool Run();

  // Main thread: returns true if a listing completed since the last call.
  // Swaps results from the worker thread into the main-thread accessor below.
  bool Update();

  // The files of the last completed listing, valid until the next Update()
  // that returns true. Unlike GitLocalStatus's flags, handed over only once
  // the whole output has been read, as the list keeps growing.
  std::span<const LocalChangeEntry> entries() const { return entries_; }

 private:
  std::vector<std::string> path_filter_;

  // Main-thread state, updated by Update().
  std::vector<LocalChangeEntry> entries_;

  // Worker-thread state of the running listing.
  std::vector<LocalChangeEntry> run_entries_;

  // The result of the last completed listing, handed over from the worker
  // thread, protected by result_lock_.
  std::mutex result_lock_;
  bool has_result_ = false;
  std::vector<LocalChangeEntry> result_entries_;

  // Hands the running listing's result over to the main thread.
  void HandOverResult();

  void OnStarted() final;
  void OnOutput(std::string line) final;
  void OnError(std::string) final {}
  void OnFinished(Exec::Status status, int result) final;
  void OnKilled() final {}
};

#endif  // GEL_COMMANDS_GIT_LOCAL_CHANGES_H
