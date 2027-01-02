// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/modules/path_tree.h"

#include <algorithm>
#include <cmath>

#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"
#include "third_party/kaliber/base/thread_pool.h"

namespace {

// Indentation per depth level, relative to the font size.
constexpr float kIndent = 0.75f;

// Sticky scroll limits, as VS Code's defaults: the number of rows, and the
// fraction of the window's height they may take.
constexpr int kMaxStickyRows = 7;
constexpr float kMaxStickyHeight = 0.4f;

// Height of the shadow below the sticky rows, relative to the font size.
constexpr float kStickyShadow = 0.4f;

}  // namespace

PathTree::PathTree(bool dirs_open_by_default)
    : dirs_open_by_default_(dirs_open_by_default) {}

void PathTree::Clear() {
  if (!dirs_.empty()) {
    // Free the old tree on the thread pool so that a huge one doesn't stall
    // the main thread.
    base::ThreadPool::Get().PostTask(
        HERE, [d = std::move(dirs_), m = std::move(dir_index_)]() {});
  }
  dirs_.clear();
  dir_index_.clear();
  rows_.clear();
  item_row_.clear();
  dirty_ = true;
}

void PathTree::Add(std::string_view path) {
  if (dirs_.empty())
    dirs_.emplace_back();  // Root.

  int index = item_count();

  // Find the deepest existing directory of the item and create the missing
  // ones below it.
  int parent = 0;
  int child = index;
  int dir = 0;
  for (size_t slash = path.find('/'); slash != std::string_view::npos;
       slash = path.find('/', slash + 1)) {
    std::string_view dir_path = path.substr(0, slash);
    if (child == index) {
      if (auto it = dir_index_.find(dir_path); it != dir_index_.end()) {
        dir = parent = it->second;
        continue;
      }
    }
    int new_dir = static_cast<int>(dirs_.size());
    Dir& d = dirs_.emplace_back();
    d.path = dir_path;
    d.parent = dir;
    d.open = dirs_open_by_default_ != toggled_dirs_.contains(dir_path);
    dir_index_.emplace(d.path, new_dir);
    if (child == index)
      child = ~new_dir;  // Topmost new directory.
    else
      dirs_[dir].children.push_back(~new_dir);
    dir = new_dir;
  }
  if (dir != parent)
    dirs_[dir].children.push_back(index);

  // A directory whose only child is a directory is folded into one row with
  // it. Adding a second child unfolds it.
  Dir& p = dirs_[parent];
  bool unfolds = parent != 0 && p.children.size() == 1 && p.children[0] < 0;
  p.children.push_back(child);
  item_row_.push_back(-1);
  if (dirty_)
    return;

  // Hidden in a collapsed directory: no rows change.
  if (parent != 0 && (!p.visible || (!unfolds && !p.open))) {
    HideChild(child, p.row);
    return;
  }

  // Rows can only be updated in place if they change at the end. In
  // depth-first order, the subtree of a directory is at the end if it and
  // all its ancestors are the last child of their parent.
  for (int d = parent; d != 0; d = dirs_[d].parent) {
    if (dirs_[dirs_[d].parent].children.back() != ~d) {
      dirty_ = true;
      return;
    }
  }

  if (unfolds) {
    // Reflatten the row |parent| was folded into, from the first directory
    // of the fold.
    int first = parent;
    while (dirs_[first].parent != 0 &&
           dirs_[dirs_[first].parent].children.size() == 1)
      first = dirs_[first].parent;
    int row = p.row;
    int depth = rows_[row].depth;
    int parent_row = rows_[row].parent;
    rows_.resize(row);
    FlattenChild(~first, depth, parent_row);
    ExtendToEnd(parent_row);
    return;
  }

  int parent_row = parent == 0 ? -1 : p.row;
  FlattenChild(child, parent == 0 ? 0 : rows_[p.row].depth + 1, parent_row);
  ExtendToEnd(parent_row);
}

void PathTree::FlattenIfDirty() {
  if (dirty_)
    Flatten();
}

int PathTree::RowOfItem(int item) const {
  return item >= 0 && item < item_count() ? item_row_[item] : -1;
}

void PathTree::Flatten() {
  dirty_ = false;
  rows_.clear();
  std::fill(item_row_.begin(), item_row_.end(), -1);
  if (!dirs_.empty())
    FlattenDir(0, 0, -1);
}

void PathTree::FlattenDir(int dir, int depth, int parent_row) {
  for (int child : dirs_[dir].children)
    FlattenChild(child, depth, parent_row);
}

void PathTree::FlattenChild(int child, int depth, int parent_row) {
  int row = static_cast<int>(rows_.size());
  if (child >= 0) {
    item_row_[child] = row;
    rows_.push_back({child, depth, 0, parent_row, row + 1});
    return;
  }
  // Fold a chain of single-directory directories into one row.
  int first = ~child;
  int last = first;
  while (true) {
    Dir& d = dirs_[last];
    d.row = row;
    d.visible = true;
    if (d.children.size() != 1 || d.children[0] >= 0)
      break;
    last = ~d.children[0];
  }
  size_t slash = dirs_[first].path.rfind('/');
  int label_offset =
      slash == std::string::npos ? 0 : static_cast<int>(slash) + 1;
  rows_.push_back({~last, depth, label_offset, parent_row, row + 1});
  if (dirs_[last].open) {
    FlattenDir(last, depth + 1, row);
    rows_[row].end = static_cast<int>(rows_.size());
  } else {
    HideSubtree(last, row);
  }
}

void PathTree::ExtendToEnd(int row) {
  for (; row >= 0; row = rows_[row].parent)
    rows_[row].end = static_cast<int>(rows_.size());
}

void PathTree::HideSubtree(int dir, int row) {
  for (int child : dirs_[dir].children)
    HideChild(child, row);
}

void PathTree::HideChild(int child, int row) {
  if (child >= 0) {
    item_row_[child] = row;
    return;
  }
  Dir& d = dirs_[~child];
  d.row = row;
  d.visible = false;
  HideSubtree(~child, row);
}

void PathTree::SetDirOpen(int dir, bool open) {
  Dir& d = dirs_[dir];
  d.open = open;
  if (open == dirs_open_by_default_)
    toggled_dirs_.erase(d.path);
  else
    toggled_dirs_.insert(d.path);
  dirty_ = true;
}

void PathTree::SetAllDirsOpen(bool open) {
  dirs_open_by_default_ = open;
  toggled_dirs_.clear();
  for (size_t i = 1; i < dirs_.size(); i++)
    dirs_[i].open = open;
  dirty_ = true;
}

void PathTree::RevealPath(std::string_view path) {
  size_t slash = path.rfind('/');
  if (slash == std::string_view::npos)
    return;
  auto it = dir_index_.find(path.substr(0, slash));
  if (it == dir_index_.end())
    return;
  for (int dir = it->second; dir > 0; dir = dirs_[dir].parent) {
    if (!dirs_[dir].open)
      SetDirOpen(dir, true);
  }
}

void PathTree::RenderDirRow(const Row& row, bool selected, bool* down) {
  // Clicking anywhere on the row expands or collapses the directory. The
  // tree is reflattened after rendering.
  if (RenderDirRowWidgets(row, selected, down))
    SetDirOpen(~row.item, !dirs_[~row.item].open);
}

bool PathTree::RenderDirRowWidgets(const Row& row, bool selected, bool* down) {
  const Dir& d = dirs_[~row.item];
  float font_size = ImGui::GetFontSize();
  float indent = font_size * kIndent;

  ImGui::PushID(row.item);

  ImVec2 cursor = ImGui::GetCursorScreenPos();
  bool clicked =
      ImGui::Selectable("##dir", selected, ImGuiSelectableFlags_AllowOverlap);
  // The row's own item is the last one until the text below is submitted.
  if (down)
    *down = ImGui::IsItemHovered() && ImGui::GetIO().MouseClicked[0];

  ImVec2 arrow_pos(cursor.x + row.depth * indent, cursor.y);
  ImGui::RenderArrow(ImGui::GetWindowDrawList(),
                     ImVec2(arrow_pos.x, arrow_pos.y + font_size * 0.15f),
                     ImGui::GetColorU32(ImGuiCol_Text),
                     d.open ? ImGuiDir_Down : ImGuiDir_Right, 0.7f);
  ImGui::SetCursorScreenPos(
      ImVec2(cursor.x + ItemTextOffset(row.depth), cursor.y));
  ImGui::TextUnformatted(d.path.c_str() + row.label_offset);

  ImGui::PopID();
  return clicked;
}

void PathTree::BeginStickyRows() {
  ImGuiWindow* window = ImGui::GetCurrentWindow();
  const ImRect& view = window->InnerClipRect;
  ImVec2 rows_pos = ImGui::GetCursorScreenPos();
  float row_height = ImGui::GetTextLineHeightWithSpacing();
  // A selectable's row starts half the item spacing above the cursor.
  float spacing_up = IM_TRUNC(ImGui::GetStyle().ItemSpacing.y * 0.5f);

  // Positions are relative to the top of the window. Computed in double
  // with the precision lost in the cursor's float position added back, as
  // the clipper places the rows, so that they stay exact in huge trees.
  double first_top = static_cast<double>(rows_pos.y) +
                     static_cast<double>(window->DC.CursorStartPosLossyness.y) -
                     spacing_up - view.Min.y;
  int row_count = static_cast<int>(rows_.size());
  auto row_top = [&](int row) {
    return static_cast<float>(first_top +
                              static_cast<double>(row) * row_height);
  };
  // The row at |y|, or -1 past the last row.
  auto row_at = [&](float y) {
    int row =
        std::max(static_cast<int>(std::floor((y - first_top) / row_height)), 0);
    return row < row_count ? row : -1;
  };

  // As VS Code's StickyScrollController: below each sticky row, the next one
  // is the ancestor of the first row visible under it that is a child of it,
  // or that row itself if it is an expanded directory scrolled past its spot.
  float max_height = view.GetHeight() * kMaxStickyHeight;
  float bottom = 0;
  int previous = -1;
  int count = 0;
  ImGui::PushID("##sticky");
  for (int first = row_at(0); first >= 0 && count < kMaxStickyRows;
       first = row_at(bottom)) {
    int row = first;
    int parent = rows_[row].parent;
    while (parent != previous && parent >= 0) {
      row = parent;
      parent = rows_[row].parent;
    }
    if (parent != previous)
      break;  // Past the subtree of the previous sticky row.
    if (row == first && (rows_[row].end == row + 1 || row_top(row) >= bottom))
      break;  // Not an expanded directory, or already in its spot.

    // The last row of the subtree pushes the directory out as it scrolls
    // past.
    float top = bottom;
    float subtree_bottom = row_top(rows_[row].end - 1) + row_height;
    if (top + row_height > subtree_bottom)
      top = subtree_bottom - row_height;
    if (top + row_height > max_height)
      break;

    RenderStickyRow(row, top, bottom);
    if (sticky_clicked_ == row) {
      // Scroll its row to just below the sticky rows above it, which are the
      // directories it is in and stay pinned there. If those are the rows
      // above it, that is the top.
      sticky_scroll_y_ = row == count ? 0.0f
                                      : ImGui::GetScrollY() + row_top(row) -
                                            count * row_height;
    }
    previous = row;
    bottom = top + row_height;
    count++;
  }
  ImGui::PopID();

  sticky_shown_ = count > 0;
  if (sticky_shown_)
    ImGui::SetCursorScreenPos(rows_pos);
  sticky_bottom_ = view.Min.y + bottom;
  ImGui::PushClipRect(ImVec2(view.Min.x, sticky_bottom_), view.Max, true);

  // A box selection in the rows can't reach under the sticky rows, as if they
  // were outside the window: the mouse's end of the box, which ImGui clamps
  // to the window, is clamped to below them.
  ImGuiBoxSelectState& bs = GImGui->BoxSelectState;
  if (sticky_shown_ && bs.IsActive && bs.Window == window) {
    float start_y = ImGui::WindowPosRelToAbs(window, bs.StartPosRel).y;
    for (ImRect* rect : {&bs.BoxSelectRectPrev, &bs.BoxSelectRectCurr}) {
      float end_y = rect->Min.y == start_y ? rect->Max.y : rect->Min.y;
      end_y = std::max(end_y, sticky_bottom_);
      rect->Min.y = std::min(start_y, end_y);
      rect->Max.y = std::max(start_y, end_y);
    }
  }
}

void PathTree::RenderStickyRow(int row, float top, float clip_top) {
  const ImRect& view = ImGui::GetCurrentWindow()->InnerClipRect;
  float spacing_up = IM_TRUNC(ImGui::GetStyle().ItemSpacing.y * 0.5f);
  const Row& r = rows_[row];

  // The row being pushed out slides under the one above it.
  ImGui::PushClipRect(ImVec2(view.Min.x, view.Min.y + clip_top), view.Max,
                      true);
  ImVec2 pos(ImGui::GetCursorScreenPos().x, view.Min.y + top + spacing_up);
  ImGui::SetCursorScreenPos(pos);
  if (RenderDirRowWidgets(r, false, nullptr)) {
    sticky_clicked_ = row;

    // Clicking the arrow also collapses it.
    float mouse_x = ImGui::GetIO().MousePos.x;
    float indent = ImGui::GetFontSize() * kIndent;
    if (mouse_x >= pos.x + r.depth * indent &&
        mouse_x < pos.x + ItemTextOffset(r.depth))
      SetDirOpen(~r.item, false);
  }
  ImGui::PopClipRect();
}

void PathTree::EndStickyRows() {
  ImGui::PopClipRect();

  // Scrolling for a click on a sticky row is applied after the rows, so that
  // it takes over from scrolling the caller did for them this frame.
  if (sticky_clicked_ >= 0) {
    ImGui::SetScrollY(sticky_scroll_y_);
    sticky_clicked_ = -1;
  }

  if (!sticky_shown_)
    return;

  // A shadow below the sticky rows, over the rows scrolling under them.
  const ImRect& view = ImGui::GetCurrentWindow()->InnerClipRect;
  ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_ChildBg);
  float luminance = 0.299f * bg.x + 0.587f * bg.y + 0.114f * bg.z;
  ImU32 shadow = ImGui::GetColorU32(
      ImVec4(0.0f, 0.0f, 0.0f, luminance > 0.5f ? 0.15f : 0.4f));
  ImU32 clear = ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::GetWindowDrawList()->AddRectFilledMultiColor(
      ImVec2(view.Min.x, sticky_bottom_),
      ImVec2(view.Max.x, sticky_bottom_ + ImGui::GetFontSize() * kStickyShadow),
      shadow, shadow, clear, clear);
}

// static
float PathTree::ItemTextOffset(int depth) {
  float font_size = ImGui::GetFontSize();
  return depth * font_size * kIndent + font_size;
}

// static
const char* PathTree::ItemName(const std::string& path) {
  size_t slash = path.rfind('/');
  return path.c_str() + (slash == std::string::npos ? 0 : slash + 1);
}
