// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/main_window.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <utility>

#include "gel/git_version.h"
#include "gel/ui/utils.h"
#include "third_party/imgui/imgui/imgui_internal.h"
#include "third_party/kaliber/base/log.h"
#include "third_party/kaliber/base/thread_pool.h"

using namespace base;
using namespace eng;

namespace {

// Passed to the diff panel in place of the toolbar term when nothing should be
// highlighted. A named string, so the term is not copied per frame.
const std::string kEmptySearchTerm;

}  // namespace

MainWindow::MainWindow(GraphicsDelegate& graphics_delegate,
                       Platform& platform,
                       PersistentSettings& settings,
                       std::function<void(bool)> on_busy_changed,
                       std::function<void()> main_thread_busy)
    : graphics_delegate_(graphics_delegate),
      platform_(platform),
      settings_(settings),
      on_busy_changed_(std::move(on_busy_changed)),
      main_thread_busy_(std::move(main_thread_busy)),
      git_log_([this](bool b) { on_busy_changed_(b); }),
      ref_decorations_([this](bool b) { on_busy_changed_(b); }),
      git_diff_([this](bool b) { on_busy_changed_(b); }),
      git_status_([this](bool b) { on_busy_changed_(b); }),
      runner_(
          git_repo_,
          [this](bool b) { on_busy_changed_(b); },
          [this](bool success, RefreshScope scope) {
            // Used only once a reset completed, which comes as kReset.
            if (!success || scope != RefreshScope::kReset)
              pending_reset_target_.clear();
            if (!success) {
              toolbar_.UpdateHeadStatus();
              if (!browsing_specific_ref_)
                git_status_.Run();
              commit_window_.RefreshStatus();
            } else if (scope == RefreshScope::kLocal) {
              if (!browsing_specific_ref_)
                git_status_.Run();
              commit_window_.RefreshStatus();
              RerunDiff();
              ReloadTreeSource();
            } else if (scope == RefreshScope::kReset) {
              OnResetToCommit(std::exchange(pending_reset_target_, {}));
            } else if (scope == RefreshScope::kRefs &&
                       !browsing_specific_ref_) {
              // The history of HEAD and the working tree are unchanged;
              // only the labels need reloading. When browsing specific refs
              // (e.g. "gel <branch>" or "gel a..b") the moved ref may change
              // which commits are listed, so refresh fully instead.
              ref_decorations_.Run();
              // Rebuilds the toolbar's local branch list.
              toolbar_.UpdateHeadStatus();
            } else {
              Refresh();
            }
          },
          [this](const std::string& error,
                 const std::string& cmd_name,
                 bool show_popup) -> bool {
            if (show_popup)
              ShowPopup(cmd_name + " failed",
                        error.empty() ? "Command failed." : error);
            return false;
          }),
      commit_history_(
          *this,
          git_log_,
          ref_decorations_,
          runner_,
          git_repo_,
          settings_,
          [this](const std::string& b) { OnBranchSwitchRequested(b); }),
      commit_diff_(
          *this,
          git_diff_,
          git_log_,
          runner_,
          settings_,
          [this](const std::string& title,
                 const std::string& message,
                 std::function<void()> on_confirm) {
            popup_modal_.ShowConfirmation(title, message,
                                          std::move(on_confirm));
          },
          main_thread_busy_),
      commit_size_(settings_, [this](bool b) { on_busy_changed_(b); }),
      commit_tree_(
          *this,
          graphics_delegate_,
          git_repo_,
          settings_,
          [this](bool b) { on_busy_changed_(b); },
          main_thread_busy_),
      lower_panel_(settings_),
      toolbar_(*this, runner_, git_repo_, ref_decorations_, settings_),
      title_bar_(*this),
      settings_modal_(graphics_delegate_),
      help_modal_(*this),
      console_window_(runner_,
                      settings_,
                      [this](const std::string& title,
                             const std::string& message,
                             std::function<void()> on_confirm) {
                        popup_modal_.ShowConfirmation(title, message,
                                                      std::move(on_confirm));
                      }),
      commit_window_(
          *this,
          runner_,
          git_repo_,
          settings_,
          [this](bool b) { on_busy_changed_(b); },
          main_thread_busy_),
      blame_lookup_(
          commit_history_,
          commit_diff_,
          git_diff_,
          git_log_,
          git_repo_,
          [this](bool b) { on_busy_changed_(b); },
          [this](const std::string& title, std::string message) {
            ShowPopup(title, std::move(message));
          }),
      commit_search_(git_log_,
                     ref_decorations_,
                     [this](bool b) { on_busy_changed_(b); }),
      popup_modal_([this]() { platform_.Exit(); }),
      directory_browser_(*this) {
  // A line found by a blame lookup is shown in the tree view's file while it
  // is active, rather than in the diff.
  blame_lookup_.set_show_line_callback(
      [this](const std::string& file, int line) {
        if (settings_.lower_view != LowerView::kTree)
          return false;
        UpdateTreeSource();
        commit_tree_.ShowFileLine(file, line);
        return true;
      });
}

MainWindow::~MainWindow() = default;

bool MainWindow::ConsumeCSDInteractive() {
  bool was = csd_interactive_;
  csd_interactive_ = false;
  return was;
}

bool MainWindow::IsSettingsModalOpen() const {
  return settings_modal_.IsOpen();
}

bool MainWindow::IsDirectoryBrowserOpen() const {
  return directory_browser_.IsOpen();
}

void MainWindow::ShowPopup(std::string_view title,
                           std::string message,
                           bool exit_on_close) {
  popup_modal_.ShowMessage(title, std::move(message), exit_on_close);
}

void MainWindow::SetPendingStyle(Style style, Layout layout, float font_scale) {
  pending_style_ = std::make_tuple(style, layout, font_scale);
}

bool MainWindow::using_csd() const {
#if defined(OS_LINUX)
  return platform_.UsesClientDecorations();
#else
  return false;
#endif
}

void MainWindow::OnLostFocus() {
  // When CSD move/resize hands control to the window manager, the WM may
  // report a transient focus loss. Suppress it so the title bar text doesn't
  // flash to the disabled color during the drag.
  if (ConsumeCSDInteractive())
    return;
  window_focused_ = false;
}

void MainWindow::OnGainedFocus() {
  csd_interactive_ = false;
  window_focused_ = true;
}

void MainWindow::Initialize(const CommandLine& command_line) {
  // Absolute, to start new windows in other directories (submodules, or after
  // switching repository) when started with a relative path. Left alone when
  // found in PATH.
  program_path_ = command_line.program();
  if (std::filesystem::path(program_path_).has_parent_path()) {
    std::error_code ec;
    auto abs = std::filesystem::absolute(program_path_, ec);
    if (!ec)
      program_path_ = abs.string();
  }
  SetPendingStyle(settings_.style, settings_.layout, settings_.font_scale);
  // Before the first command that depends on it, e.g. staging many files.
  DetectGitVersion();

  // Skip gel-specific switches and any git log switches that would change the
  // output format and break GitLog's field parsing.
  auto extra_args = command_line.BuildArgList(
      {'p', 'u', 'U', 'c', 'X', 'L', 'z'},
      {// Commit format.
       "pretty", "format", "oneline", "color", "no-color", "graph",
       "abbrev-commit", "encoding", "line-prefix", "log-size", "show-signature",
       "null", "NUL", "output",
       // Conflicts with --parents.
       "children",
       // Diff output.
       "patch", "no-patch", "unified", "raw", "binary", "patch-with-raw",
       "patch-with-stat", "diff-merges", "cc", "dd", "remerge-diff",
       // Diff summaries.
       "stat", "stat-width", "stat-name-width", "stat-graph-width",
       "stat-count", "shortstat", "numstat", "dirstat", "dirstat-by-file",
       "cumulative", "compact-summary", "summary", "check", "name-only",
       "name-status"});
  git_log_.SetExtraArgs(extra_args);

  // Forward args that git-diff-tree also accepts.
  std::vector<std::string> diff_args;
  for (auto& arg : extra_args) {
    if (arg.starts_with("--date="))
      diff_args.push_back(arg);
  }
  if (!diff_args.empty())
    git_diff_.SetExtraArgs(std::move(diff_args));

  auto& path_filter = command_line.GetPathFilter();
  if (!path_filter.empty()) {
    git_log_.SetPathFilter(path_filter);
    git_diff_.SetPathFilter(path_filter);
    git_status_.SetPathFilter(path_filter);
    commit_window_.SetStatusPathFilter(path_filter);
  }

  SetRevisionRange(command_line.GetArgs());
  UpdateWindowTitle();

  // When a branch/commit/tag is passed as a positional argument, we are
  // browsing a specific ref rather than HEAD. Staged/Unstaged rows relate
  // to the current working tree (HEAD) and should not be shown.
  browsing_specific_ref_ = !command_line.GetArgs().empty();
  reverse_order_ = command_line.HasSwitch("reverse");

  git_diff_.SetLinesOfContext(settings_.context_lines);
  git_diff_.SetMergeDiffMode(settings_.merge_diff_mode);
  git_diff_.SetGitRepo(git_repo_);
  git_repo_.Init([this](bool found) {
    UpdateWindowTitle();
    if (found) {
      Refresh();
    } else {
      directory_browser_.Open();
    }
  });
}

void MainWindow::Refresh() {
  commit_history_.ClearResetTarget();
  commit_search_.Cancel();
  commit_history_.ClearSelectionHistory();
  git_log_.Run();
  ref_decorations_.Run();
  if (!browsing_specific_ref_)
    git_status_.Run();
  commit_window_.RefreshStatus();
  // For real commits the diff self-heal in MergeWorkerData() will detect the
  // selection/diff mismatch and re-trigger automatically. Synthetic rows
  // (unstaged/staged) keep the same identity across refreshes, so the
  // self-heal sees no mismatch — force a rerun here.
  if (commit_history_.IsUnstagedSelected() ||
      commit_history_.IsStagedSelected())
    RerunDiff();
  ReloadTreeSource();
  runner_.UpdateTaskState();
  toolbar_.UpdateHeadStatus();
}

void MainWindow::RerunDiff(bool preserve_scroll) {
  if (!IsDiffViewActive()) {
    diff_stale_ = true;
    return;
  }
  if (commit_history_.GetSelectedRowIndex() == -1)
    return;
  if (preserve_scroll)
    commit_diff_.CaptureScrollAnchor();
  git_diff_.SetExtMappings(settings_.ext_mappings);
  if (commit_history_.IsUnstagedSelected())
    git_diff_.RunUnstaged();
  else if (commit_history_.IsStagedSelected())
    git_diff_.RunStaged();
  else
    git_diff_.RunTree({commit_history_.GetSelectedCommit()});
}

bool MainWindow::IsDiffViewActive() const {
  return settings_.lower_view == LowerView::kDiff;
}

std::string MainWindow::GetSelectedRealCommit() const {
  int idx = commit_history_.GetSelectedCommitIndex();
  if (idx < 0)
    return {};
  auto commits = git_log_.GetCommits();
  return idx < static_cast<int>(commits.size()) ? commits[idx].commit
                                                : std::string();
}

CommitTree::Source MainWindow::GetTreeSource() const {
  CommitTree::Source source;
  source.unstaged = commit_history_.IsUnstagedSelected();
  source.staged = commit_history_.IsStagedSelected();
  // The selected hash rather than a lookup in the loaded history, which is
  // empty while the history reloads.
  if (!source.unstaged && !source.staged)
    source.commit = commit_history_.GetSelectedCommit();
  return source;
}

void MainWindow::UpdateTreeSource() {
  // Loaded only while shown. Switching to the view loads the selection.
  if (settings_.lower_view == LowerView::kTree)
    commit_tree_.SetSource(GetTreeSource(), std::exchange(tree_stale_, false));
}

void MainWindow::ReloadTreeSource() {
  CommitTree::Source source = GetTreeSource();
  if (!source.unstaged && !source.staged)
    return;
  if (settings_.lower_view == LowerView::kTree)
    commit_tree_.SetSource(source, true);
  else
    tree_stale_ = true;
}

bool MainWindow::IsDiffForSelection() const {
  return git_diff_.GetLastRunCommitHash() ==
             commit_history_.GetSelectedCommit() &&
         git_diff_.IsLastRunUnstaged() ==
             commit_history_.IsUnstagedSelected() &&
         git_diff_.IsLastRunStaged() == commit_history_.IsStagedSelected();
}

void MainWindow::SetRevisionRange(const std::vector<std::string>& revisions) {
  revision_range_.clear();
  for (auto& arg : revisions) {
    if (!revision_range_.empty())
      revision_range_ += ' ';
    revision_range_ += arg;
  }
}

void MainWindow::UpdateWindowTitle() {
  auto name = [](const std::filesystem::path& dir) {
    return dir.has_filename() ? dir.filename().string() : dir.string();
  };
  // The name of the repository's top level, or of the current directory until
  // the top level is known. A submodule is followed by the names of the
  // repositories it is in, outermost first, to tell it from the same
  // submodule in other repositories, e.g. "dlg (gel/freetype)".
  std::filesystem::path dir = git_repo_.toplevel();
  if (dir.empty())
    dir = std::filesystem::current_path();
  window_title_ = name(dir);
  auto& superprojects = git_repo_.superprojects();
  if (!superprojects.empty()) {
    window_title_ += " (";
    for (auto it = superprojects.rbegin(); it != superprojects.rend(); ++it) {
      if (it != superprojects.rbegin())
        window_title_ += '/';
      window_title_ += name(*it);
    }
    window_title_ += ')';
  }
  if (!revision_range_.empty())
    window_title_ += ": " + revision_range_;
  window_title_ += " - gel";
  platform_.SetWindowTitle(window_title_);
}

void MainWindow::MergeWorkerData() {
  // Merge any new data from the background git workers into the main-thread
  // buffers.
  git_log_.Update();
  ref_decorations_.Update();
  if (git_log_.DidClear()) {
    // Refresh() cleared the reset target, but a reset that completed before
    // the history was cleared set a new one, found by position in the old
    // history. The new one may still list the commits it doesn't reach.
    commit_history_.RestartResetTarget();
    commit_search_.OnCommitsCleared();
    commit_history_.ResetGraph();
    commit_history_.ScrollToSelected();
    commit_history_.SetInfoMessage({});
  }

  {
    std::string error;
    if (git_log_.GetError(error))
      ShowPopup("Error", error.empty() ? "git log failed." : error);
  }

  {
    std::string info;
    if (git_log_.GetInfoMessage(info))
      commit_history_.SetInfoMessage(std::move(info));
  }

  git_diff_.Update();
  if (git_diff_.DidClear()) {
    commit_diff_.Reset();
    blame_lookup_.OnDiffCleared();
  }

  // Self-heal the diff panel on every frame by comparing GitDiff's last run
  // state against the current selection.
  if (!IsDiffForSelection())
    RerunDiff();

  blame_lookup_.PollBlame();
  blame_lookup_.ScanDiffContent();

  // Process local-changes check result from the background thread.
  if (git_status_.Update()) {
    commit_history_.HandleLocalStatusUpdate(git_status_.has_unstaged(),
                                            git_status_.has_staged());
  }

  runner_.Update();

  // Select the first real commit once it arrives.
  commit_history_.AutoSelectFirst();
}

MainWindow::UpdateResult MainWindow::Update(float delta_time,
                                            int mouse_busy_tasks) {
  MergeWorkerData();
  ApplyPendingStyle();

#if defined(OS_LINUX)
  // Read the desktop's title bar layout once there is a title bar to draw: it
  // runs a command.
  if (!csd_buttons_queried_ && using_csd()) {
    csd_buttons_queried_ = true;
    auto vis = platform_.GetCSDButtonVisibility();
    show_minimize_button_ = vis.minimize;
    show_maximize_button_ = vis.maximize;
  }
#endif

  if (!popup_modal_.IsVisible())
    HandleKeyboardShortcuts();

  // Full-window ImGui frame with no decoration or background, below the
  // title bar when the window draws its own.
  const ImGuiViewport* viewport = ImGui::GetMainViewport();
  ImVec2 frame_pos = viewport->WorkPos;
  ImVec2 frame_size = viewport->WorkSize;
  if (using_csd()) {
    title_bar_.Update();
    float title_height = TitleBar::GetHeight();
    frame_pos.y += title_height;
    frame_size.y = std::max(0.0f, frame_size.y - title_height);
  }
  ImGui::SetNextWindowPos(frame_pos);
  ImGui::SetNextWindowSize(frame_size);

  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  bool gel_open = ImGui::Begin(
      "Gel", nullptr,
      ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
          ImGuiWindowFlags_NoSavedSettings |
          ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar |
          ImGuiWindowFlags_NoBringToFrontOnFocus);
  ImGui::PopStyleVar();

  bool hide_cursor = !window_focused_;
  if (hide_cursor) {
    ImVec4 c = ImGui::GetStyleColorVec4(ImGuiCol_InputTextCursor);
    c.w = 0.0f;
    ImGui::PushStyleColor(ImGuiCol_InputTextCursor, c);
  }

  UpdateResult result;

  if (gel_open) {
    {
      // Last frame's search state, so the rows drawn this frame and the
      // query being searched agree.
      commit_search_.SetQuery(toolbar_.search_term(), toolbar_.search_mode(),
                              settings_.search_options, settings_.search_regex);
      commit_search_.SetVisibleRange(commit_history_.visible_first(),
                                     commit_history_.visible_last());
      bool still_searching = commit_search_.Update();
      if (commit_search_.needs_frames())
        main_thread_busy_();
      std::string search_error;
      if (commit_search_.ConsumeError(search_error))
        ShowPopup("Search failed", std::move(search_error));
      int search_result = commit_search_.ConsumeResult();
      if (search_result >= 0) {
        if (commit_search_busy_) {
          commit_search_busy_ = false;
          on_busy_changed_(false);
        }
        int row = search_result + commit_history_.SyntheticRows();
        commit_history_.SelectCommit(row);
        commit_history_.ScrollToSelected();
      } else if (commit_search_busy_ && !still_searching) {
        commit_search_busy_ = false;
        on_busy_changed_(false);
      }
    }
    SearchBar::MatchState search_matches{
        commit_search_.MatchRank(commit_history_.GetSelectedCommitIndex()),
        commit_search_.match_count(), commit_search_.search_complete()};
    toolbar_.Update(search_matches, commit_search_.progress());
    commit_history_.Update(
        [this](int ci) { return commit_search_.GetRowState(ci); });
    if (settings_.lower_view == LowerView::kSize) {
      commit_size_.Update();
      lower_panel_.Update(commit_size_);
    } else if (settings_.lower_view == LowerView::kTree) {
      commit_tree_.Update();
      lower_panel_.Update(commit_tree_);
    } else {
      // Only Containing matches the commit message, which is where the diff
      // panel highlights the term. The other modes match the changes, so
      // they highlight nothing there.
      bool containing = toolbar_.search_mode() == CommitSearchMode::kContaining;
      commit_diff_.SetSearchTerm(containing ? toolbar_.search_term()
                                            : kEmptySearchTerm);
      lower_panel_.Update(commit_diff_);
    }

    popup_modal_.Render(window_focused_);
    directory_browser_.Update(window_focused_);

    auto settings_result = settings_modal_.Update(settings_, window_focused_);
    if (settings_result.pending_style)
      pending_style_ = settings_result.pending_style;
    if (settings_result.pending_renderer)
      result.pending_renderer = settings_result.pending_renderer;
    if (settings_result.pending_font)
      result.pending_font = settings_result.pending_font;

    help_modal_.Update(window_focused_);
    console_window_.Update(window_focused_);

    commit_window_.Update(window_focused_);

    std::erase_if(image_diff_viewers_,
                  [](const auto& v) { return !v->IsOpen(); });
    for (auto& viewer : image_diff_viewers_)
      viewer->Update(window_focused_);
  }
  if (hide_cursor)
    ImGui::PopStyleColor();
  ImGui::End();

  if (mouse_busy_tasks > 0)
    DrawMouseSpinner();

#if 0
  ImGui::ShowDemoWindow();
#endif

  return result;
}

void MainWindow::ApplyPendingStyle() {
  if (!pending_style_)
    return;
  auto [style, layout, scale] = *pending_style_;
  ImGui::GetStyle() = ImGuiStyle();
  ApplyStyle(style, layout, platform_.IsDarkMode());
  graphics_delegate_.SetBackgroundColor(
      ImGui::GetStyle().Colors[ImGuiCol_WindowBg]);
  float dpi_scale = platform_.GetDeviceScaleFactor();
  ImGui::GetStyle().FontScaleMain = scale;
  ImGui::GetStyle().FontScaleDpi = dpi_scale;
  ImGui::GetStyle().ScaleAllSizes(dpi_scale);
  pending_style_.reset();
}

void MainWindow::HandleKeyboardShortcuts() {
  if (ImGui::GetIO().KeyCtrl && !settings_modal_.IsOpen() &&
      (ImGui::IsKeyPressed(ImGuiKey_Equal) ||
       ImGui::IsKeyPressed(ImGuiKey_Minus) ||
       ImGui::IsKeyPressed(ImGuiKey_KeypadAdd) ||
       ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract))) {
    float step = (ImGui::IsKeyPressed(ImGuiKey_Equal) ||
                  ImGui::IsKeyPressed(ImGuiKey_KeypadAdd))
                     ? 0.05f
                     : -0.05f;
    settings_.font_scale = std::round(settings_.font_scale / 0.05f) * 0.05f;
    settings_.font_scale = std::clamp(settings_.font_scale + step, 0.5f, 2.0f);
    settings_.Save();
    pending_style_ = std::make_tuple(settings_.style, settings_.layout,
                                     settings_.font_scale);
  }

  if (ImGui::GetIO().KeyCtrl && !settings_modal_.IsOpen() &&
      (ImGui::IsKeyPressed(ImGuiKey_0) ||
       ImGui::IsKeyPressed(ImGuiKey_Keypad0))) {
    settings_.font_scale = 1.0f;
    settings_.Save();
    pending_style_ = std::make_tuple(settings_.style, settings_.layout,
                                     settings_.font_scale);
  }

  if (ImGui::GetIO().KeyCtrl && !settings_modal_.IsOpen() &&
      ImGui::IsKeyPressed(ImGuiKey_B))
    commit_window_.Toggle();

  if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Q))
    RequestExit();
}

void MainWindow::RequestExit() {
  // Exiting while a command runs or a task (rebase, cherry-pick, merge,
  // revert) is in progress can leave the repository mid-operation, so ask
  // before going through with it.
  if (runner_.IsBusy()) {
    popup_modal_.ShowConfirmation(
        "Exit?",
        "\"git " + runner_.command_name() +
            "\" is running. Exiting may leave the repository "
            "mid-operation. Exit anyway?",
        [this] { platform_.Exit(); });
  } else {
    platform_.Exit();
  }
}

// -- CommitHistory::Delegate --------------------------------------------------

void MainWindow::OnCommitSelected(const std::string& commit,
                                  bool reselected,
                                  bool from_history) {
  blame_lookup_.OnCommitChanged(commit, reselected);
  commit_search_.Cancel();
  platform_.SetPrimarySelection(commit.c_str());
  toolbar_.SetCommitInput(commit);
  if (settings_.lower_view == LowerView::kSize)
    commit_size_.SetCommit(commit);
  UpdateTreeSource();
  if (reselected) {
    commit_diff_.ScrollToTop();
    return;
  }

  // Remember where the diff being left was scrolled to, so navigating the
  // selection history back to it returns to the same place.
  commit_diff_.SaveScrollPosition();
  if (from_history) {
    commit_diff_.RestoreSavedScrollPosition(
        commit, commit_history_.IsUnstagedSelected(),
        commit_history_.IsStagedSelected());
  }
}

void MainWindow::OnRevertAllRequested() {
  // Reverts the paths rather than the files the diff lists, which is only
  // loaded in the diff view, so it can still list the files of the previously
  // selected commit, or only some of the unstaged ones while it loads. Both
  // commands take the whole working tree, so no list of thousands of paths
  // exceeds the command line's length limit.
  // Not offered with a path filter (see CommitHistory), which these commands
  // would have to be limited to.
  if (git_status_.HasPathFilter())
    return;
  bool tracked = git_status_.has_tracked_unstaged();
  bool untracked = git_status_.has_untracked();
  if (!tracked && !untracked)
    return;
  popup_modal_.ShowConfirmation(
      "Revert Changes?", "Revert all unstaged changes? They will be lost.",
      [this, tracked, untracked]() {
        auto args = [](std::vector<std::string> cmd) {
          cmd.insert(cmd.end(), {"--", "."});
          return cmd;
        };
        // git checkout fails, changing nothing, if there are no tracked
        // files under a pathspec, so it runs only when there are tracked
        // files to revert, and first, so that its failure doesn't leave the
        // untracked files deleted.
        if (tracked) {
          if (runner_.Run(args({"checkout"}), RefreshScope::kLocal) &&
              untracked)
            runner_.RunNext(args({"clean", "-f"}));
        } else {
          runner_.Run(args({"clean", "-f"}), RefreshScope::kLocal);
        }
      });
}

void MainWindow::OnResetToCommitRequested(const std::string& mode,
                                          const std::string& commit) {
  // When browsing specific refs, which commits are listed may not change with
  // HEAD, so the history is reloaded as after any other command. So it is in
  // reverse order, where finding the commits to draw disabled would take very
  // long in a huge history.
  if (browsing_specific_ref_ || reverse_order_) {
    runner_.Run({"reset", mode, commit});
    return;
  }
  if (runner_.Run({"reset", mode, commit}, RefreshScope::kReset))
    pending_reset_target_ = commit;
}

void MainWindow::OnResetToCommit(std::string commit) {
  // The history isn't reloaded: the commits a reload would drop are drawn
  // disabled instead, until the user refreshes.
  commit_history_.SetResetTarget(std::move(commit));
  git_status_.Run();
  commit_window_.RefreshStatus();
  // The checked-out branch's label moves to the commit.
  ref_decorations_.Run();
  // The synthetic rows keep their identity, so the diff self-heal won't
  // rerun their diff.
  if (commit_history_.IsUnstagedSelected() ||
      commit_history_.IsStagedSelected())
    RerunDiff();
  ReloadTreeSource();
  runner_.UpdateTaskState();
  toolbar_.UpdateHeadStatus();
}

void MainWindow::OnConfirmationRequested(std::string_view title,
                                         std::string message,
                                         std::function<void()> on_confirm) {
  popup_modal_.ShowConfirmation(title, std::move(message),
                                std::move(on_confirm));
}

// -- CommitDiff::Delegate -----------------------------------------------------

int MainWindow::GetSelectedCommitIndex() const {
  return commit_history_.GetSelectedCommitIndex();
}

void MainWindow::OnShowImageDiff(const std::string& old_ref,
                                 const std::string& new_ref,
                                 const std::string& path,
                                 bool new_from_worktree) {
  image_diff_viewers_.push_back(std::make_unique<ImageDiffViewer>(
      next_image_diff_id_++, git_repo_.toplevel(), old_ref, new_ref, path,
      new_from_worktree, graphics_delegate_,
      [this](bool b) { on_busy_changed_(b); }));
}

void MainWindow::SetPrimarySelection(const std::string& text) {
  platform_.SetPrimarySelection(text.c_str());
}

bool MainWindow::IsUnstagedSelected() const {
  return commit_history_.IsUnstagedSelected();
}

bool MainWindow::IsStagedSelected() const {
  return commit_history_.IsStagedSelected();
}

void MainWindow::OnBlameSearchCancel() {
  blame_lookup_.Cancel();
}

void MainWindow::OnNavigateToCommit(const std::string& commit) {
  SelectCommitByHash(commit);
}

void MainWindow::OnStageDiffPatch(std::string patch) {
  // Keep the view where it is across the diff's rerun once the changes are
  // staged. --unidiff-zero takes the context-free hunks a zero-context diff
  // produces, and --whitespace=nowarn skips the patch's own whitespace
  // errors, as git-gui does.
  commit_diff_.CaptureScrollAnchor();
  runner_.Run({"apply", "--cached", "--whitespace=nowarn", "--unidiff-zero"},
              RefreshScope::kLocal, {}, {}, std::move(patch));
}

void MainWindow::OnUnstageDiffPatch(std::string patch) {
  // Reverses the staged changes back out of the index, keeping the view where
  // it is across the diff's rerun. The flags match the staging's; --reverse
  // turns the patch built from the staged diff into the index change that
  // undoes it.
  commit_diff_.CaptureScrollAnchor();
  runner_.Run({"apply", "--cached", "--reverse", "--whitespace=nowarn",
               "--unidiff-zero"},
              RefreshScope::kLocal, {}, {}, std::move(patch));
}

bool MainWindow::IsGitCommandBusy() const {
  return runner_.IsCommandBusy();
}

void MainWindow::OnRunGitGuiBlame(const std::string& file,
                                  int line_number,
                                  int parent) {
  runner_.Spawn({"gui", "blame", "--line=" + std::to_string(line_number),
                 blame_lookup_.GetRevision(parent), file});
}

void MainWindow::OnShowLineOrigin(const std::string& file,
                                  int line_number,
                                  int parent) {
  blame_lookup_.ShowLineOrigin(file, line_number, parent);
}

// -- CommitTree::Delegate -----------------------------------------------------

void MainWindow::OnShowLineOrigin(const std::string& file,
                                  const std::string& blob,
                                  int line_number) {
  // The file as the tree shows it. Lines changed in the working tree or the
  // index are reported as not committed yet.
  if (commit_history_.IsStagedSelected())
    blame_lookup_.ShowStagedLineOrigin(blob, file, line_number);
  else if (commit_history_.IsUnstagedSelected())
    blame_lookup_.ShowLineOriginAt({}, file, line_number);
  else
    blame_lookup_.ShowLineOriginAt(blame_lookup_.GetRevision(0), file,
                                   line_number);
}

void MainWindow::OnRunGitGuiBlame(const std::string& file, int line_number) {
  std::vector<std::string> args = {"gui", "blame",
                                   "--line=" + std::to_string(line_number)};
  // Without a revision, git gui blames the file in the working tree.
  if (!commit_history_.IsUnstagedSelected())
    args.push_back(blame_lookup_.GetRevision(0));
  args.push_back(file);
  runner_.Spawn(std::move(args));
}

bool MainWindow::IsSubmoduleCheckedOut(const std::string& path) const {
  // A submodule not checked out has an empty directory, or none, in which git
  // would find this repository instead.
  std::error_code ec;
  return std::filesystem::exists(
      WorkTreePath(git_repo_.toplevel(), path) / ".git", ec);
}

void MainWindow::OnOpenSubmoduleRequested(const std::string& path) {
  Exec proc;
  proc.Start({program_path_}, false,
             WorkTreePath(git_repo_.toplevel(), path).string());
  proc.Detach();
}

// -- Toolbar::Delegate --------------------------------------------------------

bool MainWindow::SelectCommitByHash(std::string_view query) {
  if (query.empty())
    return false;
  // Git object IDs are case-insensitive and the stored hashes are always
  // lowercase, so the typed query may be in any mix of upper and lower case.
  std::string lower_query;
  lower_query.reserve(query.size());
  for (char c : query)
    lower_query +=
        static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  auto commits = git_log_.GetCommits();
  int synthetic_rows = commit_history_.SyntheticRows();
  for (size_t i = 0; i < commits.size(); i++) {
    if (commits[i].commit.starts_with(lower_query)) {
      int row = static_cast<int>(i) + synthetic_rows;
      commit_history_.SelectCommit(row);
      commit_history_.ScrollToSelected();
      return true;
    }
  }
  return false;
}

int MainWindow::GetTotalRowCount() const {
  return static_cast<int>(git_log_.GetCommits().size()) +
         commit_history_.SyntheticRows();
}

int MainWindow::GetSelectedRowIndex() const {
  return commit_history_.GetSelectedRowIndex();
}

void MainWindow::UpdateLinesOfContext(int ctx) {
  if (ctx == git_diff_.GetLinesOfContext())
    return;
  git_diff_.SetLinesOfContext(ctx);
  settings_.context_lines = ctx;
  settings_.Save();
  RerunDiff(/*preserve_scroll=*/true);
}

void MainWindow::UpdateMergeDiffMode(MergeDiffMode mode) {
  if (mode == git_diff_.GetMergeDiffMode())
    return;
  git_diff_.SetMergeDiffMode(mode);
  settings_.merge_diff_mode = mode;
  settings_.Save();
  RerunDiff(/*preserve_scroll=*/true);
}

void MainWindow::OnClearDiffPathFilterRequested() {
  if (git_diff_.HasPathFilter()) {
    git_diff_.ClearPathFilter();
    RerunDiff();
  }
}

void MainWindow::OnDiffRefreshRequested() {
  RerunDiff();
}

void MainWindow::OnRefreshRequested() {
  commit_history_.ResetScrollPos();
  Refresh();
}

void MainWindow::OnSettingsRequested() {
  if (fonts_.empty())
    fonts_ = platform_.GetFonts();
  settings_modal_.Open(settings_, fonts_);
}

void MainWindow::OnHelpRequested() {
  help_modal_.Open();
}

bool MainWindow::HasDiffPathFilter() const {
  return git_diff_.HasPathFilter();
}

bool MainWindow::HasLogPathFilter() const {
  return git_log_.HasPathFilter();
}

void MainWindow::OnClearPathFilterRequested() {
  git_diff_.ClearPathFilter();
  git_status_.ClearPathFilter();
  commit_window_.ClearStatusPathFilter();
  if (git_log_.HasPathFilter()) {
    git_log_.ClearPathFilter();
    Refresh();
    // Refresh() only reruns the diff for synthetic rows. A real commit keeps
    // its hash, so the self-heal in MergeWorkerData() won't notice that the
    // diff is still filtered — rerun it here.
    if (!commit_history_.IsUnstagedSelected() &&
        !commit_history_.IsStagedSelected())
      RerunDiff();
  } else {
    if (!browsing_specific_ref_)
      git_status_.Run();
    commit_window_.RefreshStatus();
    RerunDiff();
  }
}

void MainWindow::OnLowerViewRequested(LowerView view) {
  if (view == settings_.lower_view)
    return;
  settings_.lower_view = view;
  settings_.Save();
  switch (view) {
    case LowerView::kSize:
      // Selections made in the other views never reached the size view.
      // Without a commit selected (e.g. unstaged changes), clear it rather
      // than leave the last commit it showed.
      commit_size_.SetCommit(GetSelectedRealCommit());
      break;
    case LowerView::kTree:
      // Reloads the local rows' files if they changed while it was hidden.
      UpdateTreeSource();
      break;
    case LowerView::kDiff:
      // Selections made in the other views never reached the diff, which
      // still holds what was shown before switching. Drop it rather than
      // show it until the rerun's output replaces it.
      if (!IsDiffForSelection()) {
        git_diff_.Clear();
        commit_diff_.Reset();
        blame_lookup_.OnDiffCleared();
      }
      if (diff_stale_) {
        diff_stale_ = false;
        RerunDiff();
      }
      break;
    case LowerView::kCount:
      break;
  }
}

bool MainWindow::IsDiffSearchShown() const {
  switch (settings_.lower_view) {
    case LowerView::kDiff:
      return commit_diff_.search_active();
    case LowerView::kTree:
      return commit_tree_.search_active();
    default:
      return false;
  }
}

bool MainWindow::IsDiffSearchFocused() const {
  if (!IsDiffSearchShown())
    return false;
  return settings_.lower_view == LowerView::kTree
             ? commit_tree_.search_input_active()
             : commit_diff_.search_input_active();
}

void MainWindow::FocusDiffSearch() {
  if (!IsDiffSearchShown())
    return;
  if (settings_.lower_view == LowerView::kTree)
    commit_tree_.FocusSearch();
  else
    commit_diff_.FocusSearch();
}

LowerView MainWindow::GetLowerView() const {
  return settings_.lower_view;
}

bool MainWindow::IsWindowActive() const {
#if defined(OS_LINUX)
  return platform_.IsWindowActivated();
#else
  return window_focused_;
#endif
}

bool MainWindow::IsWindowMaximized() const {
  return platform_.IsMaximized();
}

bool MainWindow::ShowMinimizeButton() const {
  return show_minimize_button_;
}

bool MainWindow::ShowMaximizeButton() const {
  return show_maximize_button_;
}

void MainWindow::OnMinimizeRequested() {
  platform_.Minimize();
}

void MainWindow::OnMaximizeToggleRequested() {
  platform_.SetMaximized(!platform_.IsMaximized());
}

void MainWindow::OnCloseRequested() {
  RequestExit();
}

void MainWindow::OnMoveRequested() {
#if defined(OS_LINUX)
  csd_interactive_ = true;
  platform_.BeginInteractiveMove();
#endif
}

void MainWindow::OnWindowMenuRequested(int x, int y) {
#if defined(OS_LINUX)
  platform_.ShowWindowMenu(x, y);
#endif
}

const std::string& MainWindow::GetWindowTitle() const {
  return window_title_;
}

void MainWindow::OnBranchSwitchRequested(const std::string& branch) {
  Exec proc;
  proc.Start({program_path_, branch});
  proc.Detach();
}

void MainWindow::OnConsoleWindowRequested() {
  console_window_.Toggle();
}

void MainWindow::OnCommitWindowRequested() {
  commit_window_.Toggle();
}

void MainWindow::OnKeepDrawingRequested() {
  main_thread_busy_();
}

void MainWindow::OnSearchRequested(int direction) {
  if (!commit_search_busy_) {
    commit_search_busy_ = true;
    on_busy_changed_(true);
  }
  commit_search_.SetQuery(toolbar_.search_term(), toolbar_.search_mode(),
                          settings_.search_options, settings_.search_regex);
  commit_search_.Search(commit_history_.GetSelectedCommitIndex(), direction);
}

void MainWindow::OnSearchTouchingPaths(const std::vector<std::string>& paths) {
  // The file list's paths are relative to the top level, but pathspecs are
  // resolved from the current directory: ":/" anchors them at the top level.
  // The term is split on spaces, so a space in a path is matched by "?",
  // which matches any one character.
  std::string term;
  for (const auto& path : paths) {
    if (!term.empty())
      term += ' ';
    term += ":/";
    for (char c : path)
      term += c == ' ' ? '?' : c;
  }
  if (term.empty())
    return;
  toolbar_.SetSearch(term, CommitSearchMode::kTouchingPaths);
  // Jump to the next commit touching them, as Enter in the search field does.
  OnSearchRequested(1);
}

// -- DirectoryBrowser::Delegate -----------------------------------------------

void MainWindow::OnDirectorySelected(const std::filesystem::path& path) {
  // It may not be enterable, or be gone since it was listed (e.g. a network
  // mount going away).
  std::error_code ec;
  std::filesystem::current_path(path, ec);
  if (ec) {
    directory_browser_.ShowError(path, "Can't open: " + ec.message());
    return;
  }
  git_repo_.Init([this](bool found) {
    UpdateWindowTitle();
    if (found) {
      Refresh();
    } else {
      directory_browser_.Open();
    }
  });
  directory_browser_.Close();
  revision_range_.clear();
  UpdateWindowTitle();
}

void MainWindow::OnCreateRepository(const std::filesystem::path& path) {
  // See OnDirectorySelected(). A directory without execute permission, such
  // as another user's home, is listed and offered for a new repository.
  std::error_code ec;
  std::filesystem::current_path(path, ec);
  if (ec) {
    directory_browser_.ShowError(path, "Can't open: " + ec.message());
    return;
  }
  // On the pool: on a slow or hung filesystem, 'git init' can block for a
  // while, and the main thread must stay responsive.
  base::ThreadPool::Get().PostTaskAndReplyWithResult<std::string>(
      HERE,
      [path]() -> std::string {
        Exec proc;
        if (!proc.Start({"git", "init"}, false, path.string()))
          return "Failed to start 'git init'.";
        while (proc.Poll()) {
        }
        if (proc.GetStatus() != Exec::Status::EXITED || proc.GetResult() != 0) {
          std::string error = proc.GetErr();
          while (!error.empty() &&
                 (error.back() == '\n' || error.back() == '\r'))
            error.pop_back();
          return error.empty() ? "'git init' failed." : error;
        }
        return {};
      },
      [this](std::string error) {
        if (!error.empty()) {
          // The browser is still open; the user can retry or pick another
          // directory.
          ShowPopup("Create repository failed", std::move(error));
          return;
        }
        git_repo_.Init([this](bool found) {
          DCHECK(found);
          UpdateWindowTitle();
          Refresh();
        });
        directory_browser_.Close();
        revision_range_.clear();
        UpdateWindowTitle();
      });
}

void MainWindow::OnBrowserDismissed() {
  platform_.Exit();
}
