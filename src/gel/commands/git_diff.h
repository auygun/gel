// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_COMMANDS_GIT_DIFF_H
#define GEL_COMMANDS_GIT_DIFF_H

#include <algorithm>
#include <atomic>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/double_buffer.h"
#include "gel/commands/git.h"
#include "gel/commands/merge_diff_mode.h"
#include "gel/ui/syntax_highlight.h"

class GitRepo;

// Conflict zone transition. Sorted by line index. The zone field gives the
// conflict state from that line onward: 0 = none, 1 = current, 2 = incoming,
// 3 = base (the common ancestor section of diff3 and zdiff3 style markers).
struct ConflictTransition {
  int line = 0;
  int zone = 0;
};

// Multi-line syntax state transition (block comments, multi-line strings).
// Sorted by line index. Old side = '-' and ' ' lines, new side = '+' and ' '
// lines. Both states reset at hunk boundaries (@@) and file boundaries.
struct SyntaxTransition {
  int line = 0;
  SyntaxState old_state;
  SyntaxState new_state;
};

// Line numbers of a diff line, 0 on a side that does not contain it.
struct DiffLineNumbers {
  // Line number in the old side. In a combined diff (merge commit) this is the
  // first parent.
  int old_line = 0;
  int new_line = 0;
  // Combined diffs only: index into the parent line numbers of this line's
  // entries for parents 2..N (at_count - 2 entries), or -1.
  int extra_parents = -1;
};

// Line number of a combined diff line in one of the parents after the first,
// 0 if that parent does not contain it.
struct ParentLineNumber {
  int line = 0;
};

// Hunk header entry. Sorted by start_line. Supports binary search:
// the last hunk whose start_line <= line gives the hunk covering that line.
struct HunkEntry {
  size_t start_line = 0;
  int at_count = 0;  // Number of '@' chars (2 = @@, 3 = @@@, etc.)
};

enum class FileStatus {
  kCommit,
  kModified,
  kAdded,
  kDeleted,
  kRenamed,
  kCopied,
  kSubmodule,
};

struct FileEntry {
  FileStatus status = FileStatus::kModified;
  std::string path;
  std::string old_path;
  size_t start_line = 0;
  // A conflicted file of the local changes: its index entry still has the
  // base, ours and theirs stages.
  bool unmerged = false;
  // A submodule that the old side doesn't have: its header's old hash is all
  // zeros. The status of a submodule is always kSubmodule, so this is what
  // tells an added one from a changed one.
  bool new_submodule = false;
};

// Binary search for the last file whose start_line <= line.
inline int FindFileForLine(std::span<const FileEntry> files, int line) {
  auto it = std::upper_bound(files.begin(), files.end(), line,
                             [](int l, const FileEntry& f) {
                               return l < static_cast<int>(f.start_line);
                             });
  return it != files.begin()
             ? static_cast<int>(std::distance(files.begin(), it) - 1)
             : -1;
}

// Binary search for the last hunk whose start_line <= line.
inline int FindHunkForLine(std::span<const HunkEntry> hunks, int line) {
  auto it = std::upper_bound(hunks.begin(), hunks.end(), line,
                             [](int l, const HunkEntry& h) {
                               return l < static_cast<int>(h.start_line);
                             });
  return it != hunks.begin()
             ? static_cast<int>(std::distance(hunks.begin(), it) - 1)
             : -1;
}

// The read-only view of a diff's file list a file list UI renders (see
// ui/diff/file_list.h): the changed files, plus the diff content for
// looking up a commit's parents. GitDiff is the main source; the local
// changes, adapted from git status, feed the same UI through this.
class FileListSource {
 public:
  virtual ~FileListSource() = default;
  virtual std::span<const FileEntry> GetFileList() const = 0;
  virtual std::span<const std::string> GetDiffContent() const = 0;
};

class GitDiff final : public Git, public FileListSource {
 public:
  explicit GitDiff(std::function<void(bool)> busy_callback);
  ~GitDiff() final;

  GitDiff(GitDiff const&) = delete;
  GitDiff& operator=(GitDiff const&) = delete;

  // Sets a path filter (e.g. {"src/foo.cc"}) appended to every command.
  void SetPathFilter(std::vector<std::string> args);
  void ClearPathFilter() { path_filter_.clear(); }
  bool HasPathFilter() const { return !path_filter_.empty(); }

  // Sets the commit the staged diff is taken against, instead of HEAD, which
  // "git diff --cached" compares the index to: the parent of the commit being
  // amended, or the empty tree for a root commit, while amending. Empty (the
  // default) diffs the index against HEAD.
  void SetStagedBase(std::string ref) { staged_base_ = std::move(ref); }

  // Run the diff-tree command with optional extra arguments (e.g. a commit
  // hash).
  bool RunTree(std::vector<std::string> extra_args = {});

  // Run a plain "git diff" to show unstaged changes: what git diff returns,
  // untracked files left out, as it does not list them.
  bool RunUnstaged();

  // Run "git diff --cached" to show staged changes.
  bool RunStaged();

  void SetGitRepo(GitRepo& git_repo) { git_repo_ = &git_repo; }

  void SetExtraArgs(std::vector<std::string> args) {
    extra_args_ = std::move(args);
  }

  void SetLinesOfContext(int n) { lines_of_context_ = n; }
  int GetLinesOfContext() const { return lines_of_context_; }

  // Whether RunUnstaged() also discovers the untracked files via git-ls-files
  // and appends their contents after the diff, each as one added file. Off by
  // default, so the unstaged diff is what git diff returns; hosts that list
  // untracked files from the local changes and preview the selected one --
  // the commit window's -- turn it on.
  void SetReadUntracked(bool v) { read_untracked_ = v; }

  void SetMergeDiffMode(MergeDiffMode mode) { merge_diff_mode_ = mode; }
  MergeDiffMode GetMergeDiffMode() const { return merge_diff_mode_; }

  // Main thread: mode the last RunTree() used. Only meaningful for a merge.
  MergeDiffMode GetLastRunMergeDiffMode() const {
    return last_run_merge_diff_mode_;
  }

  void Update();

  bool DidClear() const { return did_clear_; }

  // Main thread: drops the diff shown, without waiting for the next run to
  // replace it.
  void Clear() { buffers_.Clear(); }

  const std::string& GetLastRunCommitHash() const {
    return last_run_commit_hash_;
  }
  bool IsLastRunUnstaged() const { return last_run_mode_ == Mode::kUnstaged; }
  bool IsLastRunStaged() const { return last_run_mode_ == Mode::kStaged; }

  std::span<const std::string> GetDiffContent() const final {
    return buffers_.data<std::string>();
  }

  std::span<const FileEntry> GetFileList() const final {
    return buffers_.data<FileEntry>();
  }

  std::span<const ConflictTransition> GetConflictTransitions() const {
    return buffers_.data<ConflictTransition>();
  }

  std::span<const SyntaxTransition> GetSyntaxTransitions() const {
    return buffers_.data<SyntaxTransition>();
  }

  void SetExtMappings(
      std::vector<std::pair<std::string, std::string>> mappings);

  std::span<const DiffLineNumbers> GetLineNumbers() const {
    return buffers_.data<DiffLineNumbers>();
  }

  // Line numbers in parents 2..N of combined diff lines, indexed by
  // DiffLineNumbers::extra_parents.
  std::span<const ParentLineNumber> GetParentLineNumbers() const {
    return buffers_.data<ParentLineNumber>();
  }

  std::span<const HunkEntry> GetHunkEntries() const {
    return buffers_.data<HunkEntry>();
  }

 private:
  int lines_of_context_ = 3;
  bool read_untracked_ = false;
  MergeDiffMode merge_diff_mode_ = MergeDiffMode::kCombined;
  GitRepo* git_repo_ = nullptr;
  std::vector<std::string> extra_args_;
  std::vector<std::string> path_filter_;
  // Main thread: the commit the staged diff is taken against, empty for
  // HEAD. Set by the commit window while amending; the main window's diff
  // never sets it.
  std::string staged_base_;
  // diff lines, file list, hunk entries, conflict transitions, syntax
  // transitions, line numbers, line numbers in parents 2..N of combined diffs.
  DoubleBuffer<std::string,
               FileEntry,
               HunkEntry,
               ConflictTransition,
               SyntaxTransition,
               DiffLineNumbers,
               ParentLineNumber>
      buffers_;
  bool did_clear_ = false;

  enum class Mode { kTree, kStaged, kUnstaged };

  // Main-thread only. Set by Run*() to track what the diff is showing.
  std::string last_run_commit_hash_;
  Mode last_run_mode_ = Mode::kTree;
  MergeDiffMode last_run_merge_diff_mode_ = MergeDiffMode::kCombined;

  // Main-thread state passed to the worker through pending_params_.
  struct Params {
    Mode mode = Mode::kTree;
    std::string commit_hash;
    std::filesystem::path toplevel;
    std::vector<std::string> path_filter;
    std::vector<std::pair<std::string, std::string>> ext_mappings;
    bool read_untracked = false;
  };
  std::mutex params_lock_;
  Params pending_params_;

  // Worker-thread state for parsing file headers from diff output.
  FileEntry pending_entry_;
  bool has_pending_entry_ = false;
  Mode mode_ = Mode::kTree;
  std::string commit_hash_;
  std::filesystem::path toplevel_;
  std::vector<std::string> path_filter_worker_;
  bool read_untracked_worker_ = false;
  size_t line_count_ = 0;
  bool last_line_empty_ = false;
  SyntaxState old_syntax_state_;
  SyntaxState new_syntax_state_;
  Language worker_lang_ = Language::kNone;
  std::vector<std::pair<std::string, std::string>> ext_mappings_worker_;

  // Worker-side storage for precomputing line numbers.
  int current_old_line_ = 0;
  int current_new_line_ = 0;
  // Line numbers in parents 2..N of the current combined diff hunk. Empty for
  // a normal diff hunk.
  std::vector<int> current_extra_parent_lines_;
  // Number of ParentLineNumber entries pushed so far.
  int parent_line_count_ = 0;
  // Sides containing the content line being parsed. Entry i of
  // line_in_extra_parents_ stands for parent i + 2.
  bool line_in_old_ = false;
  bool line_in_result_ = false;
  std::vector<bool> line_in_extra_parents_;
  bool in_hunk_ = false;
  // '@' count of the current hunk header (2 = @@, 3+ = combined diff). Used
  // to gate conflict marker detection, which only applies to the two-prefix-
  // character combined diff format used for merge commits.
  int current_hunk_at_count_ = 2;

  // The follow-up command that continues the run when the main one produced
  // no output of its own (an empty commit's header) or lists the untracked
  // files after an unstaged diff. Set when queueing it in OnFinished(),
  // consumed by the follow-up's OnStarted(). Worker thread only.
  enum class Followup { kNone, kShowHeader, kLsFiles };
  Followup followup_kind_ = Followup::kNone;
  // True while the follow-up lists the untracked files, whose output is one
  // (quoted) path per line rather than diff lines.
  bool in_ls_files_ = false;
  // The untracked files' contents are read incrementally, a bounded amount
  // per worker loop iteration (OnDeferredWork), so a large file doesn't block
  // the loop, which keeps handling kills and superseding runs. The ls-files
  // follow-up queues the paths in listing order; the file being read stays
  // open across iterations. Worker thread only: a new run or a kill drops the
  // queue and closes the file, abandoning the reads without synchronization.
  std::deque<std::string> untracked_queue_;
  std::ifstream untracked_file_;
  // The open file is read in fixed-size chunks rather than by lines, so a
  // file with one huge line doesn't block the loop either: the incomplete
  // last line of the chunks read so far.
  std::string untracked_carryover_;
  // The buffer the chunks are read into, sized once (kUntrackedChunkSize in
  // git_diff.cc) so the reader doesn't allocate on every worker-loop
  // iteration. Worker thread only.
  std::string untracked_chunk_;

  void FlushPendingEntry();
  void CloseUntrackedFile();
  void PushUntrackedLine(std::string_view line);
  bool OnDeferredWork() final;

  void OnStarted() final;
  void OnOutput(std::string line) final;
  void OnError(std::string) final {}
  void OnFinished(Exec::Status, int result) final;
  void OnKilled() final;
  void OnKillRequested() final;

 public:
};

#endif  // GEL_COMMANDS_GIT_DIFF_H
