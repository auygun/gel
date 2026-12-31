// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_COMMANDS_GIT_LOCAL_CHANGES_H
#define GEL_COMMANDS_GIT_LOCAL_CHANGES_H

#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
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
// With a staged base set (see SetStagedBase()), the index column comes from a
// follow-up "git diff-index --cached" over the base instead, for amending.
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

  // Sets the commit the index column is diffed against, instead of HEAD,
  // which "git status" compares the index to: the parent of the commit being
  // amended, or the empty tree for a root commit, while amending. The listing
  // then gains a follow-up "git diff-index --cached --name-status -z" over the
  // base, whose column replaces the status one; the working tree column and
  // the untracked files are unaffected. Empty (the default) lists the index
  // against HEAD, as git status does.
  void SetStagedBase(std::string ref);
  void ClearStagedBase() { staged_base_.clear(); }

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
  // Main thread: the staged base, and the follow-up's arguments Run() builds
  // from it for the worker, which queues them from OnFinished(). A new Run()
  // supersedes a queued follow-up, as the worker drops it for any new process.
  std::string staged_base_;
  std::mutex followup_lock_;
  std::vector<std::string> pending_followup_;

  // Main-thread state, updated by Update().
  std::vector<LocalChangeEntry> entries_;

  // Worker-thread state of the running listing.
  std::vector<LocalChangeEntry> run_entries_;
  // Worker-thread state of the follow-up's index column over the staged base:
  // where each status entry sits, and which of them the base listing turns up
  // in, so the ones it misses can be blanked once it has ended.
  std::unordered_map<std::string, size_t> entry_positions_;
  std::vector<bool> in_base_;
  bool in_diff_index_ = false;

  // Merges the follow-up's "<status>\0<path>\0" records into the entries: the
  // index column of the entry the record's path has, or a new entry for a file
  // git status does not list, which the index shares with HEAD but not with
  // the base. The -z output has no newlines, so it arrives as one line, the
  // line splitter flushing its carryover once the process has ended.
  void ParseDiffIndex(std::string_view data);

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
