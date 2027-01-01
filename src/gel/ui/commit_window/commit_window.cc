// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/commit_window/commit_window.h"

#include <algorithm>
#include <cfloat>
#include <filesystem>
#include <string_view>
#include <system_error>
#include <utility>

#include "base/exec.h"
#include "gel/commands/git_diff.h"
#include "gel/git_repo.h"
#include "gel/persistent_settings.h"
#include "gel/ui/git_cmd_runner.h"
#include "gel/ui/icons.h"
#include "gel/ui/style.h"
#include "gel/ui/utils.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"
#include "third_party/kaliber/base/thread_pool.h"

namespace {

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

// The SHA-1 of the empty tree, the amend base of a root commit, whose parent
// is nothing: git resolves it by its hash, without the object existing in
// the repository. The same constant the file list's external diff uses as a
// root commit's parent.
constexpr std::string_view kEmptyTree =
    "4b825dc642cb6eb9a060e54bf8d69288fbee4904";

// What the amend fetch reads of the commit being amended.
struct AmendInfo {
  // HEAD's commit hash, empty when the repository has no commits.
  std::string head;
  // HEAD's parents, space-separated, empty for a root commit.
  std::string parents;
  // HEAD's message, as it is stored, untrimmed.
  std::string message;
};

// Strips the whitespace git's output ends its values with.
std::string TrimWhitespace(std::string s) {
  size_t first = s.find_first_not_of(" \t\r\n");
  if (first == std::string::npos)
    return {};
  size_t last = s.find_last_not_of(" \t\r\n");
  return s.substr(first, last - first + 1);
}

// Runs "git -C <toplevel> <subcommand>", returning its standard output, or
// nothing when it could not be started or exited badly. For the background
// amend fetches, on a pool thread.
std::string RunGitForAmend(const std::filesystem::path& toplevel,
                           std::vector<std::string> subcommand) {
  std::vector<std::string> args = {"git"};
  if (!toplevel.empty())
    args.insert(args.end(), {"-C", toplevel.string()});
  args.insert(args.end(), subcommand.begin(), subcommand.end());
  Exec exec;
  if (!exec.Start(args))
    return {};
  while (exec.Poll())
    ;
  if (exec.GetStatus() != Exec::Status::EXITED)
    return {};
  return exec.GetOut();
}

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
  // The lists show untracked files from the local changes, and the preview
  // shows the selected one's content, which git diff does not cover.
  preview_diff_.SetReadUntracked(true);
}

CommitWindow::~CommitWindow() = default;

void CommitWindow::Open() {
  show_ = true;
  // The window opens: the first unstaged file is selected and previewed
  // once the listing lands, unless a file is selected by then, the window
  // keeping its selection across closing.
  auto_select_pending_ = true;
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

// File drag and drop

void CommitWindow::DropDraggedFiles(const std::vector<std::string>& paths,
                                    bool released,
                                    bool unstaged) {
  // The release drops the files only on the other section, and only when no
  // command is in flight; a release anywhere else leaves them where they
  // are, as the drag's beginning leaves them.
  if (!released || runner_.IsCommandBusy())
    return;
  const ImVec2& target_min =
      unstaged ? staged_section_min_ : unstaged_section_min_;
  const ImVec2& target_max =
      unstaged ? staged_section_max_ : unstaged_section_max_;
  if (!ImGui::IsMouseHoveringRect(target_min, target_max,
                                  /*clip=*/false))
    return;
  if (unstaged)
    unstaged_list_.StagePaths(paths);
  else
    staged_list_.UnstagePaths(paths);
}

// Data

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

void CommitWindow::AutoSelectFirstUnstaged(bool listing_done) {
  if (!auto_select_pending_)
    return;
  if (!preview_path_.empty()) {
    // A file is selected — the window kept its selection from before it
    // closed — nothing to pick.
    auto_select_pending_ = false;
    return;
  }
  if (!unstaged_list_.entries().empty()) {
    auto_select_pending_ = false;
    // Select the first file and preview it as a click does, exclusive of
    // the staged list's selection as a click makes it.
    unstaged_list_.list().SetSelectedFile(0, true);
    staged_list_.list().ClearSelection();
    ShowPreview(unstaged_list_.entries()[0].path, true);
    return;
  }
  if (listing_done) {
    // The listing landed with no unstaged file to pick. Drop the pending
    // pick rather than leave it armed for a file that may appear from
    // outside the window later.
    auto_select_pending_ = false;
  }
  // Otherwise the listing is still running: the pick waits for it.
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
    if (ImGui::MenuItem("Unstage all")) {
      if (!amend_base_.empty()) {
        // Amending: the index goes back to the amended commit's parent, as
        // the per-file unstage does, instead of to HEAD.
        runner_.Run(
            {"restore", "--source=" + amend_base_, "--staged", "--", "."},
            RefreshScope::kLocal);
      } else {
        // Path-limited, so a merge in progress survives and it works before
        // the first commit.
        runner_.Run({"reset", "--", "."}, RefreshScope::kLocal);
      }
    }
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
    StartAmend();
  } else if (!amend_ && prev_amend) {
    message_ = std::move(saved_message_);
    saved_message_.clear();
    if (!amend_base_.empty())
      DropAmendMode();
  }
  ImGui::Checkbox("Allow empty", &allow_empty_);

  // Nothing is staged against what the commit would record — HEAD, or the
  // amended commit's parent while amending — so it would have nothing to
  // record, and Allow empty commits regardless. A merge may be committed
  // without staged changes, its own changes being what completes it, as
  // git-gui allows.
  std::error_code ec;
  bool merging =
      std::filesystem::exists(git_repo_.git_dir() / "MERGE_HEAD", ec);
  bool nothing_to_commit = staged_list_.entries().empty() && !merging;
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

// Amend

void CommitWindow::RefreshStatus() {
  status_dirty_ = true;
  preview_stale_ = true;
  // While amending, HEAD may have moved: a commit landing ends amend mode,
  // as git-gui's rescan ends it when HEAD is no longer the amended commit.
  if (amend_ && !amend_base_.empty())
    CheckAmendHead();
}

void CommitWindow::StartAmend() {
  // git-gui refuses to amend into a merge in progress: the merge's own
  // commit is what completing it creates, and amending would tangle the
  // two.
  std::error_code ec;
  if (std::filesystem::exists(git_repo_.git_dir() / "MERGE_HEAD", ec)) {
    amend_ = false;
    delegate_.ShowInfoPopup(
        "Cannot amend while merging.",
        "You are currently in the middle of a merge that has not been fully "
        "completed. You cannot amend the prior commit unless you first abort "
        "the current merge activity.");
    return;
  }
  FetchAmendInfo();
}

void CommitWindow::FetchAmendInfo() {
  base::ThreadPool::Get().PostTaskAndReplyWithResult<AmendInfo>(
      HERE,
      [toplevel = git_repo_.toplevel()] {
        AmendInfo info;
        // A repository without commits has no HEAD to amend; rev-parse says
        // so with an empty output.
        info.head = TrimWhitespace(
            RunGitForAmend(toplevel, {"rev-parse", "--verify", "HEAD"}));
        if (!info.head.empty()) {
          info.parents = TrimWhitespace(
              RunGitForAmend(toplevel, {"log", "-1", "--format=%P"}));
          info.message = RunGitForAmend(toplevel, {"log", "-1", "--format=%B"});
        }
        return info;
      },
      [this](AmendInfo info) {
        // Unticked while the fetch was in flight: nothing to apply.
        if (!amend_)
          return;
        if (info.head.empty()) {
          amend_ = false;
          delegate_.ShowInfoPopup(
              "There is nothing to amend.",
              "You are about to create the initial commit. There is no commit "
              "before this to amend.");
          return;
        }
        amend_head_ = info.head;
        // The base the amended commit is made against: its first parent, or
        // the empty tree for a root commit.
        amend_base_ = info.parents.substr(0, info.parents.find(' '));
        if (amend_base_.empty())
          amend_base_ = kEmptyTree;
        if (!info.message.empty())
          message_ = info.message;
        ApplyAmendBase();
      });
}

void CommitWindow::ApplyAmendBase() {
  // The staged column of the listing, the preview's staged diff and the
  // unstage commands all move to the amended commit's parent; the refresh
  // reruns the listing and the preview against it.
  local_changes_.SetStagedBase(amend_base_);
  preview_diff_.SetStagedBase(amend_base_);
  unstaged_list_.SetUnstageBase(amend_base_);
  staged_list_.SetUnstageBase(amend_base_);
  RefreshStatus();
}

void CommitWindow::DropAmendMode() {
  amend_ = false;
  amend_base_.clear();
  amend_head_.clear();
  local_changes_.ClearStagedBase();
  preview_diff_.SetStagedBase({});
  unstaged_list_.ClearUnstageBase();
  staged_list_.ClearUnstageBase();
  RefreshStatus();
}

void CommitWindow::CheckAmendHead() {
  base::ThreadPool::Get().PostTaskAndReplyWithResult<std::string>(
      HERE,
      [toplevel = git_repo_.toplevel()] {
        return TrimWhitespace(
            RunGitForAmend(toplevel, {"rev-parse", "--verify", "HEAD"}));
      },
      [this](std::string head) {
        // Amend mode ended while the check was in flight.
        if (!amend_ || amend_base_.empty())
          return;
        // HEAD is no longer the amended commit: a commit landed — the
        // window's own, which has cleared its message, or an outside one.
        // Amend mode ends, as git-gui's rescan ends it; the drop refreshes
        // the lists and the preview back against HEAD. An unreadable HEAD
        // keeps amend mode, to not drop it on a transient error.
        if (head.empty() || head == amend_head_)
          return;
        DropAmendMode();
      });
}

// The window

void CommitWindow::Update(bool window_focused) {
  if (restore_pending_) {
    restore_pending_ = false;
    if (settings_.commit_window_open) {
      show_ = true;
      // Reopened as it was left, it shouldn't take the keyboard focus.
      no_focus_on_appearing_ = true;
      // Opened as it was left: the first unstaged file is picked when no
      // file is selected, as when it is opened from closed (Open()).
      auto_select_pending_ = true;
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
  bool listing_done = local_changes_.Update();

  preview_diff_.Update();
  // The worker's reset merges into the content next frame, as in the main
  // window's diff: it is what arms a scroll anchor captured before a re-run
  // (e.g. for a lines-of-context change) so it can be restored once the new
  // content covering it has been parsed.
  if (preview_diff_.DidClear())
    diff_content_.Reset();
  SyncLists();
  // The window opened with no file selected yet: the first unstaged file is
  // picked once the listing lands.
  AutoSelectFirstUnstaged(listing_done);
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
    ImGui::BeginChild(
        "##unstaged",
        ImVec2(0, sections_h * settings_.commit_window_split_ratio),
        ImGuiChildFlags_None);
    ImGui::PopStyleColor();
    RenderUnstagedHeader();
    unstaged_list_.list().Update(ImGui::GetContentRegionAvail().x);
    int clicked = unstaged_list_.list().ConsumeClickedFile();
    if (clicked >= 0 &&
        clicked < static_cast<int>(unstaged_list_.entries().size())) {
      ShowPreview(unstaged_list_.entries()[clicked].path, true);
      // The preview shows one file, so the two lists' selections are
      // exclusive: selecting a file here clears the staged list's selection,
      // and the one highlight left says which file the preview shows.
      staged_list_.list().ClearSelection();
    }
    // The section's bounds, kept for the drag-and-drop hit test.
    ImRect unstaged_bounds = ImGui::GetCurrentWindow()->Rect();
    unstaged_section_min_ = unstaged_bounds.Min;
    unstaged_section_max_ = unstaged_bounds.Max;
    ImGui::EndChild();

    // The cursor is placed at the section's bottom: the line spacing that
    // would go there is dropped, so the gap below the section is the gap
    // alone, as wide as the bar→list spacing, and the staged section starts
    // right below it, its bar flush as the unstaged one's is.
    ImGui::SetCursorScreenPos(ImVec2(
        ImGui::GetCursorScreenPos().x,
        unstaged_pos.y + sections_h * settings_.commit_window_split_ratio));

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
        settings_.commit_window_split_ratio +=
            ImGui::GetIO().MouseDelta.y / sections_h;
        settings_.commit_window_split_ratio =
            std::clamp(settings_.commit_window_split_ratio, 0.1f, 0.9f);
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
        clicked < static_cast<int>(staged_list_.entries().size())) {
      ShowPreview(staged_list_.entries()[clicked].path, false);
      // Selecting a file here clears the unstaged list's selection, as the
      // unstaged side does to this one.
      unstaged_list_.list().ClearSelection();
    }
    ImRect staged_bounds = ImGui::GetCurrentWindow()->Rect();
    staged_section_min_ = staged_bounds.Min;
    staged_section_max_ = staged_bounds.Max;
    ImGui::EndChild();
    ImGui::EndChild();

    // The section a drag in progress would drop onto is outlined while the
    // mouse is over it, and the drag's label follows the mouse. Both go on
    // the foreground draw list from here, the window's top level: a command
    // added to the list from a child window's context never reaches the
    // screen. The lists own the drag, so its state is read from them here;
    // whichever list ended its drag runs the drop.
    SideList* dragging = nullptr;
    if (unstaged_list_.list().IsFileDragActive())
      dragging = &unstaged_list_;
    else if (staged_list_.list().IsFileDragActive())
      dragging = &staged_list_;
    if (dragging) {
      const bool from_unstaged = dragging == &unstaged_list_;
      const ImVec2& target_min =
          from_unstaged ? staged_section_min_ : unstaged_section_min_;
      const ImVec2& target_max =
          from_unstaged ? staged_section_max_ : unstaged_section_max_;
      ImDrawList* dl = ImGui::GetForegroundDrawList();
      if (ImGui::IsMouseHoveringRect(target_min, target_max,
                                     /*clip=*/false)) {
        ImU32 accent = ResolveColor(ColorId::kBlue);
        dl->AddRectFilled(target_min, target_max,
                          (accent & 0x00FFFFFFu) | (28u << 24));
        dl->AddRect(target_min, target_max, accent, 0.0f,
                    1.5f * ImGui::GetStyle()._MainScale);
      }
      dragging->list().RenderDragGhostLabel(dl,
                                            dragging->list().DragGrabOffset(),
                                            dragging->list().DraggedPaths());
    }
    std::vector<std::string> dragged;
    bool released = false;
    if (unstaged_list_.list().ConsumeDragEnded(dragged, released))
      DropDraggedFiles(dragged, released, /*unstaged=*/true);
    else if (staged_list_.list().ConsumeDragEnded(dragged, released))
      DropDraggedFiles(dragged, released, /*unstaged=*/false);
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
