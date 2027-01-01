// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/commit_window/side_list.h"

#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "gel/git_version.h"
#include "gel/persistent_settings.h"
#include "gel/ui/git_cmd_runner.h"
#include "gel/ui/utils.h"
#include "third_party/imgui/imgui/imgui.h"

namespace {

// Runs |cmds| as one chain (see BuildGitPathCommands()).
void RunChain(GitCmdRunner& runner,
              std::vector<GitPathCommand> cmds,
              RefreshScope scope) {
  if (cmds.empty() || !runner.Run(std::move(cmds[0].args), scope, {}, {},
                                  std::move(cmds[0].stdin_data)))
    return;
  for (size_t i = 1; i < cmds.size(); ++i)
    runner.RunNext(std::move(cmds[i].args), std::move(cmds[i].stdin_data));
}

// Maps a porcelain status character to the diff view's file status, so the
// commit window's lists show the same letters and colors as the main window's
// file list. Untracked counts as added, as its preview does, and anything
// else, 'U' and 'T' included, as a modification.
FileStatus StatusToFileStatus(char c) {
  switch (c) {
    case 'A':
    case '?':
      return FileStatus::kAdded;
    case 'D':
      return FileStatus::kDeleted;
    case 'R':
      return FileStatus::kRenamed;
    case 'C':
      return FileStatus::kCopied;
    default:
      return FileStatus::kModified;
  }
}

}  // namespace

SideList::SideList(bool unstaged,
                   Delegate& delegate,
                   GitCmdRunner& runner,
                   PersistentSettings& settings)
    : unstaged_(unstaged),
      delegate_(delegate),
      runner_(runner),
      list_(*this,
            *this,
            // The local lists never show the commit menu, so there is no log
            // to decorate its parent items with.
            nullptr,
            runner,
            settings,
            // Staging acts on the selection, so it selects several files.
            /*multi_select=*/true) {
  // The commit window keeps its own tree/list view flag, not the main
  // window's.
  list_.set_tree_view_flag(&settings.commit_window_file_list_tree);
}

void SideList::Sync(const std::vector<LocalChangeEntry>& change_entries) {
  std::vector<FileEntry> entries;
  entries.reserve(change_entries.size());
  for (const auto& e : change_entries) {
    char c = unstaged_ ? e.wctree : e.index;
    FileEntry entry;
    entry.status = StatusToFileStatus(c);
    entry.path = e.path;
    entry.unmerged = c == 'U';
    entries.push_back(std::move(entry));
  }
  entries_ = std::move(entries);
}

std::span<const FileEntry> SideList::GetFileList() const {
  return entries_;
}

void SideList::SetUnstageBase(std::string ref) {
  unstage_base_ = std::move(ref);
}

std::string SideList::StagedOldRef() const {
  return unstage_base_.empty() ? std::string("HEAD") : unstage_base_;
}

// Staging

void SideList::StageSelected() {
  StagePaths(list_.GetSelectedPaths());
}

void SideList::StagePaths(const std::vector<std::string>& paths) {
  if (paths.empty())
    return;
  RunChain(runner_, BuildGitPathCommands("add", paths), RefreshScope::kLocal);
}

void SideList::RevertSelected() {
  std::vector<std::string> revert_paths;
  std::vector<std::string> clean_paths;
  for (int idx : list_.GetSelectedFileIndices()) {
    if (idx < 0 || idx >= static_cast<int>(entries_.size()))
      continue;
    if (entries_[idx].status == FileStatus::kAdded)
      clean_paths.push_back(entries_[idx].path);
    else
      revert_paths.push_back(entries_[idx].path);
  }
  if (revert_paths.empty() && clean_paths.empty())
    return;
  delegate_.OnConfirmationRequested(
      "Revert Changes?",
      "Revert selected files? Uncommitted changes will be lost.",
      [this, rp = std::move(revert_paths), cp = std::move(clean_paths)]() {
        std::vector<GitPathCommand> cmds;
        if (!cp.empty()) {
          // git clean takes no --pathspec-from-file.
          cmds = BuildGitPathCommands("clean", cp, {"-f"},
                                      /*from_file=*/false);
        }
        if (!rp.empty()) {
          auto co = BuildGitPathCommands("checkout", rp);
          cmds.insert(cmds.end(), std::make_move_iterator(co.begin()),
                      std::make_move_iterator(co.end()));
        }
        RunChain(runner_, std::move(cmds), RefreshScope::kLocal);
      });
}

void SideList::UnstageSelected() {
  UnstagePaths(list_.GetSelectedPaths());
}

void SideList::UnstagePaths(const std::vector<std::string>& paths) {
  if (paths.empty())
    return;
  // The entries the paths name, for the classification below. A path the
  // listing no longer has — a drag outliving the change it started with —
  // is left alone.
  std::unordered_map<std::string_view, const FileEntry*> by_path;
  by_path.reserve(entries_.size());
  for (const auto& f : entries_)
    by_path.emplace(f.path, &f);

  std::vector<std::string> added_paths;
  std::vector<std::string> other_paths;
  std::vector<std::string> base_paths;
  // A staged type change (e.g. a file replaced by a symlink or a submodule)
  // is diffed as a deletion and an addition of the same path. That path is
  // in HEAD, the deletion tells, so its addition is unstaged by restoring
  // it from HEAD like any other change.
  std::unordered_set<std::string_view> head_paths;
  for (const auto& f : entries_) {
    if (f.status == FileStatus::kDeleted ||
        (f.status == FileStatus::kSubmodule && !f.new_submodule))
      head_paths.insert(f.path);
  }
  for (const std::string& path : paths) {
    auto it = by_path.find(path);
    if (it == by_path.end())
      continue;
    const FileEntry& f = *it->second;
    if (!unstage_base_.empty()) {
      // Amending: the index entry goes back to the amended commit's parent,
      // and is taken out of the index altogether for a file the base does
      // not have — one command for modified, added and deleted alike, HEAD's
      // presence not a question, the empty tree removing every entry.
      base_paths.push_back(f.path);
      if (!f.old_path.empty())
        base_paths.push_back(f.old_path);
      continue;
    }
    // An added file or submodule has no HEAD entry, and "git restore
    // --staged" restores from HEAD, which a repo without commits doesn't
    // have: its index entry is removed with "git rm --cached" instead, the
    // same result where HEAD exists. -f gets past the safety check for a
    // staged content that differs from both the worktree and HEAD; --cached
    // leaves the worktree alone; -q keeps git from printing a line per file.
    bool added = (f.status == FileStatus::kAdded ||
                  (f.status == FileStatus::kSubmodule && f.new_submodule)) &&
                 !head_paths.contains(f.path);
    auto& target = added ? added_paths : other_paths;
    target.push_back(f.path);
    if (!f.old_path.empty())
      target.push_back(f.old_path);
  }
  if (!unstage_base_.empty()) {
    if (base_paths.empty())
      return;
    RunChain(runner_,
             BuildGitPathCommands("restore", base_paths,
                                  {"--source=" + unstage_base_, "--staged"}),
             RefreshScope::kLocal);
    return;
  }
  if (added_paths.empty() && other_paths.empty())
    return;
  std::vector<GitPathCommand> cmds;
  if (!added_paths.empty()) {
    std::vector<std::string> flags = {"-q", "-f", "--cached"};
    // Since git 2.34, git rm leaves paths outside the sparse-checkout
    // definition alone unless given --sparse, which git restore doesn't
    // ask for: a file added there with "git add --sparse" couldn't be
    // unstaged. Earlier versions have neither the check nor the option.
    if (GitVersionAtLeast(2, 34))
      flags.emplace_back("--sparse");
    cmds = BuildGitPathCommands("rm", added_paths, flags);
  }
  if (!other_paths.empty()) {
    auto r = BuildGitPathCommands("restore", other_paths, {"--staged"});
    cmds.insert(cmds.end(), std::make_move_iterator(r.begin()),
                std::make_move_iterator(r.end()));
  }
  RunChain(runner_, std::move(cmds), RefreshScope::kLocal);
}

void SideList::RenderStagingMenuItems(bool is_unstaged, bool is_staged) {
  bool busy = runner_.IsCommandBusy();
  ImGui::Separator();
  if (is_unstaged) {
    if (ImGui::MenuItem("Stage to Commit", "Ctrl+T", false, !busy))
      StageSelected();
    bool plural = list_.GetSelectedPaths().size() > 1;
    if (ImGui::MenuItem(plural ? "Revert Changes" : "Revert Change", "Ctrl+J",
                        false, !busy))
      RevertSelected();
  }
  if (is_staged) {
    if (ImGui::MenuItem("Unstage from Commit", "Ctrl+U", false, !busy))
      UnstageSelected();
  }
}

void SideList::OnShowImageDiff(const std::string& old_ref,
                               const std::string& new_ref,
                               const std::string& path,
                               bool new_from_worktree) {
  delegate_.OnShowImageDiff(old_ref, new_ref, path, new_from_worktree);
}

void SideList::OnSearchTouchingPaths(const std::vector<std::string>& paths) {
  delegate_.OnSearchTouchingPaths(paths);
}

bool SideList::IsSubmoduleCheckedOut(const std::string& path) const {
  return delegate_.IsSubmoduleCheckedOut(path);
}

void SideList::OnOpenSubmoduleRequested(const std::string& path) {
  delegate_.OnOpenSubmoduleRequested(path);
}

bool SideList::IsFileDragEnabled() const {
  // A command in flight would move the files underneath the drag.
  return !runner_.IsCommandBusy();
}
