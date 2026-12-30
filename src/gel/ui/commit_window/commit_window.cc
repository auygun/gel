// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/commit_window/commit_window.h"

#include <algorithm>
#include <cfloat>
#include <iterator>
#include <unordered_set>
#include <utility>

#include "base/exec.h"
#include "gel/commands/git_diff.h"
#include "gel/git_repo.h"
#include "gel/git_version.h"
#include "gel/persistent_settings.h"
#include "gel/ui/git_cmd_runner.h"
#include "gel/ui/icons.h"
#include "gel/ui/style.h"
#include "gel/ui/utils.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"
#include "third_party/kaliber/base/thread_pool.h"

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
// file list. Untracked counts as added, as the main window's unstaged diff
// does, and anything else, 'U' and 'T' included, as a modification.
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

// The message box's height: a few lines of text plus the frame's padding.
float MessageHeight() {
  return ImGui::GetTextLineHeight() * 4.0f +
         ImGui::GetStyle().FramePadding.y * 2.0f;
}

// The height of the commit row: the message box's own height, or the right
// column's natural height — two check boxes and the Commit button — if that
// is taller, so the column's bottom edge can line up with the box's.
float CommitRowHeight() {
  float column =
      3.0f * ImGui::GetFrameHeight() + 2.0f * ImGui::GetStyle().ItemSpacing.y;
  return std::max(MessageHeight(), column);
}

// The column the message box marks with a vertical guideline, the way the
// wrap column is marked in the commit template and in most editors.
constexpr int kMessageColumn = 80;

// A run of |kMessageColumn| identical characters, built once for measuring
// the width of the column the guideline marks.
const std::string kColumnSample(kMessageColumn, 'x');

// Draws the vertical guideline marking column |kMessageColumn| inside the
// message box. |box_pos| and |box_size| are the box's frame, |id| its widget
// ID.
void RenderMessageColumnMarker(ImVec2 box_pos, ImVec2 box_size, ImGuiID id) {
  // The guideline sits at the text's own coordinate, so it follows the
  // contents when the box scrolls sideways: the horizontal offset lives in
  // the input's state while the box is the active widget, and ImGui draws
  // the text from the frame's padding otherwise.
  float scroll_x = 0.0f;
  if (ImGui::GetActiveID() == id)
    if (ImGuiInputTextState* state = ImGui::GetInputTextState(id))
      scroll_x = state->Scroll.x;

  // The text starts at the frame's padding; the guideline sits
  // |kMessageColumn| characters in, measured in the current font.
  float x = box_pos.x + ImGui::GetStyle().FramePadding.x - scroll_x +
            ImGui::CalcTextSize(kColumnSample.c_str()).x;
  if (x < box_pos.x || x > box_pos.x + box_size.x)
    return;

  // A faint line in the text's color, so it reads in every theme.
  ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_Text);
  color.w *= 0.35f;
  ImGui::GetWindowDrawList()->AddLine(ImVec2(x, box_pos.y),
                                      ImVec2(x, box_pos.y + box_size.y),
                                      ImGui::ColorConvertFloat4ToU32(color));
}

// Renders a file list section's title bar, with the go-to-file bar's look:
// the file header's background across the section, |title| bold inside it,
// truncated to the space before the menu button at the bar's right end.
// Returns whether the button was clicked. The button is the row's last item,
// for the caller to anchor its popup to.
bool RenderSectionHeaderBar(std::string title, const char* button_id) {
  float frame_h = ImGui::GetFrameHeight();
  // The bar is as tall as the mini toolbar's, so its button keeps clear of
  // the bar's edges as the mini toolbar's buttons do.
  float bar_h = OverlayToolbar::Height();
  float spacing = ImGui::GetStyle().ItemSpacing.x;
  float line_spacing = ImGui::GetStyle().ItemSpacing.y;
  float avail = ImGui::GetContentRegionAvail().x;
  float frame_pad_x = ImGui::GetStyle().FramePadding.x;

  // Truncated so the title and the button never overlap.
  float max_w = avail - 2.0f * frame_pad_x - spacing - frame_h;
  if (max_w > 0 && ImGui::CalcTextSize(title.c_str()).x > max_w) {
    while (!title.empty() &&
           ImGui::CalcTextSize((title + "..").c_str()).x > max_w)
      title.pop_back();
    title += "..";
  }

  // The bar is flush with the section's top, as the go-to-file bar's is with
  // its pane's; the list follows below with the usual line spacing, as the
  // file content follows that bar in the file tree view.
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddRectFilled(
      pos, ImVec2(pos.x + avail, pos.y + bar_h),
      GetSyntaxPalette().file_header_bg, ImGui::GetStyle().FrameRounding);

  // The title, bold and centered in the bar's height, as the go-to-file
  // bar's.
  ImGui::GetWindowDrawList()->AddText(
      ImGui::GetFont(), ImGui::GetFontSize(),
      ImVec2(pos.x + frame_pad_x,
             pos.y + (bar_h - ImGui::GetTextLineHeight()) / 2.0f),
      ResolveColor(ColorId::kDefaultBold), title.c_str());

  // The menu button, centered in the bar's height at its right end.
  ImGui::SetCursorScreenPos(ImVec2(pos.x + avail - frame_pad_x - frame_h,
                                   pos.y + (bar_h - frame_h) / 2.0f));
  bool clicked = ImGui::Button(button_id, ImVec2(frame_h, frame_h));
  DrawHamburgerIcon();

  // The list starts a line spacing below the bar.
  ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + bar_h + line_spacing));
  return clicked;
}

}  // namespace

CommitWindow::CommitWindow(Delegate& delegate,
                           GitCmdRunner& runner,
                           GitRepo& git_repo,
                           PersistentSettings& settings,
                           std::function<void(bool)> on_busy_changed,
                           std::function<void()> main_thread_busy)
    : delegate_(delegate),
      runner_(runner),
      git_repo_(git_repo),
      settings_(settings),
      local_changes_(on_busy_changed),
      preview_diff_(std::move(on_busy_changed)),
      diff_content_(*this,
                    preview_diff_,
                    settings_,
                    std::move(main_thread_busy)),
      unstaged_list_(true, delegate, runner, settings),
      staged_list_(false, delegate, runner, settings) {
  preview_diff_.SetGitRepo(git_repo);
  preview_diff_.SetLinesOfContext(settings.commit_window_context_lines);
}

CommitWindow::~CommitWindow() = default;

void CommitWindow::Open() {
  show_ = true;
  // The lists and the preview show the state the window is opened against.
  RefreshStatus();
  // Prefill from a merge or squash message git left behind, unless one is
  // already typed.
  base::ThreadPool::Get().PostTaskAndReplyWithResult<std::string>(
      HERE,
      [git_dir = git_repo_.git_dir()]() {
        return FetchSavedCommitMessage(git_dir);
      },
      [this](std::string msg) {
        if (!msg.empty() && message_.empty())
          message_ = std::move(msg);
      });
}

void CommitWindow::Toggle() {
  if (open_) {
    open_ = false;
    settings_.commit_window_open = false;
  } else {
    Open();
  }
}

// DiffContent::Delegate

void CommitWindow::SetPrimarySelection(const std::string& text) {
  delegate_.SetPrimarySelection(text);
}

void CommitWindow::OnShowLineOrigin(const std::string& file,
                                    int line_number,
                                    int parent) {
  delegate_.OnShowLineOrigin(file, line_number, parent);
}

void CommitWindow::OnRunGitGuiBlame(const std::string& file,
                                    int line_number,
                                    int parent) {
  delegate_.OnRunGitGuiBlame(file, line_number, parent);
}

void CommitWindow::OnBlameSearchCancel() {
  delegate_.OnBlameSearchCancel();
}

void CommitWindow::OnNavigateToCommit(const std::string& commit) {
  delegate_.OnNavigateToCommit(commit);
}

bool CommitWindow::IsUnstagedSelected() const {
  return !preview_path_.empty() && preview_unstaged_;
}

bool CommitWindow::IsStagedSelected() const {
  return !preview_path_.empty() && !preview_unstaged_;
}

void CommitWindow::OnStageDiffPatch(std::string patch) {
  // Stages into the index, as the main diff's does. The local refresh that
  // follows a landed command reruns the lists and marks the preview stale.
  runner_.Run({"apply", "--cached", "--whitespace=nowarn", "--unidiff-zero"},
              RefreshScope::kLocal, {}, {}, std::move(patch));
}

void CommitWindow::OnUnstageDiffPatch(std::string patch) {
  // Reverses staged changes back out of the index, as the main diff's does.
  // The local refresh that follows a landed command reruns the lists and
  // marks the preview stale.
  runner_.Run({"apply", "--cached", "--reverse", "--whitespace=nowarn",
               "--unidiff-zero"},
              RefreshScope::kLocal, {}, {}, std::move(patch));
}

bool CommitWindow::IsGitCommandBusy() const {
  return runner_.IsCommandBusy();
}

// Data

CommitWindow::SideList::SideList(bool unstaged,
                                 CommitWindow::Delegate& delegate,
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
            settings) {
  // The commit window keeps its own tree/list view flag, not the main
  // window's.
  list_.set_tree_view_flag(&settings.commit_window_file_list_tree);
}

void CommitWindow::SideList::Sync(
    const std::vector<LocalChangeEntry>& change_entries) {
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

std::span<const FileEntry> CommitWindow::SideList::GetFileList() const {
  return entries_;
}

// Staging

void CommitWindow::SideList::StageSelected() {
  auto paths = list_.GetSelectedPaths();
  if (paths.empty())
    return;
  RunChain(runner_, BuildGitPathCommands("add", paths), RefreshScope::kLocal);
}

void CommitWindow::SideList::RevertSelected() {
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

void CommitWindow::SideList::UnstageSelected() {
  std::vector<std::string> added_paths;
  std::vector<std::string> other_paths;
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
  for (int idx : list_.GetSelectedFileIndices()) {
    if (idx < 0 || idx >= static_cast<int>(entries_.size()))
      continue;
    const FileEntry& f = entries_[idx];
    // An added file or submodule has no HEAD entry, and "git restore
    // --staged" restores from HEAD, which a repo without commits doesn't
    // have: its index entry is removed with "git rm --cached" instead, the
    // same result where HEAD exists. -f gets past the safety check for a
    // staged content that differs from both the worktree and HEAD; --cached
    // leaves the worktree alone; -q keeps git from printing a line per file.
    bool added = (f.status == FileStatus::kAdded ||
                  (f.status == FileStatus::kSubmodule && f.new_submodule)) &&
                 !head_paths.contains(f.path);
    auto& paths = added ? added_paths : other_paths;
    paths.push_back(f.path);
    if (!f.old_path.empty())
      paths.push_back(f.old_path);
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

void CommitWindow::SideList::RenderStagingMenuItems(bool is_unstaged,
                                                    bool is_staged) {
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

void CommitWindow::SideList::OnShowImageDiff(const std::string& old_ref,
                                             const std::string& new_ref,
                                             const std::string& path,
                                             bool new_from_worktree) {
  delegate_.OnShowImageDiff(old_ref, new_ref, path, new_from_worktree);
}

void CommitWindow::SideList::OnSearchTouchingPaths(
    const std::vector<std::string>& paths) {
  delegate_.OnSearchTouchingPaths(paths);
}

bool CommitWindow::SideList::IsSubmoduleCheckedOut(
    const std::string& path) const {
  return delegate_.IsSubmoduleCheckedOut(path);
}

void CommitWindow::SideList::OnOpenSubmoduleRequested(const std::string& path) {
  delegate_.OnOpenSubmoduleRequested(path);
}

void CommitWindow::SyncLists() {
  auto entries = local_changes_.entries();
  std::vector<LocalChangeEntry> unstaged;
  std::vector<LocalChangeEntry> staged;
  unstaged.reserve(entries.size());
  staged.reserve(entries.size());
  for (const auto& e : entries) {
    // The working tree column decides the unstaged list (untracked, '?',
    // included), the index column the staged one. Untracked is '?' in both
    // columns, so it only belongs to the unstaged list; a file staged and
    // then modified again is in both.
    if (e.wctree != ' ')
      unstaged.push_back(e);
    if (e.index != ' ' && e.index != '?')
      staged.push_back(e);
  }
  bool unstaged_changed = unstaged != last_unstaged_;
  bool staged_changed = staged != last_staged_;

  // The preview belongs to the file selected on its side. When the rebuild
  // drops it from that list — reverted, or staged into the other one — the
  // preview moves on to the first file after it that survived, falling back
  // to the last one before it, and goes blank when no file is left. Worked
  // out before the old entries are replaced, since "after" and "before"
  // refer to the old order.
  bool preview_dropped = false;
  std::string next_preview;
  if (!preview_path_.empty() &&
      (preview_unstaged_ ? unstaged_changed : staged_changed)) {
    const auto& old = preview_unstaged_ ? last_unstaged_ : last_staged_;
    const auto& kept = preview_unstaged_ ? unstaged : staged;
    auto listed = [&](const std::string& path) {
      return std::any_of(
          kept.begin(), kept.end(),
          [&](const LocalChangeEntry& e) { return e.path == path; });
    };
    auto it = std::find_if(
        old.begin(), old.end(),
        [&](const LocalChangeEntry& e) { return e.path == preview_path_; });
    if (!listed(preview_path_)) {
      preview_dropped = true;
      if (it != old.end()) {
        // The first file after it in the old list that the rebuild kept.
        for (auto after = it + 1; after != old.end(); ++after) {
          if (listed(after->path)) {
            next_preview = after->path;
            break;
          }
        }
        // Nothing followed it: fall back to the last file before it.
        if (next_preview.empty()) {
          auto before = it;
          while (before != old.begin()) {
            --before;
            if (listed(before->path)) {
              next_preview = before->path;
              break;
            }
          }
        }
      }
    }
  }

  if (unstaged_changed) {
    last_unstaged_ = std::move(unstaged);
    ResyncSide(unstaged_list_, last_unstaged_);
  }
  if (staged_changed) {
    last_staged_ = std::move(staged);
    ResyncSide(staged_list_, last_staged_);
  }

  if (preview_dropped) {
    SideList& side = preview_unstaged_ ? unstaged_list_ : staged_list_;
    const auto& listed_files = side.entries();
    auto it = listed_files.end();
    if (!next_preview.empty())
      it = std::find_if(
          listed_files.begin(), listed_files.end(),
          [&](const FileEntry& e) { return e.path == next_preview; });
    if (it != listed_files.end()) {
      // Select the file that followed, and preview it as a click would.
      side.list().SetSelectedFile(static_cast<int>(it - listed_files.begin()),
                                  true);
      ShowPreview(next_preview, preview_unstaged_);
    } else {
      // No file left to move on to: the preview goes blank.
      preview_path_.clear();
      preview_diff_.Clear();
      diff_content_.Reset();
    }
  }
}

void CommitWindow::ResyncSide(SideList& side,
                              const std::vector<LocalChangeEntry>& entries) {
  // The selected file survives the rebuild when it is still listed; the
  // index-keyed multi-selection cannot follow the shifted indices, so it is
  // dropped.
  int prev = side.list().selected_file();
  std::string prev_path =
      prev >= 0 && prev < static_cast<int>(side.entries().size())
          ? side.entries()[prev].path
          : std::string();
  side.Sync(entries);
  side.list().Reset();
  if (!prev_path.empty()) {
    auto it =
        std::find_if(side.entries().begin(), side.entries().end(),
                     [&](const FileEntry& e) { return e.path == prev_path; });
    if (it != side.entries().end())
      side.list().SetSelectedFile(static_cast<int>(it - side.entries().begin()),
                                  false);
  }
}

// Rendering

void CommitWindow::RenderDiffOverlay(ImVec2 anchor) {
  constexpr int kMaxContextLines = 99999;

  bool tree_mode = settings_.commit_window_file_list_tree;
  float frame_h = OverlayToolbar::ButtonSize();
  float spacing = OverlayToolbar::Spacing();
  float ctx_input_w =
      ImGui::CalcTextSize("0000").x + ImGui::GetStyle().FramePadding.x * 2;
  float ctx_btn_w = OverlayToolbar::HalfButtonWidth();
  float half_h = frame_h / 2;
  // Match the main window's diff-content mini toolbar: the expand/collapse
  // buttons sit flush against the toggle (SameLine(0, 0)), and in list mode
  // they are absent, so the toggle stays put in both modes — the toolbar is
  // right-aligned to the preview's corner, and what sits right of the toggle
  // is the same in both modes. File list controls, a separator, then the
  // preview's.
  float total = (tree_mode ? ctx_btn_w : 0.0f) + frame_h + spacing +
                OverlayToolbar::SeparatorWidth() + spacing + frame_h + spacing +
                ctx_input_w + ctx_btn_w;
  diff_overlay_.Begin("##diff_overlay", anchor, total);

  ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);
  ImU32 dis_col = ImGui::GetColorU32(ImGuiCol_TextDisabled);

  bool expand = false;
  bool collapse = false;
  if (tree_mode) {
    diff_overlay_.ExpandCollapseButtons(expand, collapse);
    ImGui::SameLine(0, 0);
  }
  bool toggled =
      ToggleButton("##file_view", tree_mode, ImVec2(frame_h, frame_h));
  DrawFileTreeIcon();
  diff_overlay_.Tooltip(tree_mode ? "File view: tree" : "File view: list");

  // Separates the file list's controls from the preview's.
  ImGui::SameLine();
  diff_overlay_.Separator();
  ImGui::SameLine();

  bool refresh_requested =
      ImGui::Button("##preview_refresh", ImVec2(frame_h, frame_h));
  DrawRefreshIcon();
  diff_overlay_.Tooltip("Refresh local changes and diff");
  ImGui::SameLine();

  int ctx = settings_.commit_window_context_lines;
  char ctx_buf[6];
  snprintf(ctx_buf, sizeof(ctx_buf), "%d", ctx);
  ImGui::BeginGroup();
  ImGui::SetNextItemWidth(ctx_input_w);
  if (ImGui::InputText(
          "##preview_ctx", ctx_buf, sizeof(ctx_buf),
          ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_AutoSelectAll))
    ctx = atoi(ctx_buf);
  ImGui::SameLine(0, 0);
  ImGui::BeginGroup();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  ImGui::BeginDisabled(ctx >= kMaxContextLines);
  if (ImGui::Button("##preview_ctx_inc", ImVec2(ctx_btn_w, half_h)))
    ctx++;
  {
    ImVec2 mn = ImGui::GetItemRectMin();
    ImVec2 sz = ImGui::CalcTextSize("+");
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(mn.x + (ctx_btn_w - sz.x) / 2, mn.y + (half_h - sz.y) / 2),
        ctx >= kMaxContextLines ? dis_col : text_col, "+");
  }
  ImGui::EndDisabled();
  ImGui::BeginDisabled(ctx <= 0);
  if (ImGui::Button("##preview_ctx_dec", ImVec2(ctx_btn_w, half_h)))
    ctx--;
  {
    ImVec2 mn = ImGui::GetItemRectMin();
    ImVec2 sz = ImGui::CalcTextSize("-");
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(mn.x + (ctx_btn_w - sz.x) / 2, mn.y + (half_h - sz.y) / 2),
        ctx <= 0 ? dis_col : text_col, "-");
  }
  ImGui::EndDisabled();
  ImGui::PopStyleVar();
  ImGui::EndGroup();
  ImGui::EndGroup();
  diff_overlay_.Tooltip("Lines of context");
  ctx = std::clamp(ctx, 0, kMaxContextLines);

  diff_overlay_.End();

  if (expand) {
    unstaged_list_.list().SetAllDirsOpen(true);
    staged_list_.list().SetAllDirsOpen(true);
  }
  if (collapse) {
    unstaged_list_.list().SetAllDirsOpen(false);
    staged_list_.list().SetAllDirsOpen(false);
  }
  if (toggled) {
    settings_.commit_window_file_list_tree = !tree_mode;
    settings_.Save();
  }
  if (refresh_requested) {
    // The lists follow the local changes listing, the preview its own
    // targeted diff; the latter does nothing when no file is selected.
    RefreshStatus();
    RerunPreview(/*preserve_scroll=*/false);
  }
  if (ctx != settings_.commit_window_context_lines) {
    settings_.commit_window_context_lines = ctx;
    settings_.Save();
    preview_diff_.SetLinesOfContext(ctx);
    RerunPreview(/*preserve_scroll=*/true);
  }
}

void CommitWindow::RenderUnstagedHeader() {
  char title[64];
  snprintf(title, sizeof(title), "Unstaged changes (%zu)",
           unstaged_list_.entries().size());
  if (RenderSectionHeaderBar(title, "##unstaged_menu"))
    ImGui::OpenPopup("##unstaged_menu_popup");

  // Right-aligned under the button, as the toolbar's menu is.
  ImGui::SetNextWindowPos(
      ImVec2(ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y),
      ImGuiCond_Always, ImVec2(1.0f, 0.0f));
  if (ImGui::BeginPopup("##unstaged_menu_popup")) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##unstaged_menu_esc"),
                         ImGuiInputFlags_LockThisFrame);
      ImGui::CloseCurrentPopup();
    }
    bool busy = runner_.IsCommandBusy();
    bool empty = unstaged_list_.entries().empty();
    bool filtered = local_changes_.HasPathFilter();

    ImGui::BeginDisabled(busy || empty || filtered);
    if (ImGui::MenuItem("Revert all")) {
      bool tracked = false;
      bool untracked = false;
      for (const auto& e : local_changes_.entries()) {
        tracked = tracked || (e.wctree != ' ' && e.wctree != '?');
        untracked = untracked || e.wctree == '?';
      }
      delegate_.OnConfirmationRequested(
          "Revert Changes?", "Revert all unstaged changes? They will be lost.",
          [this, tracked, untracked]() {
            auto args = [](std::vector<std::string> cmd) {
              cmd.insert(cmd.end(), {"--", "."});
              return cmd;
            };
            // checkout runs first, so that its failure leaves the untracked
            // files alone.
            if (tracked) {
              if (runner_.Run(args({"checkout"}), RefreshScope::kLocal) &&
                  untracked)
                runner_.RunNext(args({"clean", "-f"}));
            } else {
              runner_.Run(args({"clean", "-f"}), RefreshScope::kLocal);
            }
          });
    }
    if (filtered && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal |
                                         ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip("Not available with a path filter");
    ImGui::EndDisabled();

    ImGui::BeginDisabled(busy || empty);
    if (ImGui::MenuItem("Stage all"))
      runner_.Run({"add", "-A"}, RefreshScope::kLocal);
    ImGui::EndDisabled();
    ImGui::EndPopup();
  }
}

void CommitWindow::RenderStagedHeader() {
  char title[64];
  snprintf(title, sizeof(title), "Staged changes (%zu)",
           staged_list_.entries().size());
  if (RenderSectionHeaderBar(title, "##staged_menu"))
    ImGui::OpenPopup("##staged_menu_popup");

  ImGui::SetNextWindowPos(
      ImVec2(ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y),
      ImGuiCond_Always, ImVec2(1.0f, 0.0f));
  if (ImGui::BeginPopup("##staged_menu_popup")) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##staged_menu_esc"),
                         ImGuiInputFlags_LockThisFrame);
      ImGui::CloseCurrentPopup();
    }
    ImGui::BeginDisabled(runner_.IsCommandBusy() ||
                         staged_list_.entries().empty());
    if (ImGui::MenuItem("Unstage all"))
      // Path-limited, so a merge in progress survives and it works before
      // the first commit.
      runner_.Run({"reset", "--", "."}, RefreshScope::kLocal);
    ImGui::EndDisabled();
    ImGui::EndPopup();
  }
}

void CommitWindow::RenderCommitSection(float width) {
  float frame_h = ImGui::GetFrameHeight();
  constexpr float kCommitButtonWidth = 100.0f;
  // A check box is a square frame plus its label.
  auto check_w = [&](const char* label) {
    return ImGui::CalcTextSize(label).x + frame_h +
           ImGui::GetStyle().ItemSpacing.x * 2.0f;
  };
  float right_w =
      std::max({kCommitButtonWidth, check_w("Amend"), check_w("Allow empty")}) +
      ImGui::GetStyle().ItemSpacing.x;
  float msg_w = std::max(width - right_w, 100.0f);

  float row_h = CommitRowHeight();
  ImVec2 msg_pos = ImGui::GetCursorScreenPos();
  ImGui::SetNextItemWidth(msg_w);
  InputTextMultiline("##commit_msg", message_, ImVec2(msg_w, row_h));
  ImGuiID msg_id = ImGui::GetItemID();
  InputTextContextMenu(message_);
  RenderMessageColumnMarker(msg_pos, ImVec2(msg_w, row_h), msg_id);

  // Amend, Allow empty and Commit, to the right of the message box.
  ImGui::SameLine();
  ImGui::BeginGroup();
  // Spread the column's items so its bottom edge lines up with the box's,
  // whatever the font: the slack beyond the natural spacing is shared.
  float column_h = 3.0f * frame_h + 2.0f * ImGui::GetStyle().ItemSpacing.y;
  float gap = ImGui::GetStyle().ItemSpacing.y + (row_h - column_h) / 2.0f;
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                      ImVec2(ImGui::GetStyle().ItemSpacing.x, gap));
  bool prev_amend = amend_;
  ImGui::Checkbox("Amend", &amend_);
  if (amend_ && !prev_amend) {
    saved_message_ = message_;
    if (amend_message_.empty()) {
      base::ThreadPool::Get().PostTaskAndReplyWithResult<std::string>(
          HERE,
          []() -> std::string {
            Exec exec;
            if (!exec.Start({"git", "log", "-1", "--format=%B"}))
              return {};
            while (exec.Poll())
              ;
            return exec.GetOut();
          },
          [this](std::string msg) {
            amend_message_ = std::move(msg);
            message_ = amend_message_;
          });
    } else {
      message_ = amend_message_;
    }
  } else if (!amend_ && prev_amend) {
    message_ = std::move(saved_message_);
    saved_message_.clear();
  }
  ImGui::Checkbox("Allow empty", &allow_empty_);

  // Nothing is staged, so a plain commit would have nothing to record: an
  // amend re-commits the last commit and Allow empty commits without changes,
  // so both still have something to do.
  bool nothing_to_commit = staged_list_.entries().empty() && !amend_;
  ImGui::BeginDisabled(message_.empty() ||
                       (nothing_to_commit && !allow_empty_));
  bool commit_requested =
      ImGui::Button("Commit", ImVec2(kCommitButtonWidth, 0));
  ImGui::EndDisabled();
  if (commit_requested) {
    std::vector<std::string> args = {"commit"};
    if (amend_)
      args.emplace_back("--amend");
    if (allow_empty_)
      args.emplace_back("--allow-empty");
    args.emplace_back("-m");
    args.emplace_back(message_);
    runner_.Run(std::move(args));
    message_.clear();
  }
  ImGui::EndGroup();
  ImGui::PopStyleVar();
}

// Actions

void CommitWindow::ShowPreview(const std::string& path, bool unstaged) {
  // The diff about to be run covers whatever the preview was marked stale
  // for.
  preview_stale_ = false;
  preview_path_ = path;
  preview_unstaged_ = unstaged;
  preview_diff_.SetPathFilter({path});
  // Refreshed per run so edits made in the settings modal apply without a
  // restart, as the main window's RerunDiff does.
  preview_diff_.SetExtMappings(settings_.ext_mappings);
  if (unstaged)
    preview_diff_.RunUnstaged();
  else
    preview_diff_.RunStaged();
}

void CommitWindow::RerunPreview(bool preserve_scroll) {
  if (preview_path_.empty())
    return;
  if (preserve_scroll)
    diff_content_.CaptureScrollAnchor();
  ShowPreview(preview_path_, preview_unstaged_);
}

// The window

void CommitWindow::Update(bool window_focused) {
  if (restore_pending_) {
    restore_pending_ = false;
    if (settings_.commit_window_open) {
      show_ = true;
      // Reopened as it was left, it shouldn't take the keyboard focus.
      no_focus_on_appearing_ = true;
    }
  }
  if (show_) {
    if (settings_.commit_window_width > 0 &&
        settings_.commit_window_height > 0) {
      ImGui::SetNextWindowSize(
          ImVec2(static_cast<float>(settings_.commit_window_width),
                 static_cast<float>(settings_.commit_window_height)),
          ImGuiCond_FirstUseEver);
    } else {
      ImVec2 display = ImGui::GetIO().DisplaySize;
      ImGui::SetNextWindowSize(ImVec2(display.x * 0.6f, display.y * 0.6f),
                               ImGuiCond_FirstUseEver);
    }
    if (settings_.commit_window_x >= 0 && settings_.commit_window_y >= 0) {
      ImGui::SetNextWindowPos(
          ImVec2(static_cast<float>(settings_.commit_window_x),
                 static_cast<float>(settings_.commit_window_y)),
          ImGuiCond_FirstUseEver);
    }
    ImGui::SetNextWindowCollapsed(settings_.commit_window_collapsed);
    show_ = false;
    open_ = true;
  }
  if (!open_)
    return;

  // The listing waits for the window to be open, then runs at most once per
  // invalidation however many changes happened in between.
  if (status_dirty_) {
    status_dirty_ = false;
    local_changes_.Run();
  }
  local_changes_.Update();

  preview_diff_.Update();
  // The worker's reset merges into the content next frame, as in the main
  // window's diff: it is what arms a scroll anchor captured before a re-run
  // (e.g. for a lines-of-context change) so it can be restored once the new
  // content covering it has been parsed.
  if (preview_diff_.DidClear())
    diff_content_.Reset();
  SyncLists();
  // RefreshStatus() marked the preview stale: a command that finished
  // changed the working tree or the index underneath it. The listing's own
  // refresh may have moved the preview on by then, and a rerun of it covers
  // the mark, so nothing is left to do.
  if (preview_stale_ && !preview_path_.empty())
    RerunPreview(/*preserve_scroll=*/true);

  // The staging shortcuts, which the main window's file list had before the
  // staging moved here: Ctrl+T stages and Ctrl+J reverts the unstaged list's
  // selection, Ctrl+U unstages the staged list's. Each does nothing when its
  // list selects no file.
  if (!ImGui::GetTopMostPopupModal() && !runner_.IsCommandBusy() &&
      ImGui::GetIO().KeyCtrl) {
    if (ImGui::IsKeyPressed(ImGuiKey_T, false))
      unstaged_list_.StageSelected();
    if (ImGui::IsKeyPressed(ImGuiKey_J, false))
      unstaged_list_.RevertSelected();
    if (ImGui::IsKeyPressed(ImGuiKey_U, false))
      staged_list_.UnstageSelected();
  }

  if (!window_focused) {
    ImGui::PushStyleColor(ImGuiCol_TitleBgActive,
                          ImGui::GetStyleColorVec4(ImGuiCol_TitleBg));
  }
  // The frame's content is laid out to fill the window exactly (file panes +
  // commit row), so it never needs to scroll; the inner panes scroll on their
  // own. Suppress the outer scrollbar so none appears around the edges.
  ImGuiWindowFlags flags =
      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
  if (no_focus_on_appearing_) {
    flags |= ImGuiWindowFlags_NoFocusOnAppearing;
    no_focus_on_appearing_ = false;
  }

  if (ImGui::Begin("Commit", &open_, flags)) {
    float avail = ImGui::GetContentRegionAvail().x;
    float avail_h = ImGui::GetContentRegionAvail().y;
    float commit_h = CommitRowHeight();
    // The message box is the item following the pane row, so ItemSpacing.y
    // separates them. Reserving it too leaves the window's own WindowPadding
    // as the only gap below the box, equal to the other three sides.
    float body_h = avail_h - commit_h - ImGui::GetStyle().ItemSpacing.y;
    if (body_h < 0)
      body_h = 0;

    constexpr float kMinPane = 100.0f;
    float sep = GetSeparatorThickness() * ImGui::GetStyle()._MainScale;
    float max_left = avail - sep - kMinPane;
    if (max_left >= kMinPane)
      settings_.commit_window_pane_width =
          std::clamp(settings_.commit_window_pane_width, kMinPane, max_left);
    float left_w = settings_.commit_window_pane_width;

    // The two file lists, stacked, on the left. Like LowerPanel's
    // "lower_part", this is a borderless sizing container: each list draws
    // its own frame, flush against the container's edges. The container and
    // the sections take the window background as their child background, as
    // LowerPanel's does, so the spacing below a section's bar shows it
    // between the bar and the list, as the file tree view's go-to-file bar
    // shows it above the file content.
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImGui::GetColorU32(ImGuiCol_WindowBg));
    ImGui::BeginChild("##files", ImVec2(left_w, body_h), ImGuiChildFlags_None);
    ImGui::PopStyleColor();
    float files_h = ImGui::GetContentRegionAvail().y;
    // The gap between the sections, as wide as the spacing between a
    // section's bar and its list.
    float sep_h = ImGui::GetStyle().ItemSpacing.y;
    float sections_h = files_h - sep_h;
    ImVec2 unstaged_pos = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImGui::GetColorU32(ImGuiCol_WindowBg));
    ImGui::BeginChild("##unstaged", ImVec2(0, sections_h * split_ratio_),
                      ImGuiChildFlags_None);
    ImGui::PopStyleColor();
    RenderUnstagedHeader();
    unstaged_list_.list().Update(ImGui::GetContentRegionAvail().x);
    int clicked = unstaged_list_.list().ConsumeClickedFile();
    if (clicked >= 0 &&
        clicked < static_cast<int>(unstaged_list_.entries().size()))
      ShowPreview(unstaged_list_.entries()[clicked].path, true);
    ImGui::EndChild();

    // The cursor is placed at the section's bottom: the line spacing that
    // would go there is dropped, so the gap below the section is the gap
    // alone, as wide as the bar→list spacing, and the staged section starts
    // right below it, its bar flush as the unstaged one's is.
    ImGui::SetCursorScreenPos(
        ImVec2(ImGui::GetCursorScreenPos().x,
               unstaged_pos.y + sections_h * split_ratio_));

    // The resizable separator between the two sections.
    {
      float sep_w = ImGui::GetContentRegionAvail().x;
      ImVec2 pos = ImGui::GetCursorScreenPos();
      // No line spacing below the gap, so the staged section starts right
      // below it.
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                          ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
      ImGui::InvisibleButton("##hseparator", ImVec2(sep_w, sep_h));
      bool hovered = ImGui::IsItemHovered();
      if (hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
      ImU32 color = (hovered || ImGui::IsItemActive())
                        ? ImGui::GetColorU32(ImGuiCol_SeparatorHovered)
                        : ImGui::GetColorU32(ImGuiCol_WindowBg);
      ImGui::GetWindowDrawList()->AddRectFilled(
          ImVec2(pos.x, pos.y), ImVec2(pos.x + sep_w, pos.y + sep_h), color);
      if (ImGui::IsItemActive()) {
        split_ratio_ += ImGui::GetIO().MouseDelta.y / sections_h;
        split_ratio_ = std::clamp(split_ratio_, 0.1f, 0.9f);
      }
    }

    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImGui::GetColorU32(ImGuiCol_WindowBg));
    ImGui::BeginChild("##staged", ImVec2(0, -FLT_MIN), ImGuiChildFlags_None);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    RenderStagedHeader();
    staged_list_.list().Update(ImGui::GetContentRegionAvail().x);
    clicked = staged_list_.list().ConsumeClickedFile();
    if (clicked >= 0 &&
        clicked < static_cast<int>(staged_list_.entries().size()))
      ShowPreview(staged_list_.entries()[clicked].path, false);
    ImGui::EndChild();
    ImGui::EndChild();
    ImGui::SameLine(0, 0);

    // The separator between the lists and the preview.
    {
      ImVec2 pos = ImGui::GetCursorScreenPos();
      ImGui::InvisibleButton("##separator", ImVec2(sep, body_h));
      bool hovered = ImGui::IsItemHovered();
      if (hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
      ImU32 color = (hovered || ImGui::IsItemActive())
                        ? ImGui::GetColorU32(ImGuiCol_SeparatorHovered)
                        : ImGui::GetColorU32(ImGuiCol_WindowBg);
      ImGui::GetWindowDrawList()->AddRectFilled(
          ImVec2(pos.x, pos.y), ImVec2(pos.x + sep, pos.y + body_h), color);
      if (ImGui::IsItemActive()) {
        settings_.commit_window_pane_width += ImGui::GetIO().MouseDelta.x;
        settings_.commit_window_pane_width =
            std::clamp(settings_.commit_window_pane_width, kMinPane,
                       avail - sep - kMinPane);
      }
    }
    ImGui::SameLine(0, 0);

    // The diff preview of the selected file, on the right. No borders or
    // padding here, so the preview's own TextViewer child draws the only frame
    // and fills this region exactly, as the LowerPanel's diff does.
    ImGui::BeginChild("##preview", ImVec2(0, body_h), ImGuiChildFlags_None);
    ImVec2 preview_anchor = OverlayToolbar::WindowAnchor();
    diff_content_.Update(ImGui::GetContentRegionAvail().x, "");
    ImGui::EndChild();

    // The commit message and button, at the bottom.
    RenderCommitSection(avail);

    // The one mini toolbar, over the preview's top-right corner. Drawn last:
    // it places itself at an absolute position and leaves the cursor there,
    // so nothing may be laid out after it.
    RenderDiffOverlay(preview_anchor);
  }

  ImGuiWindow* win = ImGui::GetCurrentWindow();
  ImVec2 win_pos = win->Pos;
  ImVec2 win_size = win->SizeFull;
  bool collapsed = win->Collapsed;
  ImGui::End();
  settings_.commit_window_x = static_cast<int>(win_pos.x);
  settings_.commit_window_y = static_cast<int>(win_pos.y);
  // A collapsed window's size is just its title bar; keep the last real size.
  if (!collapsed) {
    settings_.commit_window_width = static_cast<int>(win_size.x);
    settings_.commit_window_height = static_cast<int>(win_size.y);
  }
  settings_.commit_window_collapsed = collapsed;
  settings_.commit_window_open = open_;

  if (!window_focused)
    ImGui::PopStyleColor();
}
