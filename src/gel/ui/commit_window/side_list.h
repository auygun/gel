// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_COMMIT_WINDOW_SIDE_LIST_H
#define GEL_UI_COMMIT_WINDOW_SIDE_LIST_H

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "gel/commands/git_diff.h"
#include "gel/commands/git_local_changes.h"
#include "gel/ui/diff/file_list.h"

class GitCmdRunner;
class PersistentSettings;

// One side of the commit window's file lists — unstaged or staged. Adapts
// the local changes entries to FileList's source and serves as its delegate,
// reporting this side for the list's per-side menus and shortcuts, and
// staging the selection through the list's context menu, the window's
// shortcuts and drags between the two sections.
class SideList : public FileList::Delegate, public FileListSource {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    // Asks the user to confirm |message| before running |on_confirm|.
    virtual void OnConfirmationRequested(std::string_view title,
                                         std::string message,
                                         std::function<void()> on_confirm) = 0;
    virtual void OnShowImageDiff(const std::string& old_ref,
                                 const std::string& new_ref,
                                 const std::string& path,
                                 bool new_from_worktree = false) = 0;
    virtual void OnSearchTouchingPaths(
        const std::vector<std::string>& paths) = 0;
    virtual bool IsSubmoduleCheckedOut(const std::string& path) const = 0;
    virtual void OnOpenSubmoduleRequested(const std::string& path) = 0;
  };

  SideList(bool unstaged,
           Delegate& delegate,
           GitCmdRunner& runner,
           PersistentSettings& settings);

  // Replaces the entries with |change_entries| mapped to file entries.
  void Sync(const std::vector<LocalChangeEntry>& change_entries);

  // Sets the commit the index is restored from when unstaging, instead of
  // HEAD: the parent of the commit being amended, or the empty tree for a
  // root commit, while amending. Unstaging then takes the index entry back
  // to the base's version, and removes it from the index for a file the base
  // does not have, HEAD's presence not a question. Empty (the default)
  // unstages against HEAD, removing added files with "git rm --cached".
  void SetUnstageBase(std::string ref);
  void ClearUnstageBase() { unstage_base_.clear(); }

  const std::vector<FileEntry>& entries() const { return entries_; }
  FileList& list() { return list_; }

  // Stages the selected files into the index, reverts them in the working
  // tree, or takes them back out of the index, as the list's context menu
  // items, the window's Ctrl+T, Ctrl+J and Ctrl+U shortcuts, and drags
  // between the two sections run. Does nothing when no file is selected.
  void StageSelected();
  void RevertSelected();
  void UnstageSelected();

  // Stages |paths| into the index, or takes them back out of it, the same
  // as staging or unstaging the selection: what a drag dropped on the other
  // section runs. |paths| are relative to the top level.
  void StagePaths(const std::vector<std::string>& paths);
  void UnstagePaths(const std::vector<std::string>& paths);

 private:
  // FileListSource
  std::span<const FileEntry> GetFileList() const final;
  std::span<const std::string> GetDiffContent() const final { return {}; }

  // FileList::Delegate
  int GetSelectedCommitIndex() const final { return -1; }
  bool IsUnstagedSelected() const final { return unstaged_; }
  bool IsStagedSelected() const final { return !unstaged_; }
  std::string StagedOldRef() const final;
  void RenderStagingMenuItems(bool is_unstaged, bool is_staged) final;
  bool IsFileDragEnabled() const final;
  void OnShowImageDiff(const std::string& old_ref,
                       const std::string& new_ref,
                       const std::string& path,
                       bool new_from_worktree) final;
  void OnSearchTouchingPaths(const std::vector<std::string>& paths) final;
  bool IsSubmoduleCheckedOut(const std::string& path) const final;
  void OnOpenSubmoduleRequested(const std::string& path) final;

  bool unstaged_;
  Delegate& delegate_;
  GitCmdRunner& runner_;
  // Main thread: the commit unstaging restores the index from, empty against
  // HEAD. See SetUnstageBase().
  std::string unstage_base_;
  std::vector<FileEntry> entries_;
  FileList list_;
};

#endif  // GEL_UI_COMMIT_WINDOW_SIDE_LIST_H