// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/commands/git_diff.h"

#include <algorithm>
#include <fstream>
#include <string_view>

#include "gel/commands/git_ls_tree.h"
#include "gel/git_repo.h"
#include "third_party/kaliber/base/log.h"

namespace {

// "git diff", unlike the plumbing "git diff-tree", applies the user's diff
// config, some of which changes the output the parser relies on: colors
// (color.ui=always), the path prefixes (diff.noprefix, diff.mnemonicPrefix),
// paths relative to the current directory (diff.relative) or an external diff
// program (diff.external).
const char* const kPorcelainDiffArgs[] = {"--no-color", "--no-ext-diff",
                                          "--no-relative", "--src-prefix=a/",
                                          "--dst-prefix=b/"};

// Returns the new path in "diff --git a/X b/Y", without the "diff --git ".
// Either path is quoted if it has special characters (see UnquoteGitPath()).
// Both can contain " b/", so unless the new one is quoted it is found by the
// paths being equal, which they are but for renames and copies. Those are
// followed by "rename to" or "copy to" lines that give the new path anyway.
std::string ParseDiffGitPath(std::string_view paths) {
  if (paths.ends_with('"')) {
    // Find the opening quote: the last '"' not escaped by a backslash.
    for (size_t i = paths.size() - 1; i-- > 0;) {
      if (paths[i] != '"')
        continue;
      size_t backslashes = 0;
      while (i > backslashes && paths[i - 1 - backslashes] == '\\')
        ++backslashes;
      if (backslashes % 2 == 0) {
        std::string path = UnquoteGitPath(paths.substr(i));
        return path.starts_with("b/") ? path.substr(2) : std::string();
      }
    }
    return {};
  }
  // "a/X b/X": X is (size - 5) / 2 characters long.
  if (paths.size() >= 5 && paths.size() % 2 == 1) {
    size_t len = (paths.size() - 5) / 2;
    std::string_view old_path = paths.substr(0, len + 2);
    std::string_view new_path = paths.substr(len + 3);
    if (old_path.starts_with("a/") && new_path.starts_with("b/") &&
        paths[len + 2] == ' ' && old_path.substr(2) == new_path.substr(2))
      return std::string(new_path.substr(2));
  }
  size_t b_pos = paths.find(" b/");
  return b_pos != std::string_view::npos ? std::string(paths.substr(b_pos + 3))
                                         : std::string();
}

}  // namespace

using namespace base;

GitDiff::GitDiff(std::function<void(bool)> busy_callback)
    : Git(std::move(busy_callback)) {}

GitDiff::~GitDiff() {
  TerminateWorkerThread();
}

void GitDiff::SetPathFilter(std::vector<std::string> args) {
  path_filter_ = std::move(args);
}

void GitDiff::SetExtMappings(
    std::vector<std::pair<std::string, std::string>> mappings) {
  std::scoped_lock lock(params_lock_);
  pending_params_.ext_mappings = std::move(mappings);
}

bool GitDiff::RunTree(std::vector<std::string> extra_args) {
  last_run_mode_ = Mode::kTree;
  last_run_merge_diff_mode_ = merge_diff_mode_;
  last_run_commit_hash_ = extra_args.empty() ? std::string{} : extra_args[0];
  {
    std::scoped_lock lock(params_lock_);
    pending_params_.mode = Mode::kTree;
    pending_params_.commit_hash =
        extra_args.empty() ? std::string{} : extra_args[0];
    pending_params_.toplevel =
        git_repo_ ? git_repo_->toplevel() : std::filesystem::path{};
    pending_params_.path_filter = path_filter_;
  }
  std::string context_flag = "-U" + std::to_string(lines_of_context_);
  // Only affects merge commits. Others are diffed against their parent.
  const char* merge_flag = merge_diff_mode_ == MergeDiffMode::kFirstParent
                               ? "--diff-merges=first-parent"
                               : "--cc";
  std::vector<std::string> args = {"diff-tree",
                                   "-r",
                                   "-p",
                                   "--textconv",
                                   "--submodule",
                                   "-C",
                                   merge_flag,
                                   "--pretty=format:commit %H%n"
                                   "Parents: %P%n"
                                   "Author: %an <%ae>  %ad%n"
                                   "Committer: %cn <%ce>  %cd%n"
                                   "%w(0,4,4)%n%B",
                                   context_flag,
                                   "--root",
                                   "--date=format-local:%Y-%m-%d %H:%M:%S"};
  args.insert(args.end(), extra_args_.begin(), extra_args_.end());
  args.insert(args.end(), extra_args.begin(), extra_args.end());
  if (!path_filter_.empty()) {
    args.emplace_back("--");
    args.insert(args.end(), path_filter_.begin(), path_filter_.end());
  }
  return RunWithArgs(std::move(args));
}

bool GitDiff::RunUnstaged() {
  last_run_mode_ = Mode::kUnstaged;
  last_run_commit_hash_.clear();
  {
    std::scoped_lock lock(params_lock_);
    pending_params_.mode = Mode::kUnstaged;
    pending_params_.commit_hash.clear();
    pending_params_.toplevel =
        git_repo_ ? git_repo_->toplevel() : std::filesystem::path{};
    pending_params_.path_filter = path_filter_;
  }
  std::string context_flag = "-U" + std::to_string(lines_of_context_);
  std::vector<std::string> args = {"diff", "-p", "--submodule", context_flag};
  args.insert(args.end(), std::begin(kPorcelainDiffArgs),
              std::end(kPorcelainDiffArgs));
  if (!path_filter_.empty()) {
    args.emplace_back("--");
    args.insert(args.end(), path_filter_.begin(), path_filter_.end());
  }
  return RunWithArgs(std::move(args));
}

bool GitDiff::RunStaged() {
  last_run_mode_ = Mode::kStaged;
  last_run_commit_hash_.clear();
  {
    std::scoped_lock lock(params_lock_);
    pending_params_.mode = Mode::kStaged;
    pending_params_.commit_hash.clear();
    pending_params_.toplevel =
        git_repo_ ? git_repo_->toplevel() : std::filesystem::path{};
    pending_params_.path_filter = path_filter_;
  }
  std::string context_flag = "-U" + std::to_string(lines_of_context_);
  std::vector<std::string> args = {"diff", "--cached", "-p", "--submodule",
                                   context_flag};
  args.insert(args.end(), std::begin(kPorcelainDiffArgs),
              std::end(kPorcelainDiffArgs));
  if (!path_filter_.empty()) {
    args.emplace_back("--");
    args.insert(args.end(), path_filter_.begin(), path_filter_.end());
  }
  return RunWithArgs(std::move(args));
}

void GitDiff::Update() {
  did_clear_ = buffers_.Merge();
}

void GitDiff::FlushPendingEntry() {
  if (has_pending_entry_) {
    buffers_.Push<FileEntry>(std::move(pending_entry_));
    pending_entry_.status = FileStatus::kModified;
    pending_entry_.path.clear();
    pending_entry_.old_path.clear();
    pending_entry_.start_line = 0;
    pending_entry_.unmerged = false;
    has_pending_entry_ = false;
  }
}

void GitDiff::OnStarted() {
  {
    std::scoped_lock lock(params_lock_);
    mode_ = pending_params_.mode;
    commit_hash_ = std::move(pending_params_.commit_hash);
    toplevel_ = std::move(pending_params_.toplevel);
    path_filter_worker_ = std::move(pending_params_.path_filter);
    ext_mappings_worker_ = std::move(pending_params_.ext_mappings);
  }
  buffers_.Reset();

  if (mode_ == Mode::kTree)
    buffers_.Push<FileEntry>({FileStatus::kCommit, "Commit", {}, 0});
  pending_entry_.status = FileStatus::kModified;
  pending_entry_.path.clear();
  pending_entry_.old_path.clear();
  pending_entry_.start_line = 0;
  pending_entry_.unmerged = false;
  has_pending_entry_ = false;
  line_count_ = 0;
  last_line_empty_ = false;
  old_syntax_state_ = {};
  new_syntax_state_ = {};
  worker_lang_ = Language::kNone;
  current_old_line_ = 0;
  current_new_line_ = 0;
  current_extra_parent_lines_.clear();
  parent_line_count_ = 0;
  in_hunk_ = false;
  current_hunk_at_count_ = 2;
}

void GitDiff::OnOutput(std::string line) {
  // Split space-separated parent hashes into individual "Parent: <hash>" lines.
  if (line.starts_with("Parents: ")) {
    size_t start = 9;  // skip "Parents: "
    while (start < line.size()) {
      size_t end = line.find(' ', start);
      std::string hash = end != std::string::npos
                             ? line.substr(start, end - start)
                             : line.substr(start);
      if (!hash.empty()) {
        buffers_.Push<std::string>(std::string("Parent: ") + hash);
        buffers_.Push<DiffLineNumbers>({0, 0});
        line_count_++;
      }
      start = end != std::string::npos ? end + 1 : line.size();
    }
    last_line_empty_ = false;
    return;
  }

  if (line.starts_with("Submodule ")) {
    // Submodule changes appear as standalone lines:
    //   "Submodule path HASH1..HASH2:" (updated, followed by "> msg" lines)
    //   "Submodule path HASH1...HASH2 (new submodule)"
    //   "Submodule path HASH1...HASH2 (submodule deleted)"
    //   "Submodule path contains modified content" (dirty worktree)
    // Extract submodule path from "Submodule <path> <hashes>".
    size_t path_start = 10;
    size_t path_end = line.find(' ', path_start);
    std::string path = path_end != std::string::npos
                           ? line.substr(path_start, path_end - path_start)
                           : line.substr(path_start);
    // A worktree diff can emit two headers for the same submodule: one for a
    // dirty worktree and one for the pointer change. Keep them in one entry.
    bool same_entry = has_pending_entry_ &&
                      pending_entry_.status == FileStatus::kSubmodule &&
                      pending_entry_.path == path;
    if (!same_entry) {
      bool was_pending = has_pending_entry_;
      FlushPendingEntry();
      if (was_pending ||
          (mode_ == Mode::kTree && line_count_ > 0 && !last_line_empty_)) {
        buffers_.Push<std::string>({});
        line_count_++;
        buffers_.Push<DiffLineNumbers>({0, 0});
      }
      has_pending_entry_ = true;
      pending_entry_.old_path.clear();
      pending_entry_.status = FileStatus::kSubmodule;
      pending_entry_.unmerged = false;
      pending_entry_.path = std::move(path);
      pending_entry_.start_line = line_count_;
      // The submodule log lines that follow are not a hunk of the previous
      // file, so drop that file's syntax and line-number state.
      worker_lang_ = Language::kNone;
      old_syntax_state_ = {};
      new_syntax_state_ = {};
      current_old_line_ = 0;
      current_new_line_ = 0;
      current_extra_parent_lines_.clear();
      in_hunk_ = false;
      // Push the clean path header, then let the original Submodule line
      // fall through to be pushed as a secondary header line below it.
      std::string header = std::string("\x01") + pending_entry_.path;
      buffers_.Push<std::string>(header);
      line_count_++;
      buffers_.Push<DiffLineNumbers>({0, 0});
    }
  } else if (line.starts_with("* Unmerged path ")) {
    bool was_pending = has_pending_entry_;
    FlushPendingEntry();
    if (was_pending ||
        (mode_ == Mode::kTree && line_count_ > 0 && !last_line_empty_)) {
      buffers_.Push<std::string>({});
      line_count_++;
      buffers_.Push<DiffLineNumbers>({0, 0});
    }
    has_pending_entry_ = true;
    pending_entry_.old_path.clear();
    pending_entry_.status = FileStatus::kModified;
    // "* Unmerged path " is 16 characters. Git doesn't quote the path here,
    // even if it has special characters.
    pending_entry_.path = line.substr(16);
    pending_entry_.start_line = line_count_;
    pending_entry_.unmerged = true;
  } else if (line.starts_with("diff --git ") ||
             line.starts_with("diff --cc ")) {
    // Insert an empty line before each file header for visual separation,
    // except before the very first one.
    bool was_pending = has_pending_entry_;
    FlushPendingEntry();
    if (was_pending ||
        (mode_ == Mode::kTree && line_count_ > 0 && !last_line_empty_)) {
      buffers_.Push<std::string>({});
      line_count_++;
      buffers_.Push<DiffLineNumbers>({0, 0});
    }
    has_pending_entry_ = true;
    pending_entry_.path.clear();
    pending_entry_.old_path.clear();
    pending_entry_.status = FileStatus::kModified;
    pending_entry_.start_line = line_count_;
    if (line.starts_with("diff --git ")) {
      pending_entry_.path = ParseDiffGitPath(std::string_view(line).substr(11));
      // Replace the noisy raw header with a clean path-only line.
      // The \x01 prefix marks it as a file header for the renderer.
      line = std::string("\x01") + pending_entry_.path;
    } else {
      pending_entry_.path = UnquoteGitPath(std::string_view(line).substr(10));
      line = std::string("\x01") + pending_entry_.path;
      // Local changes are diffed as a combined diff only for an unmerged
      // file. A commit's is that of a merge commit.
      pending_entry_.unmerged = mode_ != Mode::kTree;
    }

    buffers_.Push<std::string>(line);
    worker_lang_ = DetectLanguage(pending_entry_.path, ext_mappings_worker_);
    old_syntax_state_ = {};
    new_syntax_state_ = {};
    last_line_empty_ = line.empty();
    line_count_++;
    current_old_line_ = 0;
    current_new_line_ = 0;
    current_extra_parent_lines_.clear();
    in_hunk_ = false;
    buffers_.Push<DiffLineNumbers>({0, 0});
    return;
  } else if (has_pending_entry_) {
    if (line.starts_with("new file mode")) {
      pending_entry_.status = FileStatus::kAdded;
    } else if (line.starts_with("deleted file mode")) {
      pending_entry_.status = FileStatus::kDeleted;
    } else if (line.starts_with("rename from ")) {
      pending_entry_.old_path =
          UnquoteGitPath(std::string_view(line).substr(12));
      pending_entry_.status = FileStatus::kRenamed;
    } else if (line.starts_with("rename to ")) {
      pending_entry_.path = UnquoteGitPath(std::string_view(line).substr(10));
    } else if (line.starts_with("copy from ")) {
      pending_entry_.old_path =
          UnquoteGitPath(std::string_view(line).substr(10));
      pending_entry_.status = FileStatus::kCopied;
    } else if (line.starts_with("copy to ")) {
      pending_entry_.path = UnquoteGitPath(std::string_view(line).substr(8));
      pending_entry_.status = FileStatus::kCopied;
    }
  }

  // Skip the "--- a/..." and "+++ b/..." lines that follow file headers. The
  // paths are quoted if they have special characters.
  if (line.starts_with("--- a/") || line.starts_with("+++ b/") ||
      line.starts_with("--- \"a/") || line.starts_with("+++ \"b/") ||
      line.starts_with("--- /dev/null") || line.starts_with("+++ /dev/null"))
    return;

  // Detect conflict markers and record zone transitions. The "++" prefix
  // only means "added relative to both parents" in the two-prefix-character
  // combined diff format (at_count > 2, i.e. a merge commit's "@@@" hunks).
  // In an ordinary two-way diff a single leading '+' is the whole marker, so
  // a second '+' is just file content that happens to start with '+' (e.g.
  // an added patch file), not a conflict marker.
  if (current_hunk_at_count_ > 2) {
    if (line.starts_with("++<<<<<<<"))
      buffers_.Push<ConflictTransition>({static_cast<int>(line_count_), 1});
    else if (line.starts_with("++|||||||"))
      buffers_.Push<ConflictTransition>({static_cast<int>(line_count_), 3});
    else if (line.starts_with("++======="))
      buffers_.Push<ConflictTransition>({static_cast<int>(line_count_), 2});
    else if (line.starts_with("++>>>>>>>"))
      buffers_.Push<ConflictTransition>({static_cast<int>(line_count_) + 1, 0});
  }

  if (line.starts_with("@@")) {
    // Count '@' characters to distinguish @@ from @@@ (combined diff).
    int at_count = 0;
    for (size_t i = 0; i < line.size() && line[i] == '@'; i++)
      at_count++;
    current_hunk_at_count_ = at_count;
    buffers_.Push<HunkEntry>({line_count_, at_count});
    if (old_syntax_state_ != SyntaxState{} ||
        new_syntax_state_ != SyntaxState{}) {
      buffers_.Push<SyntaxTransition>(
          {static_cast<int>(line_count_) + 1, {}, {}});
    }
    old_syntax_state_ = {};
    new_syntax_state_ = {};
    in_hunk_ = true;
    // Parse the "-start,count" range of each parent and the "+start,count"
    // range of the result, up to the closing '@' run. A normal diff has one
    // parent, a combined diff one per parent (at_count - 1).
    current_old_line_ = 0;
    current_new_line_ = 0;
    current_extra_parent_lines_.clear();
    int parent = 0;
    for (size_t i = at_count; i < line.size() && line[i] != '@'; i++) {
      if (line[i] != '-' && line[i] != '+')
        continue;
      int start = std::max(std::atoi(line.c_str() + i + 1) - 1, 0);
      if (line[i] == '+')
        current_new_line_ = start;
      else if (parent++ == 0)
        current_old_line_ = start;
      else
        current_extra_parent_lines_.push_back(start);
    }
    current_extra_parent_lines_.resize(at_count > 2 ? at_count - 2 : 0);
  } else if (!line.empty() &&
             (line[0] == ' ' || line[0] == '+' || line[0] == '-')) {
    // Each parent has its own prefix column: one in a normal diff, one per
    // parent in a combined diff.
    size_t columns =
        in_hunk_ ? static_cast<size_t>(std::max(current_hunk_at_count_ - 1, 1))
                 : 1;
    std::string_view prefix =
        std::string_view(line).substr(0, std::min(columns, line.size()));
    std::string_view code = std::string_view(line).substr(prefix.size());
    // A '-' in any column means the line is not in the result (old side), a
    // '+' that it is new in the result relative to some parent (new side).
    bool removed = prefix.find('-') != std::string_view::npos;
    bool added = !removed && prefix.find('+') != std::string_view::npos;
    SyntaxState old_was = old_syntax_state_;
    SyntaxState new_was = new_syntax_state_;
    if (worker_lang_ != Language::kNone) {
      if (!added)
        old_syntax_state_ =
            ScanSyntaxState(code, worker_lang_, old_syntax_state_);
      if (!removed)
        new_syntax_state_ =
            ScanSyntaxState(code, worker_lang_, new_syntax_state_);
    }
    if (old_syntax_state_ != old_was || new_syntax_state_ != new_was) {
      buffers_.Push<SyntaxTransition>({static_cast<int>(line_count_) + 1,
                                       old_syntax_state_, new_syntax_state_});
    }
    if (in_hunk_) {
      // A '-' in column N means the line is in parent N but not in the
      // result. Otherwise the line is in the result, and also in every parent
      // whose column is ' ' ('+' means that parent lacks it).
      auto column = [&](size_t i) { return i < line.size() ? line[i] : ' '; };
      line_in_result_ = !removed;
      char in_parent = line_in_result_ ? ' ' : '-';
      line_in_old_ = column(0) == in_parent;
      if (line_in_old_)
        current_old_line_++;
      if (line_in_result_)
        current_new_line_++;
      line_in_extra_parents_.resize(current_extra_parent_lines_.size());
      for (size_t i = 0; i < current_extra_parent_lines_.size(); i++) {
        line_in_extra_parents_[i] = column(i + 1) == in_parent;
        if (line_in_extra_parents_[i])
          current_extra_parent_lines_[i]++;
      }
    }
  }

  last_line_empty_ = line.empty();
  line_count_++;
  bool is_content =
      !line.empty() && (line[0] == ' ' || line[0] == '+' || line[0] == '-');
  buffers_.Push<std::string>(std::move(line));
  if (in_hunk_ && is_content) {
    int extra_parents = -1;
    if (!current_extra_parent_lines_.empty()) {
      extra_parents = parent_line_count_;
      for (size_t i = 0; i < current_extra_parent_lines_.size(); i++) {
        buffers_.Push<ParentLineNumber>(
            {line_in_extra_parents_[i] ? current_extra_parent_lines_[i] : 0});
      }
      parent_line_count_ +=
          static_cast<int>(current_extra_parent_lines_.size());
    }
    buffers_.Push<DiffLineNumbers>({line_in_old_ ? current_old_line_ : 0,
                                    line_in_result_ ? current_new_line_ : 0,
                                    extra_parents});
  } else {
    buffers_.Push<DiffLineNumbers>({0, 0});
  }
}

void GitDiff::OnKilled() {
  pending_entry_.status = FileStatus::kModified;
  pending_entry_.path.clear();
  pending_entry_.old_path.clear();
  pending_entry_.start_line = 0;
  pending_entry_.unmerged = false;
  has_pending_entry_ = false;
  last_line_empty_ = false;
}

void GitDiff::OnFinished(Exec::Status status, int result) {
  FlushPendingEntry();
  if (line_count_ == 0 && !commit_hash_.empty()) {
    // diff-tree produces no output for empty commits (--allow-empty) or when
    // the path filter excludes all changed files. Run a lightweight command to
    // fetch just the commit header.
    std::vector<std::string> args = {"git", "show", "--no-patch",
                                     "--pretty=format:commit %H%n"
                                     "Parents: %P%n"
                                     "Author: %an <%ae>  %ad%n"
                                     "Committer: %cn <%ce>  %cd%n"
                                     "%w(0,4,4)%n%B",
                                     "--date=format-local:%Y-%m-%d %H:%M:%S"};
    args.insert(args.end(), extra_args_.begin(), extra_args_.end());
    args.push_back(commit_hash_);
    Exec proc;
    if (proc.Start(args)) {
      while (proc.Poll()) {
      }
      auto& out = proc.GetOut();
      size_t start = 0;
      for (;;) {
        auto nl = out.find('\n', start);
        if (nl == std::string::npos)
          break;
        OnOutput(out.substr(start, nl - start));
        start = nl + 1;
      }
    }
  }
  if (mode_ == Mode::kUnstaged) {
    std::vector<std::string> untracked;
    Exec ls;
    std::vector<std::string> ls_args = {"git"};
    // The path filter is relative to the current directory, as for the diff
    // above, so it's run from there, as given: pathspec magic such as
    // ":(exclude)dir" would break if made relative to the top level.
    // --full-name lists the paths relative to the top level all the same.
    // Without one, it's run from the top level, to list the whole repository.
    if (path_filter_worker_.empty() && !toplevel_.empty())
      ls_args.insert(ls_args.end(), {"-C", toplevel_.string()});
    ls_args.insert(
        ls_args.end(),
        // -z lists the paths as they are, rather than quoted
        // if they have special characters.
        {"ls-files", "--others", "--exclude-standard", "--full-name", "-z"});
    if (!path_filter_worker_.empty()) {
      ls_args.emplace_back("--");
      ls_args.insert(ls_args.end(), path_filter_worker_.begin(),
                     path_filter_worker_.end());
    }
    if (ls.Start(ls_args)) {
      while (ls.Poll()) {
      }
      auto& out = ls.GetOut();
      size_t start = 0;
      for (;;) {
        auto end = out.find('\0', start);
        if (end == std::string::npos)
          break;
        if (end > start)
          untracked.push_back(out.substr(start, end - start));
        start = end + 1;
      }
    }
    if (!untracked.empty())
      AppendUntrackedFiles(untracked);
  }
}

void GitDiff::AppendUntrackedFiles(const std::vector<std::string>& paths) {
  for (auto& path : paths) {
    if (line_count_ > 0) {
      buffers_.Push<std::string>({});
      line_count_++;
      buffers_.Push<DiffLineNumbers>({0, 0});
    }

    buffers_.Push<FileEntry>({FileStatus::kAdded, path, {}, line_count_});

    std::string header = std::string("\x01") + path;
    buffers_.Push<std::string>(header);
    line_count_++;
    buffers_.Push<DiffLineNumbers>({0, 0});

    worker_lang_ = DetectLanguage(path, ext_mappings_worker_);
    old_syntax_state_ = {};
    new_syntax_state_ = {};
    current_old_line_ = 0;
    current_new_line_ = 0;
    current_extra_parent_lines_.clear();
    in_hunk_ = true;
    // The file content is shown as one added hunk. Record it so the lines are
    // not attributed to the last hunk of the previous file, which can be a
    // combined diff hunk of an unmerged file.
    current_hunk_at_count_ = 2;
    buffers_.Push<HunkEntry>({line_count_, 2});

    try {
      std::ifstream file(WorkTreePath(toplevel_, path), std::ios::binary);
      if (!file)
        continue;

      // Git treats a file as binary if its first 8000 bytes contain a NUL
      // byte. Check up front so no binary content is shown before the
      // placeholder message.
      std::string head;
      head.resize(8000);
      file.read(&head[0], head.size());
      head.resize(static_cast<size_t>(file.gcount()));
      if (head.find('\0') != std::string::npos) {
        line_count_++;
        buffers_.Push<std::string>("* Binary file (not showing content).");
        buffers_.Push<DiffLineNumbers>({0, 0});
        continue;
      }

      file.clear();
      file.seekg(0);
      std::string line;
      while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r')
          line.pop_back();
        if (worker_lang_ != Language::kNone) {
          SyntaxState was = new_syntax_state_;
          new_syntax_state_ =
              ScanSyntaxState(line, worker_lang_, new_syntax_state_);
          if (new_syntax_state_ != was)
            buffers_.Push<SyntaxTransition>(
                {static_cast<int>(line_count_) + 1, {}, new_syntax_state_});
        }
        line_count_++;
        std::string diff_line = "+" + line;
        buffers_.Push<std::string>(diff_line);
        current_new_line_++;
        buffers_.Push<DiffLineNumbers>({0, current_new_line_});
      }
    } catch (...) {
      continue;
    }
  }
}
