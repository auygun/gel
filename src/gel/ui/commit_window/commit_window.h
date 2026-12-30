// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_COMMIT_WINDOW_COMMIT_WINDOW_H
#define GEL_UI_COMMIT_WINDOW_COMMIT_WINDOW_H

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "gel/commands/git_diff.h"
#include "gel/commands/git_local_changes.h"
#include "gel/ui/diff/diff_content.h"
#include "gel/ui/diff/file_list.h"
#include "gel/ui/modules/overlay_toolbar.h"

class GitCmdRunner;
class GitDiff;
class GitRepo;
class PersistentSettings;

// A git-gui-style commit window: the unstaged and the staged files as two
// FileList panels stacked on the left, a diff preview of the selected file on
// the right, and the commit message with its button at the bottom. Staging and
// unstaging move files between the two lists; the preview runs a targeted
// "git diff" for the file selected.
class CommitWindow : public DiffContent::Delegate {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    // Asks the user to confirm |message| before running |on_confirm|.
    virtual void OnConfirmationRequested(std::string_view title,
                                         std::string message,
                                         std::function<void()> on_confirm) = 0;
    // Forwarded from the diff preview's DiffContent.
    virtual void SetPrimarySelection(const std::string& text) = 0;
    virtual void OnShowLineOrigin(const std::string& file,
                                  int line_number,
                                  int parent) = 0;
    virtual void OnRunGitGuiBlame(const std::string& file,
                                  int line_number,
                                  int parent) = 0;
    virtual void OnBlameSearchCancel() = 0;
    virtual void OnNavigateToCommit(const std::string& commit) = 0;
    // Forwarded from the file lists' FileList::Delegate.
    virtual void OnShowImageDiff(const std::string& old_ref,
                                 const std::string& new_ref,
                                 const std::string& path,
                                 bool new_from_worktree = false) = 0;
    virtual void OnSearchTouchingPaths(
        const std::vector<std::string>& paths) = 0;
    virtual bool IsSubmoduleCheckedOut(const std::string& path) const = 0;
    virtual void OnOpenSubmoduleRequested(const std::string& path) = 0;
  };

  CommitWindow(Delegate& delegate,
               GitCmdRunner& runner,
               GitRepo& git_repo,
               PersistentSettings& settings,
               std::function<void(bool)> on_busy_changed,
               std::function<void()> main_thread_busy);
  ~CommitWindow() final;

  // Opens the window, prefilling the message from a merge or squash in
  // progress, if any.
  void Open();
  // Opens it if it's closed, closes it if it's open.
  void Toggle();
  bool IsOpen() const { return open_; }

  // Marks what the window shows stale: the file lists' local changes
  // listing and the preview's per-file diff. Both are rerun the next frame
  // the window is open. For when local changes or the ref may have moved
  // outside the window, as the main window's git commands do: a file that
  // keeps changes on both sides stays listed with unchanged entries after a
  // hunk is staged, so the listing alone does not say the preview is stale.
  // Update() returns early while the window is closed, so the marks are kept
  // and the reruns happen on the first frame after reopening, costing
  // nothing while it is closed.
  void RefreshStatus() {
    status_dirty_ = true;
    preview_stale_ = true;
  }
  // Limits the file lists' listing to |args|, as the main window's git
  // commands are limited when gel was started with a path filter.
  void SetStatusPathFilter(std::vector<std::string> args) {
    local_changes_.SetPathFilter(std::move(args));
  }
  void ClearStatusPathFilter() { local_changes_.ClearPathFilter(); }

  // Renders the window. Call once per frame; it merges the local changes
  // listing itself.
  void Update(bool window_focused);

 private:
  // One side of the file lists — unstaged or staged. Adapts the local
  // changes entries to FileList's source and serves as its delegate, reporting
  // this side for the list's per-side menus and shortcuts, and staging the
  // selection through the list's context menu and the window's shortcuts.
  class SideList : public FileList::Delegate, public FileListSource {
   public:
    SideList(bool unstaged,
             CommitWindow::Delegate& delegate,
             GitCmdRunner& runner,
             PersistentSettings& settings);

    // Replaces the entries with |change_entries| mapped to file entries.
    void Sync(const std::vector<LocalChangeEntry>& change_entries);

    const std::vector<FileEntry>& entries() const { return entries_; }
    FileList& list() { return list_; }

    // Stages the selected files into the index, reverts them in the working
    // tree, or takes them back out of the index, as the list's context menu
    // items and the window's Ctrl+T, Ctrl+J and Ctrl+U run. Does nothing
    // when no file is selected.
    void StageSelected();
    void RevertSelected();
    void UnstageSelected();

   private:
    // FileListSource
    std::span<const FileEntry> GetFileList() const final;
    std::span<const std::string> GetDiffContent() const final { return {}; }

    // FileList::Delegate
    int GetSelectedCommitIndex() const final { return -1; }
    bool IsUnstagedSelected() const final { return unstaged_; }
    bool IsStagedSelected() const final { return !unstaged_; }
    void RenderStagingMenuItems(bool is_unstaged, bool is_staged) final;
    void OnShowImageDiff(const std::string& old_ref,
                         const std::string& new_ref,
                         const std::string& path,
                         bool new_from_worktree) final;
    void OnSearchTouchingPaths(const std::vector<std::string>& paths) final;
    bool IsSubmoduleCheckedOut(const std::string& path) const final;
    void OnOpenSubmoduleRequested(const std::string& path) final;

    bool unstaged_;
    CommitWindow::Delegate& delegate_;
    GitCmdRunner& runner_;
    std::vector<FileEntry> entries_;
    FileList list_;
  };

  // DiffContent::Delegate implementation. The preview is always a local
  // change, so it reports itself as the unstaged or the staged diff.
  void SetPrimarySelection(const std::string& text) final;
  void OnShowLineOrigin(const std::string& file,
                        int line_number,
                        int parent) final;
  void OnRunGitGuiBlame(const std::string& file,
                        int line_number,
                        int parent) final;
  void OnBlameSearchCancel() final;
  void OnNavigateToCommit(const std::string& commit) final;
  bool IsUnstagedSelected() const final;
  bool IsStagedSelected() const final;
  void OnStageDiffPatch(std::string patch) final;
  void OnUnstageDiffPatch(std::string patch) final;
  // The preview is the one diff that stages and unstages through the context
  // menu: it reruns itself when a patch lands, as the RefreshStatus() mark
  // behind it does.
  bool CanStageDiff() const final { return true; }
  bool IsGitCommandBusy() const final;

  // Splits the local changes between the two lists, rebuilding a list only
  // when the entries it shows changed. Moves the preview to the next
  // surviving file — the first one after the file it shows, or the previous
  // one when nothing followed — and blanks it when no file is left.
  void SyncLists();
  // Rebuilds |side| over |entries|, keeping the selected file when it is
  // still listed.
  void ResyncSide(SideList& side, const std::vector<LocalChangeEntry>& entries);
  // Renders the one mini toolbar over the diff preview's top-right corner:
  // the list/tree toggle for both file sections, expand/collapse for their
  // trees, then the preview's own controls — a refresh button and the lines
  // of context. The refresh button reruns the local changes listing behind
  // both file lists and the preview's diff. |anchor| is the preview's
  // top-right, captured while it was the current window.
  void RenderDiffOverlay(ImVec2 anchor);
  // The unstaged list's header: its title and a hamburger menu at the row's
  // right end, holding Revert all and Stage all. Revert all confirms, then
  // reverts the whole working tree; it is left out with a path filter, as
  // the commit list's Revert All is.
  void RenderUnstagedHeader();
  // The staged list's header, its menu holding Unstage all.
  void RenderStagedHeader();
  // The commit message box, the Amend and Allow-empty boxes and the Commit
  // button, across the window's bottom. |width| is the available width.
  void RenderCommitSection(float width);
  // Points the preview at |path|, diffed against the working tree when
  // |unstaged|, and against the index otherwise.
  void ShowPreview(const std::string& path, bool unstaged);
  // Re-runs the preview's diff for the file it shows; does nothing when no
  // file is selected. With |preserve_scroll| the current position is captured
  // first, so a re-run with different options — the lines of context — keeps
  // the same code in view.
  void RerunPreview(bool preserve_scroll);

  Delegate& delegate_;
  GitCmdRunner& runner_;
  GitRepo& git_repo_;
  PersistentSettings& settings_;

  // The file lists' listing worker, over the local changes.
  GitLocalChanges local_changes_;
  // The preview's diff worker, declared before diff_content_, which renders
  // it. Its busy state drives the toolbar's spinner, as the main diff's does.
  GitDiff preview_diff_;
  DiffContent diff_content_;

  // The file lists, one per side, over the local changes listing.
  SideList unstaged_list_;
  SideList staged_list_;
  // The entries each list was last built from, so a list is rebuilt only when
  // its entries changed.
  std::vector<LocalChangeEntry> last_unstaged_;
  std::vector<LocalChangeEntry> last_staged_;

  // The file the preview shows and the side it was selected from.
  std::string preview_path_;
  bool preview_unstaged_ = true;
  // Set by RefreshStatus(): the preview's diff shows a state that has since
  // changed. Rerun on the next Update() while open.
  bool preview_stale_ = false;

  std::string message_;
  bool amend_ = false;
  // Adds --allow-empty, for committing without any changes to record.
  bool allow_empty_ = false;
  // The message typed before Amend was ticked, put back when it's unticked,
  // and the last commit's message Amend prefills with.
  std::string saved_message_;
  std::string amend_message_;

  // The mini toolbar over the diff preview's top-right corner.
  OverlayToolbar diff_overlay_;

  bool show_ = false;
  bool open_ = false;
  // Restores the open state from the settings on the first frame.
  bool restore_pending_ = true;
  // Keeps the window from taking focus as it reappears on startup.
  bool no_focus_on_appearing_ = false;
  // The file lists' listing needs a (re)run the next frame the window is
  // open. Set until then, so the run waits for the window instead of costing
  // a full status listing while it's closed.
  bool status_dirty_ = true;
  // The unstaged tree's share of the left panel's height, 0..1.
  float split_ratio_ = 0.5f;
};

#endif  // GEL_UI_COMMIT_WINDOW_COMMIT_WINDOW_H
