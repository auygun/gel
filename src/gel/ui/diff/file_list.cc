// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/diff/file_list.h"

#include <algorithm>
#include <string_view>
#include <vector>

#include "gel/commands/git_diff.h"
#include "gel/commands/git_log.h"
#include "gel/persistent_settings.h"
#include "gel/ui/git_cmd_runner.h"
#include "gel/ui/modules/image_view.h"
#include "gel/ui/style.h"
#include "gel/ui/utils.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"

namespace {

// The status letter and color a file row shows for |status|.
struct StatusLook {
  char letter;
  ColorId color;
};

StatusLook StatusLookUp(FileStatus status) {
  switch (status) {
    case FileStatus::kAdded:
      return {'A', ColorId::kGreen};
    case FileStatus::kDeleted:
      return {'D', ColorId::kRed};
    case FileStatus::kRenamed:
      return {'R', ColorId::kBlue};
    case FileStatus::kCopied:
      return {'C', ColorId::kCyan};
    case FileStatus::kSubmodule:
      return {'S', ColorId::kMagenta};
    default:
      return {'M', ColorId::kYellow};
  }
}

// Arms box-selection from a press that did not go through a multi-select
// item — a directory row's, whose click must not clear the selection the way
// the multi-selection footer's press handling would. The state is set the way
// the footer arms it for items, through an imgui-internal helper.
void ArmBoxSelect() {
  ImGuiContext& g = *ImGui::GetCurrentContext();
  ImGuiBoxSelectState* bs = &g.BoxSelectState;
  bs->ID = ImGui::GetID("##BoxSelect");
  bs->IsStarting = true;
  bs->IsStartedFromVoid = true;
  bs->IsStartedSetNavIdOnce = true;
  bs->KeyMods = g.IO.KeyMods;
  bs->StartPosRel = bs->EndPosRel =
      ImGui::WindowPosAbsToRel(ImGui::GetCurrentWindow(), g.IO.MousePos);
  bs->ScrollAccum = ImVec2(0.0f, 0.0f);
}

// Renders one menu item per index stage of an unmerged file. Returns the
// stage of the clicked one (1 base, 2 ours, 3 theirs), or 0.
int StageMenuItems() {
  int picked = 0;
  if (ImGui::MenuItem("Base"))
    picked = 1;
  if (ImGui::MenuItem("Ours"))
    picked = 2;
  if (ImGui::MenuItem("Theirs"))
    picked = 3;
  return picked;
}

}  // namespace

FileList::FileList(Delegate& delegate,
                   FileListSource& source,
                   GitLog* git_log,
                   GitCmdRunner& runner,
                   PersistentSettings& settings,
                   bool multi_select)
    : delegate_(delegate),
      source_(source),
      git_log_(git_log),
      runner_(runner),
      settings_(settings),
      multi_select_(multi_select),
      tree_view_flag_(&settings.file_list_tree) {}

void FileList::Reset() {
  selected_file_ = -1;
  multi_selection_.Clear();
  tree_.Clear();
}

void FileList::ClearSelection() {
  selected_file_ = -1;
  multi_selection_.Clear();
}

std::vector<std::string> FileList::GetCommitParents(
    const std::string& commit) const {
  // Taken from the diff header rather than the log, whose parents are
  // rewritten when a path filter is active.
  std::vector<std::string> parents;
  auto files = source_.GetFileList();
  auto content = source_.GetDiffContent();
  // The diff may still show the previously selected commit.
  if (files.empty() || files[0].status != FileStatus::kCommit ||
      content.empty() || content[0] != "commit " + commit)
    return parents;
  size_t end = files.size() > 1 ? files[1].start_line : content.size();
  for (size_t i = 1; i < end && i < content.size(); i++) {
    if (content[i].starts_with("Parent: "))
      parents.push_back(content[i].substr(8));
    else if (!parents.empty())
      break;
  }
  return parents;
}

int FileList::ParentMenuItems(const std::vector<std::string>& parents) const {
  std::span<const GitLog::CommitInfo> commits =
      git_log_ ? git_log_->GetCommits() : std::span<const GitLog::CommitInfo>{};
  int picked = 0;
  for (size_t i = 0; i < parents.size(); i++) {
    const std::string& hash = parents[i];
    std::string label =
        "Parent " + std::to_string(i + 1) + "  " + hash.substr(0, 7);
    // The subject is only known for parents in the loaded history.
    auto it = std::find_if(commits.begin(), commits.end(),
                           [&](const auto& c) { return c.commit == hash; });
    if (it != commits.end() && !it->message.empty())
      label += "  " + it->message[0];
    if (ImGui::MenuItem(label.c_str()))
      picked = static_cast<int>(i) + 1;
  }
  return picked;
}

int FileList::ConsumeClickedFile() {
  int f = clicked_file_;
  clicked_file_ = -1;
  return f;
}

void FileList::SetSelectedFile(int index, bool scroll_into_view) {
  selected_file_ = index;
  if (scroll_into_view)
    scroll_file_list_ = true;
  if (multi_select_ && multi_selection_.Size <= 1 &&
      (delegate_.IsUnstagedSelected() || delegate_.IsStagedSelected())) {
    multi_selection_.Clear();
    if (index >= 0)
      multi_selection_.SetItemSelected(static_cast<ImGuiID>(index), true);
  }
}

void FileList::ScrollToSelected() {
  scroll_file_list_ = true;
}

std::vector<int> FileList::GetSelectedFileIndices() {
  std::vector<int> indices;
  if (multi_selection_.Size > 0) {
    void* it = nullptr;
    ImGuiID id;
    while (multi_selection_.GetNextSelectedItem(&it, &id))
      indices.push_back(static_cast<int>(id));
  } else if (selected_file_ >= 0) {
    indices.push_back(selected_file_);
  }
  return indices;
}

std::vector<std::string> FileList::GetSelectedPaths() {
  auto files = source_.GetFileList();
  std::vector<std::string> paths;
  for (int idx : GetSelectedFileIndices()) {
    if (idx < 0 || idx >= static_cast<int>(files.size()))
      continue;
    if (files[idx].status == FileStatus::kCommit)
      continue;
    paths.push_back(files[idx].path);
  }
  return paths;
}

void FileList::SyncTree(std::span<const FileEntry> files) {
  int count = static_cast<int>(files.size());
  if (count < tree_.item_count())
    tree_.Clear();
  // The commit header is shown at the top level.
  for (int i = tree_.item_count(); i < count; i++)
    tree_.Add(files[i].status == FileStatus::kCommit ? std::string_view()
                                                     : files[i].path);
  tree_.FlattenIfDirty();
}

void FileList::SetAllDirsOpen(bool open) {
  tree_.SetAllDirsOpen(open);
  // Keep the selected file, or the directory now hiding it, in view.
  ScrollToSelected();
}

ImGuiID FileList::RowToStorageId(int row) const {
  auto rows = tree_.rows();
  int item =
      row >= 0 && row < static_cast<int>(rows.size()) ? rows[row].item : -1;
  return item >= 0 ? static_cast<ImGuiID>(item)
                   : kDirRowIdFlag | static_cast<ImGuiID>(row);
}

void FileList::ApplySelectionRequests(ImGuiMultiSelectIO* ms_io, bool tree) {
  // Selection is keyed by file index. In the tree view, selection user data
  // is the row instead, so translate it.
  if (tree) {
    multi_selection_.UserData = this;
    multi_selection_.AdapterIndexToStorageId =
        [](ImGuiSelectionBasicStorage* self, int row) {
          return static_cast<FileList*>(self->UserData)->RowToStorageId(row);
        };
  } else {
    multi_selection_.AdapterIndexToStorageId = [](ImGuiSelectionBasicStorage*,
                                                  int index) {
      return static_cast<ImGuiID>(index);
    };
  }
  multi_selection_.ApplyRequests(ms_io);
  if (!tree || ms_io->Requests.empty())
    return;
  // Directory rows are not selectable.
  std::vector<ImGuiID> dir_ids;
  void* it = nullptr;
  ImGuiID id;
  while (multi_selection_.GetNextSelectedItem(&it, &id)) {
    if (id & kDirRowIdFlag)
      dir_ids.push_back(id);
  }
  for (ImGuiID dir_id : dir_ids)
    multi_selection_.SetItemSelected(dir_id, false);
  // Select all also selects files hidden in collapsed directories.
  for (const ImGuiSelectionRequest& req : ms_io->Requests) {
    if (req.Type == ImGuiSelectionRequestType_SetAll && req.Selected) {
      for (int i = 0; i < file_count_; i++)
        multi_selection_.SetItemSelected(static_cast<ImGuiID>(i), true);
      break;
    }
  }
}

void FileList::RenderFileContextMenu(std::span<const FileEntry> files,
                                     int index,
                                     bool is_multi,
                                     bool is_unstaged,
                                     bool is_staged) {
  const FileEntry& entry = files[index];
  if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##ctx_menu_esc"),
                       ImGuiInputFlags_LockThisFrame);
    ImGui::CloseCurrentPopup();
  }
  // The multi-select lists do not set the selected file here: the right-click
  // already selected this file through the multi-select request path, and
  // re-asserting it every frame the menu is open would fight the commit
  // window's exclusivity, which clears the other list's selection — a
  // still-open menu would put its file back, and ResyncSide would restore it
  // on the next refresh. The single-select main window's right-click does not
  // select through a request, so it sets the selected file here.
  if (!is_multi && selected_file_ != index)
    selected_file_ = index;
  std::span<const GitLog::CommitInfo> commits =
      git_log_ ? git_log_->GetCommits() : std::span<const GitLog::CommitInfo>{};
  int ci = delegate_.GetSelectedCommitIndex();
  bool has_commit = ci >= 0 && ci < static_cast<int>(commits.size());
  // git diff shows an unmerged file as a combined diff, which it never hands
  // to an external tool. Its working tree file is compared against a stage
  // picked from a submenu instead. Nothing of it is staged yet.
  bool is_conflict = is_unstaged && entry.unmerged;
  bool can_diff = has_commit || is_unstaged || (is_staged && !entry.unmerged);
  bool multi_selected = is_multi && multi_selection_.Size > 1;
  // A merge commit is compared against a parent picked from a
  // submenu, any other commit against its only parent.
  std::vector<std::string> parents;
  if (has_commit)
    parents = GetCommitParents(commits[ci].commit);
  bool is_merge = parents.size() > 1;

  // |parent| is 1-based, 0 for a commit with no parents. For an unmerged
  // file, it is the stage to compare against.
  auto external_diff = [&](int parent) {
    std::vector<std::string> args = {"difftool", "--no-prompt"};
    if (settings_.diff_tool[0])
      args.push_back(std::string("--tool=") + settings_.diff_tool);
    if (is_conflict)
      args.emplace_back(parent == 1   ? "--base"
                        : parent == 2 ? "--ours"
                                      : "--theirs");
    else if (is_staged) {
      args.emplace_back("--cached");
      // The base commit the staged diff is taken against: HEAD, or the
      // amended commit's parent while amending.
      args.push_back(delegate_.StagedOldRef());
    } else if (!is_unstaged) {
      // SHA-1 of the empty tree, used as parent for root commits.
      args.push_back(parent > 0
                         ? commits[ci].commit + "^" + std::to_string(parent)
                         : "4b825dc642cb6eb9a060e54bf8d69288fbee4904");
      args.push_back(commits[ci].commit);
    }
    args.emplace_back("--");
    args.emplace_back(is_unstaged || is_staged ? entry.path
                                               : ":/" + entry.path);
    runner_.Spawn(std::move(args));
  };
  auto visual_diff = [&](int parent) {
    std::string old_ref;
    std::string new_ref;
    bool new_from_worktree = false;
    if (is_unstaged) {
      // ":2:" names the ours stage of an unmerged file, ":" stage 0.
      old_ref = is_conflict ? ":" + std::to_string(parent) + ":" : ":";
      new_from_worktree = true;
    } else if (is_staged) {
      // The base commit the staged diff is taken against: HEAD, or the
      // amended commit's parent while amending.
      old_ref = delegate_.StagedOldRef();
      new_ref = ":";
    } else {
      // In a merge, a file added relative to the first parent can
      // still exist in the others. A missing one shows as no image.
      old_ref = (entry.status == FileStatus::kAdded && !is_merge) || parent == 0
                    ? ""
                    : commits[ci].commit + "^" + std::to_string(parent);
      new_ref = entry.status == FileStatus::kDeleted ? "" : commits[ci].commit;
    }
    delegate_.OnShowImageDiff(old_ref, new_ref, entry.path, new_from_worktree);
  };
  int only_parent =
      !parents.empty() || (has_commit && !commits[ci].parents.empty()) ? 1 : 0;

  if (is_conflict) {
    if (ImGui::BeginMenu("External diff", !multi_selected)) {
      if (int stage = StageMenuItems(); stage > 0)
        external_diff(stage);
      ImGui::EndMenu();
    }
  } else if (is_merge) {
    if (ImGui::BeginMenu("External diff", !multi_selected)) {
      if (int parent = ParentMenuItems(parents); parent > 0)
        external_diff(parent);
      ImGui::EndMenu();
    }
  } else if (ImGui::MenuItem("External diff", nullptr, false,
                             can_diff && !multi_selected)) {
    external_diff(only_parent);
  }
  if (IsImageFile(entry.path)) {
    if (is_conflict) {
      if (ImGui::BeginMenu("Visual diff", !multi_selected)) {
        if (int stage = StageMenuItems(); stage > 0)
          visual_diff(stage);
        ImGui::EndMenu();
      }
    } else if (is_merge) {
      if (ImGui::BeginMenu("Visual diff", !multi_selected)) {
        if (int parent = ParentMenuItems(parents); parent > 0)
          visual_diff(parent);
        ImGui::EndMenu();
      }
    } else if (ImGui::MenuItem("Visual diff", nullptr, false,
                               can_diff && !multi_selected)) {
      visual_diff(only_parent);
    }
  }
  if (ImGui::MenuItem(multi_selected ? "Search commits touching paths"
                                     : "Search commits touching path")) {
    if (multi_selected)
      delegate_.OnSearchTouchingPaths(GetSelectedPaths());
    else
      delegate_.OnSearchTouchingPaths({entry.path});
  }
  if (ImGui::MenuItem("Copy path")) {
    if (multi_selected) {
      auto paths = GetSelectedPaths();
      std::string joined;
      for (auto& p : paths) {
        if (!joined.empty())
          joined += ' ';
        joined += p;
      }
      ImGui::SetClipboardText(joined.c_str());
    } else {
      ImGui::SetClipboardText(entry.path.c_str());
    }
  }
  if (entry.status == FileStatus::kSubmodule) {
    bool checked_out = delegate_.IsSubmoduleCheckedOut(entry.path);
    if (ImGui::MenuItem("Open in new window", nullptr, false,
                        checked_out && !multi_selected))
      delegate_.OnOpenSubmoduleRequested(entry.path);
    if (!checked_out &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal |
                             ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip("The submodule is not checked out");
  }
  if (is_multi) {
    ImGui::Separator();
    if (ImGui::MenuItem("Select All")) {
      for (int si = 0; si < file_count_; si++)
        multi_selection_.SetItemSelected(static_cast<ImGuiID>(si), true);
    }
  }
  // The staging section — stage, revert, unstage — belongs to the hosts that
  // stage through the list, the commit window's; its delegate renders it, and
  // stays out for the rest, as the main window's is.
  if (is_unstaged || is_staged)
    delegate_.RenderStagingMenuItems(is_unstaged, is_staged);
}

void FileList::RenderFileRow(std::span<const FileEntry> files,
                             int index,
                             int row,
                             float text_offset,
                             const char* label,
                             bool is_multi,
                             bool is_unstaged,
                             bool is_staged) {
  const FileEntry& entry = files[index];

  ImGui::PushID(index);

  if (is_multi)
    ImGui::SetNextItemSelectionUserData(row);

  ImVec2 cursor = ImGui::GetCursorScreenPos();
  bool item_selected =
      is_multi ? multi_selection_.Contains(static_cast<ImGuiID>(index))
               : selected_file_ == index;
  if (ImGui::Selectable("##file", item_selected,
                        ImGuiSelectableFlags_AllowOverlap)) {
    selected_file_ = index;
    clicked_file_ = index;
  }
  // A left press on a selected row starts a potential drag, which
  // Update()'s drag state turns into one once the mouse has moved past the
  // drag threshold: the drag moves the selection the row belongs to. An
  // unselected row is left to box-selection instead — pressing it selects it
  // and the drag that follows draws the selection rectangle and picks up
  // what it covers, as it always did — so only a press landing on the
  // selection starts a drag here; the selection itself lands at the end of
  // the frame, so an unselected row does not count as selected yet.
  if (delegate_.IsFileDragEnabled() && ImGui::IsItemHovered() &&
      ImGui::IsMouseClicked(0) &&
      multi_selection_.Contains(static_cast<ImGuiID>(index))) {
    drag_candidate_ = index;
    // Where in the row the press landed, for the drag ghost's anchoring.
    ImVec2 mouse = ImGui::GetIO().MousePos;
    ImVec2 row_min = ImGui::GetItemRectMin();
    drag_grab_offset_ = ImVec2(mouse.x - row_min.x, mouse.y - row_min.y);
  }
  bool is_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip);

  // Right-click context menu for file entries.
  if (entry.status != FileStatus::kCommit && ImGui::BeginPopupContextItem()) {
    RenderFileContextMenu(files, index, is_multi, is_unstaged, is_staged);
    ImGui::EndPopup();
  }

  // Render the status letter and filename on top of the selectable.
  ImGui::SetCursorScreenPos(cursor);
  float available_width = ImGui::GetContentRegionAvail().x;
  ImGui::SetCursorScreenPos(ImVec2(cursor.x + text_offset, cursor.y));

  if (entry.status == FileStatus::kCommit) {
    ImGui::TextUnformatted(label);
  } else {
    StatusLook look = StatusLookUp(entry.status);
    std::string status_letter(1, look.letter);
    ImU32 status_color = ResolveColor(look.color);

    ImGui::PushStyleColor(ImGuiCol_Text, status_color);
    ImGui::TextUnformatted(status_letter.c_str());
    ImGui::PopStyleColor();

    ImGui::SameLine();

    ImGui::TextUnformatted(label);
  }

  if (is_hovered) {
    float content_width = text_offset + ImGui::CalcTextSize(label).x;
    if (entry.status != FileStatus::kCommit)
      content_width +=
          ImGui::CalcTextSize("M").x + ImGui::GetStyle().ItemSpacing.x;
    if (content_width > available_width)
      ImGui::SetTooltip("%s", entry.path.c_str());
  }

  ImGui::PopID();
}

void FileList::Update(float width) {
  // Advances the drag before anything else: activating or ending it this
  // frame also decides whether box-selection is suppressed below, and the
  // press that starts a drag happened on an earlier frame.
  if (drag_candidate_ >= 0 || drag_active_)
    UpdateDragState();

  bool tree = *tree_view_flag_;
  // Separate windows, so that ImGui's per-window multi-selection state (e.g.
  // the shift+click range anchor, which is a row index) isn't shared between
  // the two views.
  if (ImGui::BeginChild(tree ? "file_tree" : "file_list",
                        ImVec2(width, -FLT_MIN), ImGuiChildFlags_Borders,
                        ImGuiWindowFlags_HorizontalScrollbar)) {
    auto files = source_.GetFileList();
    bool is_unstaged = delegate_.IsUnstagedSelected();
    bool is_staged = delegate_.IsStagedSelected();
    // Multi-selection is for hosts acting on the selection themselves, the
    // commit window's staging; the rest select one file at a time, as in a
    // commit's file list.
    bool is_multi = multi_select_ && (is_unstaged || is_staged);

    ImGuiID active_id = ImGui::GetActiveID();
    ImGuiID scrollbar_id =
        ImGui::GetWindowScrollbarID(ImGui::GetCurrentWindowRead(), ImGuiAxis_Y);
    bool scrollbar_active = active_id && active_id == scrollbar_id;

    // Freeze the item count while the scrollbar is held to prevent jumps.
    // Always clamp to the actual size to avoid out-of-bounds access when the
    // content is cleared (e.g. F5 refresh) while the scrollbar is held.
    if (!scrollbar_active)
      file_count_ = static_cast<int>(files.size());
    else
      file_count_ = std::min(file_count_, static_cast<int>(files.size()));

    if (tree)
      SyncTree(files.first(file_count_));
    auto tree_rows = tree_.rows();
    int row_count = tree ? static_cast<int>(tree_rows.size()) : file_count_;

    // The row showing the selected file. In the tree view, this is the
    // collapsed directory the file is hidden in, if any.
    int selected_row = -1;
    if (selected_file_ >= 0 && selected_file_ < file_count_)
      selected_row = tree ? tree_.RowOfItem(selected_file_) : selected_file_;

    ImGuiMultiSelectIO* ms_io = nullptr;
    if (is_multi) {
      ImGuiMultiSelectFlags flags = ImGuiMultiSelectFlags_BoxSelect1d;
      // A drag in progress owns the mouse: box-selection, which the press
      // that started the drag armed, would otherwise run alongside it and
      // fight the drag for the selection.
      if (drag_active_)
        flags &= ~ImGuiMultiSelectFlags_BoxSelect1d;
      ms_io = ImGui::BeginMultiSelect(flags, multi_selection_.Size, row_count);
      ApplySelectionRequests(ms_io, tree);
    }

    if (tree)
      tree_.BeginStickyRows();
    ImGuiListClipper clipper;
    clipper.Begin(row_count);

    // Ensure the selected row is rendered so we can scroll to it.
    if (scroll_file_list_ && selected_row >= 0 && selected_row < row_count)
      clipper.IncludeItemByIndex(selected_row);
    if (is_multi && ms_io) {
      int src = static_cast<int>(ms_io->RangeSrcItem);
      if (src >= 0 && src < row_count)
        clipper.IncludeItemByIndex(src);
    }

    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++) {
        if (!tree) {
          if (row >= static_cast<int>(files.size()))
            break;
          RenderFileRow(files, row, row, 0.0f, files[row].path.c_str(),
                        is_multi, is_unstaged, is_staged);
        } else if (int item = tree_rows[row].item; item >= 0) {
          RenderFileRow(files, item, row,
                        PathTree::ItemTextOffset(tree_rows[row].depth),
                        PathTree::ItemName(files[item].path), is_multi,
                        is_unstaged, is_staged);
        } else {
          // Not a multi-select item, so clicking it leaves the file selection
          // alone; a press on it still starts box-selection, as pressing a
          // file row does, so the gesture works from directory names too. The
          // press-down is reported separately from the click: the row's
          // selectable reports its click on release, too late to arm.
          bool dir_down = false;
          tree_.RenderDirRow(tree_rows[row], row == selected_row, &dir_down);
          if (is_multi && dir_down)
            ArmBoxSelect();
        }

        // Keep the auto-selected file visible when scrolling through diff
        // content.
        if (row == selected_row && scroll_file_list_) {
          ImGui::SetScrollHereY();
          scroll_file_list_ = false;
        }
      }
    }
    if (tree)
      tree_.EndStickyRows();

    if (is_multi) {
      ms_io = ImGui::EndMultiSelect();
      ApplySelectionRequests(ms_io, tree);
    }

    // Apply directories expanded or collapsed this frame.
    if (tree)
      tree_.FlattenIfDirty();
  }
  ImGui::EndChild();
}

void FileList::UpdateDragState() {
  ImGuiIO& io = ImGui::GetIO();
  if (drag_active_) {
    // Escape cancels the drag, dropping nothing. A mouse-up the frames
    // missed — the window losing focus, say — cancels it too, rather than
    // leaving the drag hanging over a release that never comes.
    bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape);
    bool released = !escape && io.MouseReleased[0];
    if (escape || released || !io.MouseDown[0]) {
      // The end waits for the host to consume it, rather than being pushed
      // into a delegate: the host reads the lists' drag state each frame.
      drag_ended_ = true;
      drag_ended_released_ = released;
      drag_ended_paths_ = std::move(drag_paths_);
      drag_paths_.clear();
      drag_active_ = false;
    }
    return;
  }
  // The press on a row: a release before the mouse moves past the drag
  // threshold was a click, not a drag.
  if (!io.MouseDown[0]) {
    drag_candidate_ = -1;
    return;
  }
  if (!ImGui::IsMouseDragPastThreshold(0))
    return;
  // The press became a drag of the selection the grabbed row belongs to: the
  // whole multi-selection when the row is part of one, the row alone
  // otherwise.
  drag_candidate_ = -1;
  drag_paths_ = GetSelectedPaths();
  if (drag_paths_.empty())
    return;
  drag_active_ = true;
}

bool FileList::ConsumeDragEnded(std::vector<std::string>& paths,
                                bool& released) {
  if (!drag_ended_)
    return false;
  paths = std::move(drag_ended_paths_);
  drag_ended_paths_.clear();
  released = drag_ended_released_;
  drag_ended_ = false;
  return true;
}

void FileList::RenderDragGhostLabel(
    ImDrawList* dl,
    const ImVec2& grab_offset,
    const std::vector<std::string>& paths) const {
  // The dragged file's status letter and path, as the row shows them, or the
  // count when several files are dragged.
  std::string letter;
  ImU32 status_col = 0;
  std::string label =
      paths.size() == 1 ? paths[0] : std::to_string(paths.size()) + " files";
  if (paths.size() == 1) {
    auto files = source_.GetFileList();
    for (const FileEntry& f : files) {
      if (f.path == paths[0]) {
        StatusLook look = StatusLookUp(f.status);
        letter = std::string(1, look.letter);
        status_col = ResolveColor(look.color);
        break;
      }
    }
    // A long path is cut to keep the label readable.
    const float max_w = 480.0f;
    if (ImGui::CalcTextSize(label.c_str()).x > max_w) {
      while (!label.empty() &&
             ImGui::CalcTextSize((label + "\u2026").c_str()).x > max_w)
        label.pop_back();
      label += "\u2026";
    }
  }

  float pad_x = ImGui::GetFontSize() * 0.3f;
  float pad_y = ImGui::GetFontSize() * 0.15f;
  float spacing = ImGui::GetStyle().ItemSpacing.x;
  ImVec2 label_size = ImGui::CalcTextSize(label.c_str());
  float letter_w =
      letter.empty() ? 0.0f : ImGui::CalcTextSize(letter.c_str()).x;
  ImVec2 size(letter_w + (letter.empty() ? 0.0f : spacing) + label_size.x +
                  2.0f * pad_x,
              label_size.y + 2.0f * pad_y);

  // The point the mouse grabbed the row at stays under the mouse, clamped
  // into the label, which stays on the display.
  ImVec2 off(std::clamp(grab_offset.x, 0.0f, size.x),
             std::clamp(grab_offset.y, 0.0f, size.y));
  ImVec2 mouse = ImGui::GetIO().MousePos;
  ImVec2 display = ImGui::GetIO().DisplaySize;
  ImVec2 pos(std::clamp(mouse.x - off.x, 0.0f, display.x - size.x),
             std::clamp(mouse.y - off.y, 0.0f, display.y - size.y));
  ImVec2 max(pos.x + size.x, pos.y + size.y);

  // A dragged file carries its own status color, as a dragged branch or tag
  // label carries its kind's; the count label stays neutral.
  ImU32 bg;
  ImU32 border;
  if (!letter.empty()) {
    bg = (status_col & 0x00FFFFFFu) | (60u << 24);
    border = status_col;
  } else {
    bg = ImGui::GetColorU32(ImGuiCol_PopupBg);
    border = ImGui::GetColorU32(ImGuiCol_Border);
  }
  float rounding = ImGui::GetStyle().FrameRounding;
  dl->AddRectFilled(pos, max, bg, rounding);
  dl->AddRect(pos, max, border, rounding);
  ImVec2 text_pos(pos.x + pad_x, pos.y + pad_y);
  if (!letter.empty()) {
    dl->AddText(text_pos, status_col, letter.c_str());
    dl->AddText(ImVec2(text_pos.x + letter_w + spacing, text_pos.y),
                ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
  } else {
    dl->AddText(text_pos, ImGui::GetColorU32(ImGuiCol_Text), label.c_str());
  }
}
