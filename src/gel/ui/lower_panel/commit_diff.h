// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_LOWER_PANEL_COMMIT_DIFF_H
#define GEL_UI_LOWER_PANEL_COMMIT_DIFF_H

#include <functional>
#include <string>

#include "gel/commands/merge_diff_mode.h"
#include "gel/ui/lower_panel/diff_content.h"
#include "gel/ui/lower_panel/file_list.h"
#include "gel/ui/lower_panel/lower_panel.h"
#include "gel/ui/overlay_toolbar.h"

class GitCmdRunner;
class GitDiff;
class GitLog;
class PersistentSettings;

// Lower panel: file list and colored diff output for the selected commit.
class CommitDiff : public LowerPanel::View,
                   public FileList::Delegate,
                   public DiffContent::Delegate {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    // Returns the index of the selected row in GitLog::GetCommits(),
    // or -1 if no real commit is selected (e.g. unstaged/staged changes).
    virtual int GetSelectedCommitIndex() const = 0;
    virtual void OnShowImageDiff(const std::string& old_ref,
                                 const std::string& new_ref,
                                 const std::string& path,
                                 bool new_from_worktree = false) = 0;
    virtual void SetPrimarySelection(const std::string& text) = 0;
    virtual void OnShowLineOrigin(const std::string& file,
                                  int line_number,
                                  int parent) = 0;
    virtual void OnRunGitGuiBlame(const std::string& file,
                                  int line_number,
                                  int parent) = 0;
    virtual bool IsUnstagedSelected() const = 0;
    virtual bool IsStagedSelected() const = 0;
    virtual void OnBlameSearchCancel() = 0;
    virtual void UpdateLinesOfContext(int ctx) = 0;
    // Re-runs the diff with |mode| if it differs from the current one.
    virtual void UpdateMergeDiffMode(MergeDiffMode mode) = 0;
    virtual void OnClearDiffPathFilterRequested() = 0;
    virtual void OnDiffRefreshRequested() = 0;
    virtual bool HasDiffPathFilter() const = 0;
    virtual void OnNavigateToCommit(const std::string& commit) = 0;
    // Stages |patch|, a "git apply --cached" patch built from the shown
    // unstaged diff.
    virtual void OnStageDiffPatch(std::string patch) = 0;
    // Unstages |patch|, a "git apply --cached --reverse" patch built from the
    // shown staged diff.
    virtual void OnUnstageDiffPatch(std::string patch) = 0;
    // See DiffContent::Delegate::IsGitCommandBusy().
    virtual bool IsGitCommandBusy() const = 0;
    // See FileList::Delegate::OnSearchTouchingPaths().
    virtual void OnSearchTouchingPaths(
        const std::vector<std::string>& paths) = 0;
    // See FileList::Delegate.
    virtual bool IsSubmoduleCheckedOut(const std::string& path) const = 0;
    virtual void OnOpenSubmoduleRequested(const std::string& path) = 0;
  };

  CommitDiff(Delegate& delegate,
             GitDiff& git_diff,
             GitLog& git_log,
             GitCmdRunner& runner,
             PersistentSettings& settings,
             FileList::ConfirmCallback on_confirm,
             std::function<void()> main_thread_busy);

  // Sets the term to highlight in the diff, for the next frames.
  void SetSearchTerm(const std::string& search_term);

  // LowerPanel::View implementation: the file list and the diff.
  void RenderSidePane(float width) final;
  void RenderMainPane(float width) final;
  void FinishFrame() final;

  // Resets the panel state (called when new diff data arrives).
  void Reset();

  // Scrolls the diff content to the top.
  void ScrollToTop();

  // Captures the diff scroll position so it can be restored after the diff is
  // re-run with different options (e.g. lines of context).
  void CaptureScrollAnchor();

  // Remembers the diff scroll position of the commit being left, and restores
  // the one remembered for a commit the user navigates back to.
  void SaveScrollPosition();
  void RestoreSavedScrollPosition(const std::string& commit,
                                  bool unstaged,
                                  bool staged);

  void CancelSearch();

  // The diff content's search bar: whether it is open, whether its input has
  // focus, and focusing it on the next Update().
  bool search_active() const { return diff_content_.search_active(); }
  bool search_input_active() const {
    return diff_content_.search_input_active();
  }
  void FocusSearch() { diff_content_.FocusSearch(); }

  // Scrolls to and highlights the given diff line.
  void HighlightLine(int line);

 private:
  // FileList::Delegate implementation
  int GetSelectedCommitIndex() const final;
  bool IsUnstagedSelected() const final;
  bool IsStagedSelected() const final;
  void OnShowImageDiff(const std::string& old_ref,
                       const std::string& new_ref,
                       const std::string& path,
                       bool new_from_worktree) final;
  void OnSearchTouchingPaths(const std::vector<std::string>& paths) final;
  bool IsSubmoduleCheckedOut(const std::string& path) const final;
  void OnOpenSubmoduleRequested(const std::string& path) final;

  // DiffContent::Delegate implementation
  void SetPrimarySelection(const std::string& text) final;
  void OnShowLineOrigin(const std::string& file,
                        int line_number,
                        int parent) final;
  void OnRunGitGuiBlame(const std::string& file,
                        int line_number,
                        int parent) final;
  void OnBlameSearchCancel() final;
  void OnNavigateToCommit(const std::string& commit) final;
  void OnStageDiffPatch(std::string patch) final;
  void OnUnstageDiffPatch(std::string patch) final;
  bool IsGitCommandBusy() const final;

  void RenderOverlayControls();

  // Returns true if the diff shows a merge commit.
  bool IsMergeShown() const;

  Delegate& delegate_;
  PersistentSettings& settings_;
  GitDiff& git_diff_;

  FileList file_list_;
  DiffContent diff_content_;

  std::string search_term_;

  OverlayToolbar overlay_;
};

#endif  // GEL_UI_LOWER_PANEL_COMMIT_DIFF_H
