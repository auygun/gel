// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_MAIN_WINDOW_H
#define GEL_UI_MAIN_WINDOW_H

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "base/command_line.h"
#include "gel/commands/git_diff.h"
#include "gel/commands/git_local_status.h"
#include "gel/commands/git_log.h"
#include "gel/git_repo.h"
#include "gel/persistent_settings.h"
#include "gel/ref_decorations.h"
#include "gel/ui/commit_search.h"
#include "gel/ui/commit_window.h"
#include "gel/ui/directory_browser.h"
#include "gel/ui/git_cmd_runner.h"
#include "gel/ui/git_console_window.h"
#include "gel/ui/graphics_delegate.h"
#include "gel/ui/help_modal.h"
#include "gel/ui/image_diff_viewer.h"
#include "gel/ui/lower_panel/blame_lookup.h"
#include "gel/ui/lower_panel/commit_diff.h"
#include "gel/ui/lower_panel/commit_size.h"
#include "gel/ui/lower_panel/commit_tree.h"
#include "gel/ui/lower_panel/lower_panel.h"
#include "gel/ui/popup_modal.h"
#include "gel/ui/settings_modal.h"
#include "gel/ui/style.h"
#include "gel/ui/title_bar.h"
#include "gel/ui/toolbar.h"
#include "gel/ui/upper_panel/commit_history.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/kaliber/platform/platform.h"
#include "third_party/kaliber/renderer/renderer_types.h"

// Owns all UI panels, git workers, and delegate logic for the main application
// window. Gel retains ownership of platform lifecycle, renderer, and ImGui
// backend; MainWindow handles everything inside the frame, and knows nothing of
// the renderer: what it needs of it, images included, goes through a
// GraphicsDelegate.
class MainWindow final : public CommitHistory::Delegate,
                         public CommitDiff::Delegate,
                         public CommitTree::Delegate,
                         public Toolbar::Delegate,
                         public TitleBar::Delegate,
                         public DirectoryBrowser::Delegate,
                         public HelpModal::Delegate,
                         public CommitWindow::Delegate {
 public:
  MainWindow(GraphicsDelegate& graphics_delegate,
             eng::Platform& platform,
             PersistentSettings& settings,
             std::function<void(bool)> on_busy_changed,
             std::function<void()> main_thread_busy);
  ~MainWindow();

  struct UpdateResult {
    std::optional<eng::RendererType> pending_renderer;
    std::optional<PendingFont> pending_font;
  };

  // One-time setup: parse command line, start workers.
  void Initialize(const CommandLine& command_line);

  // Per-frame: merge worker data and render UI. Call between NewFrame and Draw.
  UpdateResult Update(float delta_time, int mouse_busy_tasks);

  // Queues a modal popup to be shown on the next frame.
  void ShowPopup(std::string_view title,
                 std::string message,
                 bool exit_on_close = false);

  // Exits, but asks first while a command runs or a task is in progress, as
  // exiting then can leave the repository mid-operation. Used for Ctrl+Q, the
  // window's own close button, and the native window close.
  void RequestExit();

  // Sets the initial pending style so it is applied on the first frame.
  void SetPendingStyle(Style style, Layout layout, float font_scale);

  // CSD interactive state (move/resize in progress).
  void SetCSDInteractive(bool interactive) { csd_interactive_ = interactive; }

  // Clears the interactive flag and returns whether it was set.
  bool ConsumeCSDInteractive();

  // Platform focus events forwarded from Gel.
  void OnLostFocus();
  void OnGainedFocus();

  // Whether the window draws its own title bar: on Wayland compositors that
  // do not decorate windows (GNOME). Can change at any time.
  bool using_csd() const;
  bool IsWindowFocused() const { return window_focused_; }
  bool IsSettingsModalOpen() const;
  bool IsDirectoryBrowserOpen() const;

 private:
  GraphicsDelegate& graphics_delegate_;
  eng::Platform& platform_;
  PersistentSettings& settings_;
  std::function<void(bool)> on_busy_changed_;
  std::function<void()> main_thread_busy_;

  // Background workers that run git commands and parse output asynchronously.
  GitRepo git_repo_;
  GitLog git_log_;
  RefDecorations ref_decorations_;
  GitDiff git_diff_;
  GitLocalStatus git_status_;
  GitCmdRunner runner_;

  // UI panel classes that own rendering and state for their respective panels.
  CommitHistory commit_history_;
  CommitDiff commit_diff_;
  CommitSize commit_size_;
  CommitTree commit_tree_;
  // Lays out whichever of the views above is active.
  LowerPanel lower_panel_;
  Toolbar toolbar_;
  TitleBar title_bar_;
  SettingsModal settings_modal_;
  HelpModal help_modal_;
  GitConsoleWindow console_window_;
  CommitWindow commit_window_;
  std::vector<std::unique_ptr<ImageDiffViewer>> image_diff_viewers_;
  int next_image_diff_id_ = 0;

  BlameLookup blame_lookup_;
  CommitSearch commit_search_;

  PopupModal popup_modal_;
  DirectoryBrowser directory_browser_;

  std::optional<std::tuple<Style, Layout, float>> pending_style_;

  bool csd_interactive_ = false;
  bool window_focused_ = true;
  // Which title bar buttons the desktop shows, read once the title bar is
  // first drawn.
#if defined(OS_LINUX)
  bool csd_buttons_queried_ = false;
#endif
  bool show_minimize_button_ = true;
  bool show_maximize_button_ = true;

  std::vector<eng::Platform::FontInfo> fonts_;
  bool commit_search_busy_ = false;
  bool diff_stale_ = false;
  // Whether the tree view missed a reload while hidden.
  bool tree_stale_ = false;
  bool browsing_specific_ref_ = false;
  // Listed with --reverse, where finding the commits a reset leaves, which
  // walks from children to parents, takes a round per commit.
  bool reverse_order_ = false;
  // The commit a running "git reset" started by OnResetToCommitRequested()
  // moves HEAD to.
  std::string pending_reset_target_;
  // The revisions passed on the command line, shown in the window title.
  std::string revision_range_;
  std::string window_title_;
  std::string program_path_;

  void Refresh();
  // Re-runs the diff for the current selection. With |preserve_scroll| the
  // diff panel keeps showing the same content across the reload, for re-runs
  // that only change how the same diff is rendered (e.g. lines of context).
  void RerunDiff(bool preserve_scroll = false);
  // Whether the diff's last run was for the selected row.
  bool IsDiffForSelection() const;
  // The commit selected for the size view: empty for the local rows.
  std::string GetSelectedRealCommit() const;
  // The selection, for the tree view.
  CommitTree::Source GetTreeSource() const;
  // Shows the selection in the tree view.
  void UpdateTreeSource();
  // Reloads the tree view's listing for the local rows, after the working
  // tree or the index may have changed. A commit's tree can't change. While
  // the view is hidden, it reloads when shown again.
  void ReloadTreeSource();
  bool IsDiffViewActive() const;
  void SetRevisionRange(const std::vector<std::string>& revisions);
  void UpdateWindowTitle();
  void MergeWorkerData();
  void ApplyPendingStyle();
  void HandleKeyboardShortcuts();
  // Refreshes what a successful reset of HEAD to listed commit |commit|
  // changed, keeping the history.
  void OnResetToCommit(std::string commit);

  // CommitHistory::Delegate implementation
  void OnCommitSelected(const std::string& commit,
                        bool reselected,
                        bool from_history) final;
  void OnRevertAllRequested() final;
  void OnResetToCommitRequested(const std::string& mode,
                                const std::string& commit) final;
  // Also implements Toolbar::Delegate.
  void OnConfirmationRequested(std::string_view title,
                               std::string message,
                               std::function<void()> on_confirm) final;

  // CommitDiff::Delegate implementation
  int GetSelectedCommitIndex() const final;
  void OnShowImageDiff(const std::string& old_ref,
                       const std::string& new_ref,
                       const std::string& path,
                       bool new_from_worktree) final;
  void SetPrimarySelection(const std::string& text) final;
  void OnShowLineOrigin(const std::string& file,
                        int line_number,
                        int parent) final;
  void OnRunGitGuiBlame(const std::string& file,
                        int line_number,
                        int parent) final;
  bool IsUnstagedSelected() const final;
  bool IsStagedSelected() const final;
  void OnBlameSearchCancel() final;
  void UpdateLinesOfContext(int ctx) final;
  void UpdateMergeDiffMode(MergeDiffMode mode) final;
  void OnClearDiffPathFilterRequested() final;
  void OnDiffRefreshRequested() final;
  bool HasDiffPathFilter() const final;
  void OnNavigateToCommit(const std::string& commit) final;
  void OnStageDiffPatch(std::string patch) final;
  void OnUnstageDiffPatch(std::string patch) final;
  bool IsGitCommandBusy() const final;
  void OnSearchTouchingPaths(const std::vector<std::string>& paths) final;

  // CommitTree::Delegate and HelpModal::Delegate implementation
  // (SetPrimarySelection() above).
  void OnShowLineOrigin(const std::string& file,
                        const std::string& blob,
                        int line_number) final;
  void OnRunGitGuiBlame(const std::string& file, int line_number) final;
  // Also implement CommitDiff::Delegate and Toolbar::Delegate.
  bool IsSubmoduleCheckedOut(const std::string& path) const final;
  void OnOpenSubmoduleRequested(const std::string& path) final;

  // Toolbar::Delegate implementation (also implements
  // CommitHistory::Delegate's OnKeepDrawingRequested()).
  bool SelectCommitByHash(std::string_view query) final;
  int GetTotalRowCount() const final;
  int GetSelectedRowIndex() const final;
  void OnRefreshRequested() final;
  void OnSettingsRequested() final;
  void OnSearchRequested(int direction) final;
  void OnHelpRequested() final;
  bool HasLogPathFilter() const final;
  void OnClearPathFilterRequested() final;
  void OnLowerViewRequested(LowerView view) final;
  LowerView GetLowerView() const final;
  void OnBranchSwitchRequested(const std::string& branch) final;
  void OnConsoleWindowRequested() final;
  // RepoMenu::Delegate, also.
  void OnCommitWindowRequested() final;
  void OnKeepDrawingRequested() final;
  bool IsDiffSearchShown() const final;
  bool IsDiffSearchFocused() const final;
  void FocusDiffSearch() final;

  // TitleBar::Delegate implementation
  const std::string& GetWindowTitle() const final;
  bool IsWindowActive() const final;
  bool IsWindowMaximized() const final;
  bool ShowMinimizeButton() const final;
  bool ShowMaximizeButton() const final;
  void OnMinimizeRequested() final;
  void OnMaximizeToggleRequested() final;
  void OnCloseRequested() final;
  void OnMoveRequested() final;
  void OnWindowMenuRequested(int x, int y) final;

  // DirectoryBrowser::Delegate implementation
  void OnDirectorySelected(const std::filesystem::path& path) final;
  void OnCreateRepository(const std::filesystem::path& path) final;
  void OnBrowserDismissed() final;
};

#endif  // GEL_UI_MAIN_WINDOW_H
