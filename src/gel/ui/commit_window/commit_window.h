// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_COMMIT_WINDOW_COMMIT_WINDOW_H
#define GEL_UI_COMMIT_WINDOW_COMMIT_WINDOW_H

#include <functional>
#include <string>
#include <vector>

#include "gel/commands/git_diff.h"
#include "gel/commands/git_local_changes.h"
#include "gel/ui/commit_window/side_list.h"
#include "gel/ui/diff/diff_content.h"
#include "gel/ui/modules/overlay_toolbar.h"

class GitCmdRunner;
class GitDiff;
class GitRepo;
class PersistentSettings;

// A git-gui-style commit window: the unstaged and the staged files as two
// SideList panels stacked on the left, a diff preview of the selected file on
// the right, and the commit message with its button at the bottom. Staging and
// unstaging move files between the two lists; the preview runs a targeted
// "git diff" for the file selected.
class CommitWindow : public DiffContent::Delegate {
 public:
  // Inherits the file lists' delegate part, SideList::Delegate.
  class Delegate : public SideList::Delegate {
   public:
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
    // Shows an informational popup, e.g. refusing to enter amend mode.
    virtual void ShowInfoPopup(std::string title, std::string message) = 0;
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
  // nothing while it is closed. While amending, it also checks whether HEAD
  // has moved away from the amended commit (see CheckAmendHead()).
  void RefreshStatus();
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
  // Selects the first unstaged file and previews it, for the window opening
  // with no file selected yet (auto_select_pending_). The listing runs off
  // the main thread, so the pick waits for it: |listing_done| says the
  // listing just landed. An existing selection wins over the pick, and a
  // listing landing with no unstaged file drops the pick, rather than
  // leaving it armed for a file that may appear from outside the window
  // later.
  void AutoSelectFirstUnstaged(bool listing_done);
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

  // Enters amend mode, as git-gui's "Amend Last Commit" does: refuses while
  // a merge is in progress, then fetches HEAD, its parents and its message in
  // the background, and on landing points the staged side at the amended
  // commit's parent (see ApplyAmendBase()). Unticks itself when there is no
  // HEAD to amend.
  void StartAmend();
  // Fetches HEAD, its parents and its message off the main thread, for
  // StartAmend()'s reply.
  void FetchAmendInfo();
  // Points the staged listing, the preview's staged diff and the unstage
  // commands at |amend_base_|, and refreshes against it.
  void ApplyAmendBase();
  // Leaves amend mode: the lists and the preview go back to diffing the index
  // against HEAD. The message is left alone, for the untick to restore its
  // own; used by the untick and by HEAD moving away.
  void DropAmendMode();
  // Checks, while amending, whether HEAD has moved away from the amended
  // commit — a commit landing, the window's own or an outside one ends amend
  // mode, as git-gui's rescan ends it — and drops it when it has.
  void CheckAmendHead();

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

  // File drag and drop: the sections' bounds — min and max corner — kept
  // from the frames they were drawn in for the drop's hit test. The lists
  // own the drag itself; Update() reads it from them.
  ImVec2 unstaged_section_min_, unstaged_section_max_;
  ImVec2 staged_section_min_, staged_section_max_;

  // A drag ended on the lists, read by Update(): the files move to the
  // other section only when the release lands on it, the sections' bounds
  // hit-testing it, and the drop runs the same stage or unstage the
  // selection's menu items do.
  void DropDraggedFiles(const std::vector<std::string>& paths,
                        bool released,
                        bool unstaged);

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
  // The message typed before Amend was ticked, put back when it's unticked.
  std::string saved_message_;
  // The commit the staged side is diffed against while amending: the parent
  // of the commit being amended, or the empty tree for a root commit, instead
  // of HEAD. Empty when not amending. Set once the amend fetch lands, cleared
  // when amend is unticked or HEAD moves away.
  std::string amend_base_;
  // HEAD when amend was ticked on, to drop amend mode when HEAD moves away.
  std::string amend_head_;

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
  // Set when the window opens — by Open() or by the startup restore: the
  // first unstaged file is selected and previewed once the listing lands,
  // unless a file is selected by then, the window keeping its selection
  // across closing (AutoSelectFirstUnstaged()).
  bool auto_select_pending_ = false;
};

#endif  // GEL_UI_COMMIT_WINDOW_COMMIT_WINDOW_H
