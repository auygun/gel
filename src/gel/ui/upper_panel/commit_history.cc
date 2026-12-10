// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/upper_panel/commit_history.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
#include <type_traits>

#include "base/utf8.h"
#include "gel/commands/git_log.h"
#include "gel/persistent_settings.h"
#include "gel/ref_decorations.h"
#include "gel/ui/git_cmd_runner.h"
#include "gel/ui/style.h"
#include "gel/ui/utils.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"
#include "third_party/kaliber/platform/platform.h"

namespace {

// Like ImGui::IsKeyPressed(), but false while a widget owns |key|, e.g. a
// search field browsing its history with Up / Down.
bool IsUnownedKeyPressed(ImGuiKey key) {
  return ImGui::IsKeyPressed(key, ImGuiInputFlags_Repeat,
                             ImGuiKeyOwner_NoOwner);
}

// The scroll position |rows| rows below the row at the top of the view (above
// if negative). Stepping from the nearest row boundary lands on one even when
// leaving the bottom, which generally isn't row-aligned.
float ScrollByRows(float scroll_y,
                   float max_scroll,
                   float row_height,
                   double rows) {
  double top_row = std::round(static_cast<double>(scroll_y) /
                              static_cast<double>(row_height)) +
                   rows;
  return static_cast<float>(
      std::clamp(top_row * static_cast<double>(row_height), 0.0,
                 static_cast<double>(max_scroll)));
}

// Which side of the grab of |window|'s vertical scrollbar the mouse is on, laid
// out as ImGui::ScrollbarEx() does: -1 above, 1 below, 0 on the grab, off the
// scrollbar or when the scrollbar can't be used. The grab is placed where a
// scroll set this frame or the last, not yet applied, will put it.
int ScrollbarTrackSide(ImGuiWindow* window) {
  if (!window->ScrollbarY)
    return 0;
  const ImGuiContext& g = *ImGui::GetCurrentContext();
  ImRect bb_frame = ImGui::GetWindowScrollbarRect(window, ImGuiAxis_Y);
  float frame_w = bb_frame.GetWidth();
  float frame_h = bb_frame.GetHeight();
  if (frame_w <= 0.0f || frame_h < frame_w)
    return 0;
  ImRect bb_hit = bb_frame;
  ImGui::ExtendHitBoxWhenNearViewportEdge(
      window, &bb_hit, g.Style.WindowBorderSize, ImGuiAxis_X);
  if (!bb_hit.Contains(g.IO.MousePos))
    return 0;
  ImRect bb = bb_frame;
  bb.Expand(-IM_TRUNC(
      std::min(g.Style.ScrollbarPadding, std::min(frame_w, frame_h) * 0.5f)));
  float size_v = bb.GetHeight();
  if (size_v < 1.0f)
    return 0;
  auto visible = static_cast<ImS64>(window->InnerRect.GetHeight());
  auto contents = static_cast<ImS64>(window->ContentSize.y +
                                     window->WindowPadding.y * 2.0f);
  ImS64 win_size = std::max({contents, visible, static_cast<ImS64>(1)});
  float grab_h = static_cast<float>(static_cast<int>(std::clamp(
      size_v * (static_cast<float>(visible) / static_cast<float>(win_size)),
      std::min(size_v, g.Style.GrabMinSize), size_v)));
  if (grab_h >= size_v)
    return 0;
  ImS64 scroll_max = std::max(static_cast<ImS64>(1), contents - visible);
  float scroll_y = window->ScrollTarget.y < FLT_MAX ? window->ScrollTarget.y
                                                    : window->Scroll.y;
  float ratio = ImSaturate(static_cast<float>(static_cast<ImS64>(scroll_y)) /
                           static_cast<float>(scroll_max));
  float grab_top = ratio * (size_v - grab_h);
  float mouse_v = std::clamp(g.IO.MousePos.y - bb.Min.y, 0.0f, size_v);
  if (mouse_v < grab_top)
    return -1;
  if (mouse_v > grab_top + grab_h)
    return 1;
  return 0;
}

struct TagTooltipArgs {
  bool& any_hovered;
  bool tooltip_suppressed;
  ImVec2 window_padding;
};
struct ContextMenuArgs {
  CommitContextMenu& menu;
  const std::string& commit;
  ImVec2 window_padding;
  ImVec2 item_spacing;
};
enum class LabelKind { kTag, kBranch, kStash };

// Drag and drop payload type for moving a tag or branch label to another
// commit.
constexpr char kRefDragPayloadType[] = "GEL_REF";

struct RefDragPayload {
  LabelKind kind = LabelKind::kTag;
  // Offset of the mouse from the label's top-left corner when it was grabbed.
  ImVec2 grab_offset;
  // The text shown on the label, which may be truncated.
  std::string label;
  std::string name;
  // The commit the ref pointed to when the drag started.
  std::string commit;
};

// The fixed-size fields of RefDragPayload, copied as is at the start of the
// encoded payload.
struct RefDragHeader {
  LabelKind kind;
  ImVec2 grab_offset;
};
static_assert(std::is_trivially_copyable_v<RefDragHeader>);

// Serialized as: RefDragHeader, label, '\0', name, '\0', commit.
std::string EncodeRefDragPayload(const RefDragPayload& payload) {
  RefDragHeader header{payload.kind, payload.grab_offset};
  std::string data(reinterpret_cast<const char*>(&header), sizeof(header));
  data += payload.label;
  data += '\0';
  data += payload.name;
  data += '\0';
  data += payload.commit;
  return data;
}

bool DecodeRefDragPayload(const ImGuiPayload* payload, RefDragPayload& out) {
  if (!payload || !payload->IsDataType(kRefDragPayloadType) ||
      payload->DataSize < static_cast<int>(sizeof(RefDragHeader)))
    return false;
  std::string_view data(static_cast<const char*>(payload->Data),
                        payload->DataSize);
  size_t label_end = data.find('\0', sizeof(RefDragHeader));
  if (label_end == std::string_view::npos)
    return false;
  size_t name_end = data.find('\0', label_end + 1);
  if (name_end == std::string_view::npos)
    return false;
  RefDragHeader header;
  std::memcpy(&header, data.data(), sizeof(header));
  out.kind = header.kind;
  out.grab_offset = header.grab_offset;
  out.label =
      data.substr(sizeof(RefDragHeader), label_end - sizeof(RefDragHeader));
  out.name = data.substr(label_end + 1, name_end - label_end - 1);
  out.commit = data.substr(name_end + 1);
  return true;
}

struct LabelFrame {
  // The label's rectangle, excluding a tag's arrow.
  ImVec2 rect_min;
  ImVec2 rect_max;
  ImVec2 text_pos;
};

// Draws the background and border of a label showing |text| with its top-left
// corner (a tag's arrow tip) at |pos|. Tags get a left-pointing arrow shape,
// branches and the stash are rounded rectangles.
LabelFrame DrawLabelFrame(ImDrawList* dl,
                          ImVec2 pos,
                          const std::string& text,
                          LabelKind kind) {
  float font_size = ImGui::GetFontSize();
  float pad_x = font_size * 0.3f;
  float pad_y = font_size * 0.05f;
  float rounding = font_size * 0.2f;
  bool is_tag = kind == LabelKind::kTag;

  ImVec2 text_size = ImGui::CalcTextSize(text.c_str());
  float arrow_w = is_tag ? (text_size.y + pad_y * 2) * 0.5f : 0.0f;
  ImVec2 rect_min(pos.x + arrow_w, pos.y + 1.0f);
  ImVec2 rect_max(rect_min.x + text_size.x + pad_x * 2,
                  rect_min.y + text_size.y + pad_y * 2);

  uint32_t bg = GetSyntaxPalette().added_bg;
  if (kind == LabelKind::kTag)
    bg = GetSyntaxPalette().tag_bg;
  else if (kind == LabelKind::kStash)
    bg = GetSyntaxPalette().stash_bg;
  ImVec4 text_col = ImGui::GetStyleColorVec4(ImGuiCol_Text);
  text_col.w *= 0.4f;
  uint32_t border = ImGui::GetColorU32(text_col);
  if (is_tag) {
    // Tag shape: rectangle with a left-pointing arrow.
    float mid_y = (rect_min.y + rect_max.y) * 0.5f;
    float tip_x = rect_min.x - arrow_w;
    dl->AddTriangleFilled(ImVec2(tip_x, mid_y), rect_min,
                          ImVec2(rect_min.x, rect_max.y), bg);
    dl->AddRectFilled(rect_min, rect_max, bg);
    dl->AddLine(ImVec2(tip_x, mid_y), rect_min, border);
    dl->AddLine(ImVec2(tip_x, mid_y), ImVec2(rect_min.x, rect_max.y), border);
    dl->AddLine(rect_min, ImVec2(rect_max.x, rect_min.y), border);
    dl->AddLine(ImVec2(rect_max.x, rect_min.y), rect_max, border);
    dl->AddLine(rect_max, ImVec2(rect_min.x, rect_max.y), border);
  } else {
    dl->AddRectFilled(rect_min, rect_max, bg, rounding);
    dl->AddRect(rect_min, rect_max, border, rounding);
  }

  return {rect_min, rect_max, ImVec2(rect_min.x + pad_x, rect_min.y + pad_y)};
}

// Renders stash, tag and branch labels as individually bordered rectangles.
// The stash label comes first, then tags with a left-pointing arrow shape, then
// branches as rounded rectangles. The active branch (matching |head_branch|) is
// drawn bold. When tags are collapsed and |tooltip_args| is provided, shows a
// tooltip with the full tag list on hover. When |ctx_args| is provided, labels
// get context menus, and tags and local branches can be dragged onto another
// commit to move them. With |disabled| the label text is drawn in the disabled
// color.
struct LabelInteraction {
  bool clicked = false;
  bool hovered = false;
};
LabelInteraction RenderBranchLabels(
    const std::vector<std::string>& tags,
    const std::vector<RefDecorations::BranchInfo>& branches,
    bool is_stash,
    const std::string& head_branch,
    bool disabled,
    TagTooltipArgs* tooltip_args = nullptr,
    ContextMenuArgs* ctx_args = nullptr) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  float spacing = ImGui::GetFontSize() * 0.3f;

  LabelInteraction result;

  // |ref_name| is the full name of the ref the label stands for, or null when
  // the label can't be dragged.
  auto render_label = [&](const std::string& name, LabelKind kind,
                          const std::string* ref_name = nullptr) {
    bool is_head = kind == LabelKind::kBranch && (name == head_branch);

    ImVec2 cursor_screen = ImGui::GetCursorScreenPos();
    auto [rect_min, rect_max, text_pos] =
        DrawLabelFrame(dl, cursor_screen, name, kind);
    ImGui::SetCursorScreenPos(text_pos);
    // Pushed around the text only, not the context menus below.
    if (disabled) {
      ImGui::PushStyleColor(ImGuiCol_Text,
                            ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    }
    ImGui::TextUnformatted(name.c_str());
    if (is_head) {
      // Faux bold: render text again with 1px offset.
      ImGui::SameLine(0, 0);
      ImGui::SetCursorScreenPos(ImVec2(text_pos.x + 1.0f, text_pos.y));
      ImGui::TextUnformatted(name.c_str());
    }
    if (disabled)
      ImGui::PopStyleColor();

    if (ctx_args && ref_name) {
      // Interactive item covering the label without affecting the layout.
      // Submitted after the row's selectable, so it takes over hover and
      // clicks from it; a click is reported back so the row still gets
      // selected.
      ImRect bb(ImVec2(cursor_screen.x, rect_min.y), rect_max);
      ImGui::PushID(static_cast<int>(kind));
      ImGuiID id = ImGui::GetID(ref_name->c_str());
      ImGui::PopID();
      if (ImGui::ItemAdd(bb, id)) {
        bool hovered = false;
        bool held = false;
        if (ImGui::ButtonBehavior(bb, id, &hovered, &held))
          result.clicked = true;
        result.hovered |= hovered;
        // The preview is drawn by CommitHistory::Update() so it stays visible
        // when the source row scrolls out of view.
        if (ImGui::BeginDragDropSource(
                ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
          ImVec2 grab_offset(
              ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left].x -
                  cursor_screen.x,
              ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left].y -
                  cursor_screen.y);
          std::string data = EncodeRefDragPayload(
              {kind, grab_offset, name, *ref_name, ctx_args->commit});
          ImGui::SetDragDropPayload(kRefDragPayloadType, data.data(),
                                    data.size(), ImGuiCond_Once);
          ImGui::EndDragDropSource();
        }
      }
    }

    ImGui::SameLine(0, 0);
    ImGui::SetCursorScreenPos(ImVec2(rect_max.x + spacing, cursor_screen.y));
  };

  if (is_stash)
    render_label("stash", LabelKind::kStash);

  if (!tags.empty()) {
    size_t total_len = 0;
    for (const auto& name : tags)
      total_len += name.size();
    if (total_len > 15) {
      if (tags.size() > 1) {
        render_label(std::to_string(tags.size()) + " tags", LabelKind::kTag);
      } else {
        std::string truncated =
            tags[0].substr(0, base::Utf8SafePrefixLength(tags[0], 13)) + "..";
        render_label(truncated, LabelKind::kTag, &tags[0]);
      }
      if (ctx_args)
        ctx_args->menu.RenderCollapsedTagMenu(tags, ctx_args->commit,
                                              ctx_args->window_padding,
                                              ctx_args->item_spacing);
      if (tooltip_args) {
        std::string tooltip;
        for (size_t i = 0; i < tags.size(); ++i) {
          if (i > 0)
            tooltip += '\n';
          tooltip += tags[i];
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            tooltip_args->window_padding);
        ItemTooltip(tooltip.c_str(), tooltip_args->any_hovered,
                    tooltip_args->tooltip_suppressed);
        ImGui::PopStyleVar();
      }
    } else {
      int tag_idx = 0;
      for (const auto& name : tags) {
        render_label(name, LabelKind::kTag, &name);
        if (ctx_args)
          ctx_args->menu.RenderTagMenu(tag_idx++, name, ctx_args->commit,
                                       ctx_args->window_padding,
                                       ctx_args->item_spacing);
      }
    }
  }
  int branch_idx = 0;
  for (const auto& bi : branches) {
    // Remote-tracking branches can't be moved with "git branch -f".
    render_label(bi.name, LabelKind::kBranch,
                 bi.is_remote ? nullptr : &bi.name);
    if (ctx_args)
      ctx_args->menu.RenderBranchMenu(branch_idx++, bi.name, bi.is_remote,
                                      head_branch, ctx_args->window_padding,
                                      ctx_args->item_spacing);
  }

  // Extra space between the last label and the commit message.
  ImVec2 cur = ImGui::GetCursorScreenPos();
  ImGui::SetCursorScreenPos(ImVec2(cur.x + spacing, cur.y));
  return result;
}

}  // namespace

CommitHistory::CommitHistory(
    Delegate& delegate,
    GitLog& git_log,
    RefDecorations& ref_decorations,
    GitCmdRunner& runner,
    GitRepo& git_repo,
    PersistentSettings& settings,
    std::function<void(const std::string&)> open_in_new_window)
    : delegate_(delegate),
      git_log_(git_log),
      ref_decorations_(ref_decorations),
      runner_(runner),
      context_menu_(
          runner,
          ref_decorations,
          std::move(open_in_new_window),
          [this](std::string_view title,
                 std::string message,
                 std::function<void()> on_confirm) {
            delegate_.OnConfirmationRequested(title, std::move(message),
                                              std::move(on_confirm));
          },
          [this](const std::string& mode, const std::string& commit) {
            delegate_.OnResetToCommitRequested(mode, commit);
          }),
      settings_(settings),
      commit_modal_(runner, git_repo) {}

int CommitHistory::GetSelectedCommitIndex() const {
  if (selected_row_ == -1 || unstaged_selected_ || staged_selected_)
    return -1;
  return selected_row_ - SyntheticRows();
}

void CommitHistory::SelectCommit(int row, bool skip_record, bool user_click) {
  bool new_unstaged = false;
  bool new_staged = false;
  std::string new_commit;

  if (row >= 0) {
    if (has_unstaged_changes_ && row == 0) {
      new_unstaged = true;
    } else if (has_staged_changes_ && row == (has_unstaged_changes_ ? 1 : 0)) {
      new_staged = true;
    } else {
      int ci = std::min(row - SyntheticRows(),
                        static_cast<int>(git_log_.GetCommits().size()) - 1);
      if (ci < 0) {
        row = -1;
      } else {
        new_commit = git_log_.GetCommits()[ci].commit;
        row = ci + SyntheticRows();
      }
    }
  }

  bool same_row = (selected_row_ == row);
  bool selection_changed =
      (new_commit != selected_commit_ || new_unstaged != unstaged_selected_ ||
       new_staged != staged_selected_);

  selected_row_ = row;
  unstaged_selected_ = new_unstaged;
  staged_selected_ = new_staged;
  selected_commit_ = std::move(new_commit);

  if (selection_changed) {
    scroll_to_commit_.clear();
    scroll_to_row_ = -1;
    RecordSelection(skip_record);
    delegate_.OnCommitSelected(selected_commit_, false, restoring_selection_);
  } else if (same_row) {
    scroll_to_commit_.clear();
    scroll_to_row_ = -1;
    delegate_.OnCommitSelected(selected_commit_, user_click,
                               restoring_selection_);
  }
}

void CommitHistory::ScrollToSelected() {
  scroll_to_commit_ = selected_commit_;
  scroll_search_offset_ = 0;
  scroll_to_row_ = -1;
}

void CommitHistory::ResetGraph() {
  graph_.Reset();
}

void CommitHistory::HandleLocalStatusUpdate(bool has_unstaged,
                                            bool has_staged) {
  if (has_unstaged_changes_ == has_unstaged &&
      has_staged_changes_ == has_staged)
    return;

  int old_synthetic = SyntheticRows();
  has_unstaged_changes_ = has_unstaged;
  has_staged_changes_ = has_staged;
  int new_synthetic = SyntheticRows();

  if (!scroll_to_commit_.empty())
    return;

  if (unstaged_selected_ && !has_unstaged) {
    if (new_synthetic > 0)
      SelectCommit(0);
    else if (!git_log_.GetCommits().empty())
      SelectCommit(0);
    else
      SelectCommit(-1);
  } else if (staged_selected_ && !has_staged) {
    if (new_synthetic > 0)
      SelectCommit(0);
    else if (!git_log_.GetCommits().empty())
      SelectCommit(0);
    else
      SelectCommit(-1);
  } else if (unstaged_selected_) {
    // Unstaged is always row 0; no adjustment needed.
  } else if (selected_row_ >= 0) {
    SelectCommit(selected_row_ + new_synthetic - old_synthetic, true);
  }
}

void CommitHistory::AutoSelectFirst() {
  if (selected_row_ == -1 && !git_log_.GetCommits().empty())
    SelectCommit(SyntheticRows());
}

void CommitHistory::ClearSelectionHistory() {
  selection_history_.clear();
  history_index_ = -1;
  if (selected_row_ >= 0)
    RecordSelection();
}

CommitHistory::HistoryEntry CommitHistory::CurrentHistoryEntry() const {
  if (unstaged_selected_)
    return {HistoryEntry::Kind::kUnstaged, -1};
  if (staged_selected_)
    return {HistoryEntry::Kind::kStaged, -1};
  return {HistoryEntry::Kind::kCommit, GetSelectedCommitIndex()};
}

void CommitHistory::RecordSelection(bool skip) {
  if (skip)
    return;

  HistoryEntry entry = CurrentHistoryEntry();

  // Don't push duplicates.
  if (history_index_ >= 0 && history_index_ < (int)selection_history_.size()) {
    if (selection_history_[history_index_] == entry)
      return;
  }

  // Truncate redo portion.
  selection_history_.resize(history_index_ + 1);
  selection_history_.push_back(entry);
  history_index_ = (int)selection_history_.size() - 1;
}

bool CommitHistory::RestoreSelection(int history_index) {
  const HistoryEntry& entry = selection_history_[history_index];
  int row = -1;
  switch (entry.kind) {
    case HistoryEntry::Kind::kUnstaged:
      if (!has_unstaged_changes_)
        return false;
      row = 0;
      break;
    case HistoryEntry::Kind::kStaged:
      if (!has_staged_changes_)
        return false;
      row = has_unstaged_changes_ ? 1 : 0;
      break;
    case HistoryEntry::Kind::kCommit:
      if (entry.commit_index < 0 ||
          entry.commit_index >= (int)git_log_.GetCommits().size())
        return false;
      row = entry.commit_index + SyntheticRows();
      break;
  }
  restoring_selection_ = true;
  SelectCommit(row, true);
  restoring_selection_ = false;
  history_index_ = history_index;
  return true;
}

void CommitHistory::MoveRef(bool is_tag,
                            const std::string& name,
                            const std::string& commit) {
  if (is_tag) {
    runner_.Run({"tag", "-f", name, commit}, RefreshScope::kRefs);
  } else if (name == ref_decorations_.head_branch()) {
    // "git branch -f" refuses to move the checked-out branch. Reset it
    // instead, keeping local changes; git aborts if they would be lost. Not
    // confirmed: the history is kept, so dragging the label back to the
    // commit it came from undoes it.
    delegate_.OnResetToCommitRequested("--keep", commit);
  } else {
    runner_.Run({"branch", "-f", name, commit}, RefreshScope::kRefs);
  }
}

void CommitHistory::ResetScrollPos() {
  reset_scroll_pos_ = true;
}

void CommitHistory::Update(const SearchRowStates& search_row_state) {
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    tag_tooltip_suppressed_ = true;
  bool any_tag_hovered = false;
  bool reset_scroll_pos = reset_scroll_pos_;
  reset_scroll_pos_ = false;

  // Compact table styling: zero window padding so the table's scrollbar sits
  // flush against the right edge, then indent to keep left padding.
  ImVec2 default_window_padding = ImGui::GetStyle().WindowPadding;
  float left_padding = 1.0f + default_window_padding.x / 2.0f;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  if (ImGui::BeginChild("upper_part",
                        ImVec2(-FLT_MIN, settings_.upper_panel_height),
                        ImGuiChildFlags_ResizeY | ImGuiChildFlags_Borders)) {
    settings_.upper_panel_height = ImGui::GetWindowSize().y;
    ImVec2 default_item_spacing = ImGui::GetStyle().ItemSpacing;
    ImVec2 default_cell_padding = ImGui::GetStyle().CellPadding;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, 0));
    int total_columns = 1 + static_cast<int>(settings_.table_columns.size());
    ImGui::Indent(left_padding);
    // Row height must be >= text height, so the table doesn't expand rows
    // beyond the clipper's item height, and a whole number of pixels, so that
    // every row lands on the same pixel offset.
    float row_height = std::ceil(ImGui::GetTextLineHeight() + 2.0f);
    // Give the table's scrolling window an exact content height. Measured by
    // ImGui, it comes from float screen positions that lose precision past
    // 2^24 pixels and depend on the scroll offset, so in huge logs it changes
    // by a few pixels as the scroll does. That moves the scroll limit, which
    // moves the scroll, every frame, so the list never comes to rest at the
    // bottom. Round up so the last row stays reachable.
    float content_height;
    {
      bool extra_row = !info_message_.empty() ||
                       (git_log_.GetCommits().empty() && git_log_.busy());
      double height = static_cast<double>(commit_count_ + (extra_row ? 1 : 0)) *
                      static_cast<double>(row_height);
      content_height = static_cast<float>(height);
      if (static_cast<double>(content_height) < height)
        content_height = std::nextafter(content_height, FLT_MAX);
      ImGui::SetNextWindowContentSize(ImVec2(0.0f, content_height));
    }
    // Without a vertical scrollbar the rows would reach the panel's right
    // edge, and the selected row's background would bleed out at its rounded
    // corners. Inset the table on the right as it is on the left. Its
    // scrolling window has no padding or border and takes the remaining height
    // (truncated), so it shows a scrollbar exactly when the content is taller.
    float right_padding = 0.0f;
    if (content_height <= std::trunc(ImGui::GetContentRegionAvail().y))
      right_padding = left_padding;
    // A click on the scrollbar's track, above or below the grab, scrolls a
    // page at a time. ImGui pages by the view height, which is generally not
    // a whole number of rows, and does so as the table's window begins, so the
    // list would show off a row boundary for a frame before the snap below
    // pulled it back, making it wobble. Take the click from ImGui before then
    // and page by whole rows instead. Like ImGui, keep paging while the button
    // is held, until the grab reaches the mouse. Shift+click, which jumps to
    // the clicked spot, is left to ImGui, as is dragging the grab.
    int track_page = 0;
    {
      ImGuiTable* table = ImGui::TableFindByID(ImGui::GetID("table_scrolly"));
      ImGuiWindow* inner = table ? table->InnerWindow : nullptr;
      const ImGuiContext& g = *ImGui::GetCurrentContext();
      if (!inner || !inner->WasActive ||
          !g.IO.MouseDown[ImGuiMouseButton_Left]) {
        track_paging_ = 0;
      } else {
        ImGuiID track_id = ImGui::GetID("##history_track");
        int side = ScrollbarTrackSide(inner);
        if (track_paging_ == 0 && side != 0 &&
            g.IO.ConfigScrollbarScrollByPage && !g.IO.KeyShift &&
            g.ActiveId == 0 && g.HoveredWindow == inner &&
            ImGui::IsWindowContentHoverable(inner) &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left, ImGuiInputFlags_None,
                                  ImGuiKeyOwner_NoOwner)) {
          // Owning the button keeps the scrollbar from seeing the click.
          ImGui::SetKeyOwner(ImGuiKey_MouseLeft, track_id);
          ImGui::FocusWindow(inner, ImGuiFocusRequestFlags_RestoreFocusedChild);
          track_paging_ = side;
        }
        if (track_paging_ != 0 && side == track_paging_ &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left, ImGuiInputFlags_Repeat,
                                  track_id)) {
          track_page = track_paging_;
          // Scrolling by hand drops pending scrolls, as grabbing the
          // scrollbar does.
          scroll_to_row_ = -1;
          scroll_to_commit_.clear();
        }
      }
    }
    if (ImGui::BeginTable("table_scrolly", total_columns,
                          ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY |
                              ImGuiTableFlags_NoSavedSettings |
                              ImGuiTableFlags_BordersInnerV |
                              ImGuiTableFlags_PadOuterX,
                          ImVec2(-right_padding, 0.0f))) {
      float lane_spacing = row_height * 0.75f;
      for (int c = 0; c < total_columns; c++) {
        float w = c < static_cast<int>(settings_.table_column_widths.size())
                      ? settings_.table_column_widths[c]
                      : 0.0f;
        ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthStretch, w);
      }

      // Snap the scroll position to the nearest row boundary.  With very
      // large item counts (>1M) the product row*height exceeds 2^24 and
      // consecutive float values differ by ±2, so the sub-pixel offset of
      // the first visible row shifts erratically, making row heights appear
      // uneven.  Snapping to a row boundary (computed in double) keeps the
      // first row aligned to the window top on every frame.  This must run
      // before keyboard/programmatic scroll so those can override the target.
      if (!reset_scroll_pos) {
        float scroll_y = ImGui::GetScrollY();
        float max_scroll = ImGui::GetScrollMaxY();
        double d = std::round((double)scroll_y / (double)row_height);
        float snapped = (float)(d * (double)row_height);
        // When already at the bottom or when the snapped value would exceed
        // max, stay at max.  GetScrollMaxY() is generally not row-aligned,
        // so normal snapping would pull the scroll away from the bottom
        // every frame, causing a visible flicker when the user tries to
        // scroll past the end.
        if (scroll_y >= max_scroll || snapped > max_scroll)
          snapped = max_scroll;
        ImGui::SetScrollY(snapped);

        // Scroll by whole rows on the mouse wheel. ImGui scrolls by a
        // fraction of the wheel input, and on Linux wheels and touchpads
        // report small fractional amounts many times per notch. Each of those
        // would land on a fractional row for a frame before the snap above
        // pulled it back, making the list wobble. Instead, take the wheel
        // from ImGui and add up the input until it makes a whole row. Like
        // ImGui, a unit of wheel input moves five rows (at most two thirds of
        // the view), and Ctrl or Shift (horizontal) leaves the list alone.
        if (ImGui::IsWindowHovered(
                ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
          ImGui::SetKeyOwner(ImGuiKey_MouseWheelY,
                             ImGui::GetID("##history_wheel"));
          const ImGuiIO& io = ImGui::GetIO();
          float wheel = io.MouseWheel;
          // ImGui already scrolled on the first hovered frame, before the
          // wheel was taken from it.
          if (!wheel_owned_ || io.KeyCtrl || io.MouseWheelRequestAxisSwap)
            wheel = 0.0f;
          float window_rows = ImGui::GetWindowHeight() / row_height;
          float rows_per_unit =
              std::max(1.0f, std::min(5.0f, std::floor(window_rows * 0.67f)));
          if (wheel != 0.0f) {
            // Drop what is left over from scrolling the other way.
            if ((wheel > 0.0f) != (wheel_rows_ > 0.0f))
              wheel_rows_ = 0.0f;
            wheel_rows_ += wheel * rows_per_unit;
            // Whole notches are scaled by inexact factors (e.g. 0.6f * 5), so
            // allow for a tiny shortfall when taking the whole rows out.
            float rows =
                std::trunc(wheel_rows_ + (wheel_rows_ > 0.0f ? 1e-3f : -1e-3f));
            if (rows != 0.0f) {
              wheel_rows_ -= rows;
              // Wheel up (positive) scrolls toward the top.
              ImGui::SetScrollY(
                  ScrollByRows(snapped, max_scroll, row_height, -rows));
            }
          }
          wheel_owned_ = true;
        } else {
          wheel_owned_ = false;
          wheel_rows_ = 0.0f;
        }

        // A page from a click on the scrollbar's track, see above.
        if (track_page != 0) {
          int rows = std::max(
              1, static_cast<int>(ImGui::GetWindowHeight() / row_height));
          ImGui::SetScrollY(
              ScrollByRows(snapped, max_scroll, row_height, track_page * rows));
        }
      } else {
        ImGui::SetScrollY(0);
        wheel_owned_ = false;
        wheel_rows_ = 0.0f;
      }

      auto commit_history = git_log_.GetCommits();

      // A new lane cap rebuilds the graph's layout from the first commit.
      graph_.SetMaxLanes(settings_.commit_graph_max_lanes);
      graph_.Update(commit_history);
      // Finding the commits to draw disabled is spread over frames.
      if (reset_reachability_.Update(commit_history, !git_log_.busy()))
        delegate_.OnKeepDrawingRequested();

      // GetWindowScrollbarID() can't be used here because BeginTable() pushes
      // an override ID onto the inner window's ID stack, changing the seed used
      // by GetID(). Compute the scrollbar ID directly with the window's base ID
      // to match what Scrollbar() uses during Begin().
      ImGuiWindow* inner_window = ImGui::GetCurrentTable()->InnerWindow;
      ImGuiID scrollbar_id = ImHashStr("#SCROLLY", 0, inner_window->ID);
      bool scrollbar_active = ImGui::GetActiveID() == scrollbar_id;

      // After a refresh, scan for the previously selected commit and scroll
      // to its new position once it appears in the repopulated list.
      // SetScrollY targets are clamped by the previous frame's content size,
      // so keep applying each frame until the content grows large enough for
      // the scroll to stick. Cancel if the user grabs the scrollbar.
      if (!scroll_to_commit_.empty() && !reset_scroll_pos) {
        if (scrollbar_active) {
          scroll_to_commit_.clear();
        } else if (scroll_search_offset_ < git_log_.GetCommits().size()) {
          auto commits = git_log_.GetCommits();
          auto it = std::find_if(
              commits.begin() + scroll_search_offset_, commits.end(),
              [&](const auto& c) { return c.commit == scroll_to_commit_; });
          scroll_search_offset_ = commits.size();
          if (it != commits.end()) {
            int synthetic_rows = SyntheticRows();
            SelectCommit(static_cast<int>(it - commits.begin()) +
                         synthetic_rows);
            float row_top = selected_row_ * row_height;
            float scroll_y = ImGui::GetScrollY();
            float window_h = ImGui::GetWindowHeight();
            if (row_top >= scroll_y &&
                row_top + row_height <= scroll_y + window_h) {
              // Already visible, no need to scroll.
              scroll_to_commit_.clear();
            } else {
              float target =
                  std::max(0.0f, row_top - (window_h - row_height) * 0.5f);
              ImGui::SetScrollY(target);
              scroll_to_commit_.clear();
            }
          }
        } else {
          // Row already loaded but commit not found yet. Re-select so
          // the diff updates immediately; keep searching in case the
          // original commit appears later in the log.
          int ci = selected_row_ - SyntheticRows();
          if (ci >= 0 && ci < static_cast<int>(git_log_.GetCommits().size()) &&
              git_log_.GetCommits()[ci].commit != selected_commit_) {
            SelectCommit(selected_row_);
          }
          if (!git_log_.busy())
            scroll_to_commit_.clear();
        }
      }

      // Autoscroll while a tag or branch label is dragged near the top or
      // bottom edge of the table, faster the closer to (or further past) the
      // edge the mouse is.
      if (!reset_scroll_pos) {
        float delta = 0.0f;
        const ImGuiPayload* payload = ImGui::GetDragDropPayload();
        if (payload && payload->IsDataType(kRefDragPayloadType)) {
          ImVec2 mouse = ImGui::GetMousePos();
          ImVec2 win_pos = ImGui::GetWindowPos();
          float win_w = ImGui::GetWindowWidth();
          float win_h = ImGui::GetWindowHeight();
          float edge = std::min(row_height * 2.0f, win_h * 0.25f);
          if (edge > 0.0f && mouse.x >= win_pos.x &&
              mouse.x < win_pos.x + win_w) {
            float from_top = mouse.y - win_pos.y;
            float from_bottom = win_pos.y + win_h - mouse.y;
            // Depth into the edge zone, in multiples of |edge|. Capped so
            // dragging far outside the table doesn't scroll absurdly fast.
            float depth = 0.0f;
            float dir = 0.0f;
            if (from_top < edge) {
              depth = (edge - from_top) / edge;
              dir = -1.0f;
            } else if (from_bottom < edge) {
              depth = (edge - from_bottom) / edge;
              dir = 1.0f;
            }
            depth = std::min(depth, 3.0f);
            constexpr float kRowsPerSecondAtEdge = 15.0f;
            delta = dir * depth * kRowsPerSecondAtEdge * row_height *
                    ImGui::GetIO().DeltaTime;
          }
        }
        if (delta == 0.0f) {
          autoscroll_remainder_ = 0.0f;
        } else {
          // The scroll position is snapped to whole rows each frame, so
          // accumulate fractional amounts and scroll by whole rows.
          autoscroll_remainder_ += delta;
          float rows = std::trunc(autoscroll_remainder_ / row_height);
          if (rows != 0.0f) {
            autoscroll_remainder_ -= rows * row_height;
            float target = ImGui::GetScrollY() + rows * row_height;
            ImGui::SetScrollY(std::clamp(target, 0.0f, ImGui::GetScrollMaxY()));
          }
        }
      }

      // Freeze the item count while the scrollbar is held. Inserting new items
      // mid-drag causes the scroll position to jump because the scrollbar
      // ratio changes.  Always clamp to the actual size to avoid out-of-bounds
      // access when the content is cleared (e.g. F5 refresh).
      int synthetic_rows = SyntheticRows();
      int actual_count =
          static_cast<int>(commit_history.size()) + synthetic_rows;
      if (!scrollbar_active)
        commit_count_ = actual_count;
      else
        commit_count_ = std::min(commit_count_, actual_count);

      // Use a list clipper to only submit the visible rows.
      // Synthetic rows (unstaged/staged changes) come first, followed by real
      // commits. The number of synthetic rows depends on which types of local
      // changes exist.
      int staged_row = has_unstaged_changes_ ? 1 : 0;

      int prev_selected_row = selected_row_;

      // Handle keyboard navigation. Home/End/Left/Right are skipped when a
      // text input has focus so the input field can handle them.
      // Skip entirely when a modal popup is open so the modal captures all
      // keyboard input.
      if (commit_count_ > 0 && !ImGui::GetTopMostPopupModal() &&
          ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        bool ctrl = ImGui::GetIO().KeyCtrl;
        bool shift = ImGui::GetIO().KeyShift;
        bool text_input = ImGui::GetIO().WantTextInput;

        // Ctrl+navigation keys: scroll without changing selection.
        if (ctrl && (ImGui::IsKeyPressed(ImGuiKey_UpArrow) ||
                     ImGui::IsKeyPressed(ImGuiKey_DownArrow) ||
                     ImGui::IsKeyPressed(ImGuiKey_PageUp) ||
                     ImGui::IsKeyPressed(ImGuiKey_PageDown) ||
                     (!text_input && (ImGui::IsKeyPressed(ImGuiKey_Home) ||
                                      ImGui::IsKeyPressed(ImGuiKey_End))))) {
          // Scrolling by hand drops a pending scroll to the selected row,
          // which would otherwise override it.
          scroll_to_row_ = -1;
          float scroll_y = ImGui::GetScrollY();
          float max_scroll = ImGui::GetScrollMaxY();
          if (ImGui::IsKeyPressed(ImGuiKey_Home))
            ImGui::SetScrollY(0);
          else if (ImGui::IsKeyPressed(ImGuiKey_End))
            ImGui::SetScrollY(max_scroll);
          else {
            // Scroll by whole rows, as the snap above would round anything
            // else to the nearest row on the next frame, making the list
            // jump. A page is the step PageUp / PageDown move the selection.
            int rows = 1;
            if (ImGui::IsKeyPressed(ImGuiKey_PageUp) ||
                ImGui::IsKeyPressed(ImGuiKey_PageDown))
              rows = std::max(
                  1,
                  static_cast<int>(ImGui::GetWindowHeight() / row_height) - 1);
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) ||
                ImGui::IsKeyPressed(ImGuiKey_PageUp))
              rows = -rows;
            ImGui::SetScrollY(
                ScrollByRows(scroll_y, max_scroll, row_height, rows));
          }
        }

        int new_row = -1;
        if (!ctrl && !text_input && ImGui::IsKeyPressed(ImGuiKey_Home)) {
          new_row = 0;
        } else if (!ctrl && !text_input && ImGui::IsKeyPressed(ImGuiKey_End)) {
          new_row = commit_count_ - 1;
        } else if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_PageUp)) {
          int page = std::max(
              1, static_cast<int>(ImGui::GetWindowHeight() / row_height) - 1);
          new_row = std::max(0, (selected_row_ < 0 ? 0 : selected_row_) - page);
        } else if (!ctrl && !shift && IsUnownedKeyPressed(ImGuiKey_UpArrow)) {
          new_row = std::max(0, (selected_row_ < 0 ? 0 : selected_row_) - 1);
        } else if (!ctrl && !shift && IsUnownedKeyPressed(ImGuiKey_DownArrow)) {
          new_row = std::min(commit_count_ - 1,
                             (selected_row_ < 0 ? 0 : selected_row_) + 1);
        } else if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_PageDown)) {
          int page = std::max(
              1, static_cast<int>(ImGui::GetWindowHeight() / row_height) - 1);
          new_row = std::min(commit_count_ - 1,
                             (selected_row_ < 0 ? 0 : selected_row_) + page);
        }

        // Bring the selected row into view even when the key doesn't move the
        // selection, e.g. Home with the first row already selected after
        // scrolling it away with Ctrl+Down.
        if (new_row >= 0) {
          if (new_row != selected_row_)
            SelectCommit(new_row);
          scroll_to_row_ = selected_row_;
        }

        // Left/Right: navigate selection history.
        if (!ctrl && !text_input && ImGui::IsKeyPressed(ImGuiKey_LeftArrow) &&
            history_index_ > 0) {
          for (int i = history_index_ - 1; i >= 0; i--) {
            if (RestoreSelection(i)) {
              scroll_to_row_ = selected_row_;
              break;
            }
          }
        } else if (!ctrl && !text_input &&
                   ImGui::IsKeyPressed(ImGuiKey_RightArrow) &&
                   history_index_ >= 0 &&
                   history_index_ < (int)selection_history_.size() - 1) {
          for (int i = history_index_ + 1; i < (int)selection_history_.size();
               i++) {
            if (RestoreSelection(i)) {
              scroll_to_row_ = selected_row_;
              break;
            }
          }
        }
      }

      // Keyboard navigation sets scroll_to_row_ to keep the selected row
      // visible. Like scroll_to_commit_, SetScrollY is clamped by the previous
      // frame's content size, so retry each frame while git log is loading.
      bool scrolling_to_row = false;
      if (scroll_to_row_ >= 0 && !reset_scroll_pos) {
        if (scrollbar_active) {
          scroll_to_row_ = -1;
        } else {
          float scroll_y = ImGui::GetScrollY();
          float window_h = ImGui::GetWindowHeight();
          // Keep a row of context visible beyond the selected one, as gitk
          // does, so the next row is in view before moving onto it. Drop it
          // when the view is too short to show it on both sides. Below the
          // selected row, the row cut off at the bottom of the view counts,
          // as long as at least half of it shows.
          int margin = window_h >= 3.0f * row_height ? 1 : 0;
          int first_row = std::max(0, scroll_to_row_ - margin);
          bool context_below = margin > 0 && scroll_to_row_ < commit_count_ - 1;
          // How far down the view must reach.
          double bottom = static_cast<double>(scroll_to_row_ + 1) * row_height +
                          (context_below ? 0.5 * row_height : 0.0);
          float target = first_row * row_height;
          if (target < scroll_y) {
            ImGui::SetScrollY(target);
            scrolling_to_row = true;
          } else if (bottom - (static_cast<double>(scroll_y) + window_h) >
                     1e-4 * row_height) {
            float max_scroll = ImGui::GetScrollMaxY();
            if (scroll_y >= max_scroll) {
              scroll_to_row_ = -1;  // Already at bottom, can't go further.
            } else if (scroll_to_row_ >= commit_count_ - 1) {
              ImGui::SetScrollY(max_scroll);
              scrolling_to_row = true;
            } else {
              // Bring |bottom| into view, rounded up to a row boundary. The
              // window height is generally not a whole number of rows, and
              // the snap above would round an unaligned target to the nearest
              // row on the next frame, making the list jump. The tolerance
              // matches the check above, so the target passes it.
              double top_row =
                  std::ceil((bottom - window_h) / row_height - 1e-4);
              double aligned = top_row * static_cast<double>(row_height);
              ImGui::SetScrollY(static_cast<float>(
                  std::min(aligned, static_cast<double>(max_scroll))));
              scrolling_to_row = true;
            }
          } else {
            scroll_to_row_ = -1;
          }
        }
      }

      // A scroll set now takes effect on the next frame, when the table's
      // window begins. Until then, keep the highlight on the row it was on,
      // so that it doesn't step onto the newly selected row and then move
      // back with the list as it scrolls.
      int highlight_row = selected_row_;
      if (scrolling_to_row && prev_selected_row >= 0)
        highlight_row = prev_selected_row;

      const std::string& head_branch = ref_decorations_.head_branch();

      // The commit indices on screen, for the commit search to check first.
      {
        int first_row = static_cast<int>(ImGui::GetScrollY() / row_height);
        int rows_shown =
            static_cast<int>(ImGui::GetWindowHeight() / row_height) + 1;
        int commits_n = static_cast<int>(commit_history.size());
        visible_first_ = std::clamp(first_row - synthetic_rows, 0,
                                    std::max(0, commits_n - 1));
        visible_last_ = std::clamp(first_row + rows_shown - synthetic_rows, 0,
                                   std::max(0, commits_n - 1));
        if (commits_n == 0)
          visible_first_ = visible_last_ = -1;
      }

      ImGuiListClipper clipper;
      clipper.Begin(commit_count_, row_height);
      while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
          ImGui::PushID(row);
          ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);

          if (has_unstaged_changes_ && row == 0) {
            // "Unstaged changes" synthetic row.
            ImGui::TableSetColumnIndex(0);
            ImVec2 cursor = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##row", highlight_row == 0,
                                  ImGuiSelectableFlags_SpanAllColumns |
                                      ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0, row_height))) {
              SelectCommit(0, false, true);
            }
            {
              ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                  default_window_padding);
              ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                                  default_item_spacing);
              if (ImGui::BeginPopupContextItem()) {
                if (selected_row_ != 0)
                  SelectCommit(0);
                bool busy = runner_.IsCommandBusy();
                if (ImGui::MenuItem("Stage All Files to Commit", nullptr, false,
                                    !busy))
                  runner_.Run({"add", "-A"}, RefreshScope::kLocal);
                if (ImGui::MenuItem("Revert All Files", nullptr, false, !busy))
                  delegate_.OnRevertAllRequested();
                ImGui::EndPopup();
              }
              ImGui::PopStyleVar(2);
            }
            ImGui::SetCursorScreenPos(cursor);
            ImGui::TextUnformatted("Unstaged changes");
          } else if (has_staged_changes_ && row == staged_row) {
            // "Staged changes" synthetic row.
            ImGui::TableSetColumnIndex(0);
            ImVec2 cursor = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##row", highlight_row == row,
                                  ImGuiSelectableFlags_SpanAllColumns |
                                      ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0, row_height))) {
              SelectCommit(row, false, true);
            }
            {
              ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                  default_window_padding);
              ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                                  default_item_spacing);
              if (ImGui::BeginPopupContextItem()) {
                if (selected_row_ != row)
                  SelectCommit(row);
                bool busy = runner_.IsCommandBusy();
                if (ImGui::MenuItem("Unstage All Files from Commit", nullptr,
                                    false, !busy))
                  runner_.Run({"reset", "HEAD"}, RefreshScope::kLocal);
                if (ImGui::MenuItem("Commit", nullptr, false, !busy)) {
                  commit_modal_.Open(false);
                }
                ImGui::EndPopup();
              }
              ImGui::PopStyleVar(2);
            }
            ImGui::SetCursorScreenPos(cursor);
            ImGui::TextUnformatted("Staged changes");
          } else {
            int ci = row - synthetic_rows;

            // Column 0: graph + commit message.
            // An invisible Selectable spanning all columns provides row
            // selection highlighting. SetCursorScreenPos restores the cursor so
            // the colored text renders on top of the selectable background.
            // Screen coordinates are used throughout the row: window-local
            // ones (GetCursorPos) grow with the scroll offset, and past 2^24
            // pixels a float can't hold them exactly, so restoring the cursor
            // would shift rows by a pixel or more near the end of huge logs.
            ImGui::TableSetColumnIndex(0);
            ImVec2 cursor = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##row", highlight_row == row,
                                  ImGuiSelectableFlags_SpanAllColumns |
                                      ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0, row_height))) {
              SelectCommit(row, false, true);
            }

            // Drop target for tag and branch labels dragged from another
            // commit.
            if (ImGui::BeginDragDropTarget()) {
              RefDragPayload ref;
              if (DecodeRefDragPayload(ImGui::GetDragDropPayload(), ref) &&
                  ref.commit != commit_history[ci].commit &&
                  !runner_.IsBusy() &&
                  ImGui::AcceptDragDropPayload(kRefDragPayloadType)) {
                MoveRef(ref.kind == LabelKind::kTag, ref.name,
                        commit_history[ci].commit);
              }
              ImGui::EndDragDropTarget();
            }

            // Right-click context menu for commit rows.
            if (context_menu_.RenderCommitMenu(
                    commit_history[ci].commit,
                    commit_history[ci].message.empty()
                        ? std::string()
                        : commit_history[ci].message[0],
                    default_window_padding, default_item_spacing))
              SelectCommit(row);

            ImGui::SetCursorScreenPos(cursor);
            float text_offset =
                graph_.RowColumns(ci) * lane_spacing + lane_spacing * 0.5f;

            // Draw graph on top of the highlight.
            ImDrawList* dl = ImGui::GetWindowDrawList();
            graph_.Draw(dl, ci, cursor, row_height, lane_spacing);

            // Advance cursor past the graph for this row's text.
            ImGui::SetCursorScreenPos(ImVec2(cursor.x + text_offset, cursor.y));

            const RefDecorations::Decoration* decoration =
                ref_decorations_.Find(commit_history[ci].commit);
            CommitSearchRowState search_state = search_row_state(ci);
            bool flagged = search_state == CommitSearchRowState::kMatch;
            // The text is drawn in the disabled color, the labels' by
            // RenderBranchLabels() so their context menus aren't.
            bool unreachable = reset_reachability_.IsUnreachable(ci);

            TagTooltipArgs tooltip_args{any_tag_hovered,
                                        tag_tooltip_suppressed_,
                                        default_window_padding};
            ContextMenuArgs ctx_args{context_menu_, commit_history[ci].commit,
                                     default_window_padding,
                                     default_item_spacing};
            bool has_labels = decoration != nullptr;
            LabelInteraction labels;
            if (flagged) {
              ImGui::SetCursorScreenPos(
                  ImVec2(cursor.x + text_offset + 1, cursor.y));
              if (has_labels) {
                RenderBranchLabels(decoration->tags, decoration->branches,
                                   decoration->is_stash, head_branch,
                                   unreachable);
              }
              if (unreachable)
                ImGui::PushStyleColor(
                    ImGuiCol_Text,
                    ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
              ImGui::TextUnformatted(commit_history[ci].message[0].c_str());
              if (unreachable)
                ImGui::PopStyleColor();
              ImGui::SetCursorScreenPos(
                  ImVec2(cursor.x + text_offset, cursor.y));
            }
            if (has_labels) {
              labels = RenderBranchLabels(
                  decoration->tags, decoration->branches, decoration->is_stash,
                  head_branch, unreachable, &tooltip_args, &ctx_args);
            }
            if (unreachable)
              ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(
                                                       ImGuiCol_TextDisabled));
            ImGui::TextUnformatted(commit_history[ci].message[0].c_str());
            // The change-based searches check commits in git processes:
            // mark the ones not checked yet and the ones being checked. The
            // table zeroes ItemSpacing, so space them from the subject with
            // the default spacing.
            if (search_state == CommitSearchRowState::kPending) {
              ImGui::SameLine(0, default_item_spacing.x);
              ImGui::TextDisabled("pending");
            } else if (search_state == CommitSearchRowState::kChecking) {
              ImGui::SameLine(0, default_item_spacing.x);
              float h = ImGui::GetTextLineHeight();
              ImVec2 p = ImGui::GetCursorScreenPos();
              DrawBusySpinner(p, ImVec2(p.x + h, p.y + h));
              ImGui::Dummy(ImVec2(h, h));
            }
            if (labels.clicked)
              SelectCommit(row, false, true);
            // A hovered label takes the hover from the row's selectable, so
            // draw the row's hover highlight in its place.
            if (labels.hovered && highlight_row != row &&
                !ImGui::IsDragDropActive()) {
              ImGui::TableSetBgColor(
                  ImGuiTableBgTarget_RowBg1,
                  ImGui::GetColorU32(ImGuiCol_HeaderHovered));
            }

            // Data columns.  Use total_columns captured before BeginTable
            // so the loop never exceeds the table's column count. An
            // unreachable commit's are drawn in the disabled color pushed
            // above.
            for (int col = 0;
                 col < total_columns - 1 &&
                 col < static_cast<int>(settings_.table_columns.size());
                 col++) {
              ImGui::TableSetColumnIndex(col + 1);
              ImVec2 cp = ImGui::GetCursorScreenPos();
              auto data = settings_.table_columns[col];
              switch (data) {
                case ColumnData::kAuthor:
                  if (flagged) {
                    ImGui::SetCursorScreenPos(
                        ImVec2(cp.x + default_cell_padding.x + 1, cp.y));
                    ImGui::TextUnformatted(commit_history[ci].author.c_str());
                  }
                  ImGui::SetCursorScreenPos(
                      ImVec2(cp.x + default_cell_padding.x, cp.y));
                  ImGui::TextUnformatted(commit_history[ci].author.c_str());
                  break;
                case ColumnData::kAuthorDate:
                  if (flagged) {
                    ImGui::SetCursorScreenPos(
                        ImVec2(cp.x + default_cell_padding.x + 1, cp.y));
                    ImGui::TextUnformatted(
                        commit_history[ci].author_date.c_str());
                  }
                  ImGui::SetCursorScreenPos(
                      ImVec2(cp.x + default_cell_padding.x, cp.y));
                  ImGui::TextUnformatted(
                      commit_history[ci].author_date.c_str());
                  break;
                case ColumnData::kCommit:
                  ImGui::SetCursorScreenPos(
                      ImVec2(cp.x + default_cell_padding.x, cp.y));
                  ImGui::TextUnformatted(commit_history[ci].commit.c_str());
                  break;
                case ColumnData::kCommitter:
                  ImGui::SetCursorScreenPos(
                      ImVec2(cp.x + default_cell_padding.x, cp.y));
                  ImGui::TextUnformatted(commit_history[ci].committer.c_str());
                  break;
                case ColumnData::kCommitterDate:
                  ImGui::SetCursorScreenPos(
                      ImVec2(cp.x + default_cell_padding.x, cp.y));
                  ImGui::TextUnformatted(
                      commit_history[ci].committer_date.c_str());
                  break;
                case ColumnData::kCount:
                  break;
              }
            }
            if (unreachable)
              ImGui::PopStyleColor();
          }

          ImGui::PopID();
        }
      }

      // Preview of a dragged tag or branch label: the label itself, following
      // the mouse from where it was grabbed and drawn on top of everything.
      RefDragPayload dragged_ref;
      if (DecodeRefDragPayload(ImGui::GetDragDropPayload(), dragged_ref)) {
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        ImVec2 mouse = ImGui::GetMousePos();
        ImVec2 pos(mouse.x - dragged_ref.grab_offset.x,
                   mouse.y - dragged_ref.grab_offset.y);
        LabelFrame frame =
            DrawLabelFrame(fg, pos, dragged_ref.label, dragged_ref.kind);
        uint32_t text_col = ImGui::GetColorU32(ImGuiCol_Text);
        fg->AddText(frame.text_pos, text_col, dragged_ref.label.c_str());
        if (dragged_ref.kind == LabelKind::kBranch &&
            dragged_ref.name == head_branch) {
          // Faux bold, as for the checked-out branch's label in the row.
          fg->AddText(ImVec2(frame.text_pos.x + 1.0f, frame.text_pos.y),
                      text_col, dragged_ref.label.c_str());
        }
      }

      bool is_loading = commit_history.empty() && git_log_.busy();
      if (is_loading || !info_message_.empty()) {
        ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
        ImGui::TableSetColumnIndex(0);
        if (is_loading)
          ImGui::TextDisabled("Loading...");
        else
          ImGui::TextDisabled("%s", info_message_.c_str());
      }

      // Track current column stretch weights after layout is computed.
      {
        ImGuiTable* table = ImGui::GetCurrentTable();
        settings_.table_column_widths.resize(total_columns);
        for (int c = 0; c < total_columns; c++)
          settings_.table_column_widths[c] = table->Columns[c].StretchWeight;
      }
      ImGui::EndTable();
    }
    ImGui::Unindent(left_padding);
    ImGui::PopStyleVar(2);
  }

  if (!any_tag_hovered && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    tag_tooltip_suppressed_ = false;

  ImGui::EndChild();
  ImGui::PopStyleVar();

  commit_modal_.Render();
}
