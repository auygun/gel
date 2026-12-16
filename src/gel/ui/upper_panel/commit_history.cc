// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/upper_panel/commit_history.h"

#include <algorithm>
#include <cfloat>
#include <climits>
#include <cstring>
#include <span>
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

namespace {

struct TagTooltipArgs {
  bool& any_hovered;
  bool tooltip_suppressed;
  ImVec2 window_padding;
  RefDecorations& ref_decorations;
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
// with a hole in the arrow, like a paper tag's eyelet, when |annotated|.
// Branches and the stash are rounded rectangles.
LabelFrame DrawLabelFrame(ImDrawList* dl,
                          ImVec2 pos,
                          const std::string& text,
                          LabelKind kind,
                          bool annotated = false) {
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
    if (annotated) {
      // Within the arrow, so the label is as wide as a lightweight tag's.
      // Filled with the border color rather than cut out: the row behind
      // can be any color, such as the selection's.
      dl->AddCircleFilled(ImVec2(tip_x + arrow_w * 0.75f, mid_y),
                          font_size * 0.15f, border);
    }
  } else {
    dl->AddRectFilled(rect_min, rect_max, bg, rounding);
    dl->AddRect(rect_min, rect_max, border, rounding);
  }

  return {rect_min, rect_max, ImVec2(rect_min.x + pad_x, rect_min.y + pad_y)};
}

// Draws the tagger, date and message of an annotated tag in a tooltip, cut to
// |max_lines| lines of the message.
void RenderTagMessage(const RefDecorations::TagMessage& message,
                      int max_lines) {
  if (!message.loaded) {
    ImGui::TextDisabled("Loading...");
    return;
  }
  if (!message.tagger.empty())
    ImGui::Text("Tagger: %s", message.tagger.c_str());
  if (!message.date.empty())
    ImGui::Text("Date:   %s", message.date.c_str());
  std::string_view text = message.message;
  bool truncated = message.truncated;
  size_t pos = 0;
  for (int line = 1; line <= max_lines; ++line) {
    size_t nl = text.find('\n', pos);
    if (nl == std::string_view::npos)
      break;
    if (line == max_lines) {
      text = text.substr(0, nl);
      truncated = true;
      break;
    }
    pos = nl + 1;
  }
  if (!text.empty()) {
    ImGui::Spacing();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() +
                           ImGui::GetFontSize() * 40.0f);
    ImGui::TextUnformatted(text.data(), text.data() + text.size());
    ImGui::PopTextWrapPos();
  }
  if (truncated)
    ImGui::TextDisabled("...");
}

// Shows a tooltip for the last item, a label standing for |tags|, after the
// hover delay. With |show_names|, the tags are drawn as labels, each annotated
// one followed by its tagger, date and message. Otherwise |tags| is a single
// tag, and the tooltip shows only that, like "git show", if it is annotated.
void TagTooltip(TagTooltipArgs& args,
                std::span<const std::string> tags,
                bool show_names) {
  // Lines of each message when there are several, so the tooltip fits on the
  // screen.
  constexpr int kMaxLinesOfSeveral = 10;

  if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    return;
  args.any_hovered = true;
  // The messages are requested on hover rather than when the tooltip shows,
  // so they are usually loaded by then.
  bool any_message = false;
  for (const auto& tag : tags)
    any_message |= args.ref_decorations.GetTagMessage(tag) != nullptr;
  if (args.tooltip_suppressed || (!any_message && !show_names))
    return;
  if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal |
                            ImGuiHoveredFlags_Stationary |
                            ImGuiHoveredFlags_AllowWhenDisabled)) {
    return;
  }

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, args.window_padding);
  bool open = ImGui::BeginTooltip();
  ImGui::PopStyleVar();
  if (!open)
    return;
  if (!show_names) {
    ImGui::Text("tag %s", tags[0].c_str());
    RenderTagMessage(*args.ref_decorations.GetTagMessage(tags[0]), INT_MAX);
  } else {
    // As labels, so annotated tags stand out as in the row.
    ImDrawList* dl = ImGui::GetWindowDrawList();
    uint32_t text_col = ImGui::GetColorU32(ImGuiCol_Text);
    int max_lines = tags.size() > 1 ? kMaxLinesOfSeveral : INT_MAX;
    bool prev_message = false;
    for (const auto& tag : tags) {
      const RefDecorations::TagMessage* message =
          args.ref_decorations.GetTagMessage(tag);
      // Apart from the message above or below.
      if (prev_message || (message && &tag != &tags[0]))
        ImGui::Spacing();
      ImVec2 pos = ImGui::GetCursorScreenPos();
      LabelFrame frame =
          DrawLabelFrame(dl, pos, tag, LabelKind::kTag, message != nullptr);
      dl->AddText(frame.text_pos, text_col, tag.c_str());
      ImGui::Dummy(ImVec2(frame.rect_max.x - pos.x, frame.rect_max.y - pos.y));
      if (message) {
        ImGui::Indent();
        RenderTagMessage(*message, max_lines);
        ImGui::Unindent();
      }
      prev_message = message != nullptr;
    }
  }
  ImGui::EndTooltip();
}

// Renders stash, tag and branch labels as individually bordered rectangles.
// The stash label comes first, then tags with a left-pointing arrow shape, then
// branches as rounded rectangles. Annotated tags get a hole in the arrow. The
// checked-out branch is drawn bold. When |tooltip_args| is provided, collapsed
// tags show the full tag list on hover, and annotated tags their message. When
// |ctx_args| is provided, labels get context menus, and tags and local branches
// can be dragged onto another commit to move them. With |disabled| the label
// text is drawn in the disabled color.
struct LabelInteraction {
  bool clicked = false;
  bool hovered = false;
};
LabelInteraction RenderBranchLabels(
    const std::vector<std::string>& tags,
    const std::vector<RefDecorations::BranchInfo>& branches,
    bool is_stash,
    const RefDecorations& ref_decorations,
    bool disabled,
    TagTooltipArgs* tooltip_args = nullptr,
    ContextMenuArgs* ctx_args = nullptr) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  float spacing = ImGui::GetFontSize() * 0.3f;
  const std::string& head_branch = ref_decorations.head_branch();

  LabelInteraction result;

  // |ref_name| is the full name of the ref the label stands for, or null when
  // the label can't be dragged.
  auto render_label = [&](const std::string& name, LabelKind kind,
                          const std::string* ref_name = nullptr,
                          bool annotated = false) {
    bool is_head = kind == LabelKind::kBranch && (name == head_branch);

    ImVec2 cursor_screen = ImGui::GetCursorScreenPos();
    auto [rect_min, rect_max, text_pos] =
        DrawLabelFrame(dl, cursor_screen, name, kind, annotated);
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
        // The label stands for all of them, so any annotated one counts.
        bool any_annotated =
            std::any_of(tags.begin(), tags.end(), [&](const std::string& tag) {
              return ref_decorations.IsAnnotatedTag(tag);
            });
        render_label(std::to_string(tags.size()) + " tags", LabelKind::kTag,
                     nullptr, any_annotated);
      } else {
        std::string truncated =
            tags[0].substr(0, base::Utf8SafePrefixLength(tags[0], 13)) + "..";
        render_label(truncated, LabelKind::kTag, &tags[0],
                     ref_decorations.IsAnnotatedTag(tags[0]));
      }
      // A single tag's menu has its items right away, not in a submenu.
      if (ctx_args && tags.size() > 1) {
        ctx_args->menu.RenderCollapsedTagMenu(tags, ctx_args->commit,
                                              ctx_args->window_padding,
                                              ctx_args->item_spacing);
      } else if (ctx_args) {
        ctx_args->menu.RenderTagMenu(0, tags[0], ctx_args->commit,
                                     ctx_args->window_padding,
                                     ctx_args->item_spacing);
      }
      if (tooltip_args)
        TagTooltip(*tooltip_args, tags, true);
    } else {
      int tag_idx = 0;
      for (const auto& name : tags) {
        render_label(name, LabelKind::kTag, &name,
                     ref_decorations.IsAnnotatedTag(name));
        if (tooltip_args)
          TagTooltip(*tooltip_args, {&name, 1}, false);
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
      commit_modal_(runner, git_repo),
      table_(*this) {
  table_.set_column_weights(&settings_.table_column_widths);
}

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
    table_.CancelScroll();
    RecordSelection(skip_record);
    delegate_.OnCommitSelected(selected_commit_, false, restoring_selection_);
  } else if (same_row) {
    scroll_to_commit_.clear();
    table_.CancelScroll();
    delegate_.OnCommitSelected(selected_commit_, user_click,
                               restoring_selection_);
  }
}

void CommitHistory::ScrollToSelected() {
  scroll_to_commit_ = selected_commit_;
  scroll_search_offset_ = 0;
  table_.CancelScroll();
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
    ForceTag(runner_, ref_decorations_, name, commit);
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

void CommitHistory::Update(const SearchRowStates& search_row_state) {
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    tag_tooltip_suppressed_ = true;
  any_tag_hovered_ = false;

  commits_ = git_log_.GetCommits();
  search_row_state_ = &search_row_state;

  // A new lane cap rebuilds the graph's layout from the first commit.
  graph_.SetMaxLanes(settings_.commit_graph_max_lanes);
  graph_.Update(commits_);
  // Finding the commits to draw disabled is spread over frames.
  if (reset_reachability_.Update(commits_, !git_log_.busy()))
    delegate_.OnKeepDrawingRequested();

  std::string_view status = info_message_;
  if (commits_.empty() && git_log_.busy())
    status = "Loading...";
  int row_count = static_cast<int>(commits_.size()) + SyntheticRows();
  int column_count = 1 + static_cast<int>(settings_.table_columns.size());
  if (table_.Update(ImVec2(-FLT_MIN, settings_.upper_panel_height),
                    ImGuiChildFlags_ResizeY | ImGuiChildFlags_Borders,
                    row_count, column_count, status)) {
    settings_.upper_panel_height = table_.size().y;
  }

  // The commit indices on screen, for the commit search to check first.
  {
    int commits_n = static_cast<int>(commits_.size());
    int synthetic_rows = SyntheticRows();
    visible_first_ = std::clamp(table_.first_visible_row() - synthetic_rows, 0,
                                std::max(0, commits_n - 1));
    visible_last_ = std::clamp(table_.last_visible_row() - synthetic_rows, 0,
                               std::max(0, commits_n - 1));
    if (commits_n == 0)
      visible_first_ = visible_last_ = -1;
  }

  // Preview of a dragged tag or branch label: the label itself, following the
  // mouse from where it was grabbed and drawn on top of everything. Drawn here
  // so it stays visible when the source row scrolls out of view.
  RefDragPayload dragged_ref;
  if (DecodeRefDragPayload(ImGui::GetDragDropPayload(), dragged_ref)) {
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    ImVec2 mouse = ImGui::GetMousePos();
    ImVec2 pos(mouse.x - dragged_ref.grab_offset.x,
               mouse.y - dragged_ref.grab_offset.y);
    LabelFrame frame =
        DrawLabelFrame(fg, pos, dragged_ref.label, dragged_ref.kind,
                       dragged_ref.kind == LabelKind::kTag &&
                           ref_decorations_.IsAnnotatedTag(dragged_ref.name));
    uint32_t text_col = ImGui::GetColorU32(ImGuiCol_Text);
    fg->AddText(frame.text_pos, text_col, dragged_ref.label.c_str());
    if (dragged_ref.kind == LabelKind::kBranch &&
        dragged_ref.name == ref_decorations_.head_branch()) {
      // Faux bold, as for the checked-out branch's label in the row.
      fg->AddText(ImVec2(frame.text_pos.x + 1.0f, frame.text_pos.y), text_col,
                  dragged_ref.label.c_str());
    }
  }

  if (!any_tag_hovered_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
    tag_tooltip_suppressed_ = false;

  commits_ = {};
  search_row_state_ = nullptr;

  commit_modal_.Render();
}

void CommitHistory::OnRowSelected(int row, bool user_click) {
  SelectCommit(row, false, user_click);
}

bool CommitHistory::OnLeftRightKey(int direction) {
  // Navigate the selection history, skipping entries that no longer resolve
  // to a row.
  if (history_index_ < 0)
    return false;
  for (int i = history_index_ + direction;
       i >= 0 && i < static_cast<int>(selection_history_.size());
       i += direction) {
    if (RestoreSelection(i))
      return true;
  }
  return false;
}

bool CommitHistory::AutoscrollsDuringDrag(const ImGuiPayload& payload) const {
  // Autoscroll while a tag or branch label is dragged to another commit.
  return payload.IsDataType(kRefDragPayloadType);
}

void CommitHistory::OnUserScroll() {
  scroll_to_commit_.clear();
}

void CommitHistory::UpdateScrollTarget() {
  // After a refresh, scan for the previously selected commit and scroll to its
  // new position once it appears in the repopulated list. SetScrollY targets
  // are clamped by the previous frame's content size, so keep applying each
  // frame until the content grows large enough for the scroll to stick. The
  // table cancels it if the user grabs the scrollbar.
  if (scroll_to_commit_.empty())
    return;
  if (scroll_search_offset_ < commits_.size()) {
    auto it = std::find_if(
        commits_.begin() + scroll_search_offset_, commits_.end(),
        [&](const auto& c) { return c.commit == scroll_to_commit_; });
    scroll_search_offset_ = commits_.size();
    if (it != commits_.end()) {
      SelectCommit(static_cast<int>(it - commits_.begin()) + SyntheticRows());
      table_.CenterOnRow(selected_row_);
      scroll_to_commit_.clear();
    }
  } else {
    // Row already loaded but commit not found yet. Re-select so the diff
    // updates immediately; keep searching in case the original commit appears
    // later in the log.
    int ci = selected_row_ - SyntheticRows();
    if (ci >= 0 && ci < static_cast<int>(commits_.size()) &&
        commits_[ci].commit != selected_commit_) {
      SelectCommit(selected_row_);
    }
    if (!git_log_.busy())
      scroll_to_commit_.clear();
  }
}

void CommitHistory::RenderRow(const Table::RowContext& row) {
  if (has_unstaged_changes_ && row.row == 0)
    RenderUnstagedRow(row);
  else if (has_staged_changes_ && row.row == (has_unstaged_changes_ ? 1 : 0))
    RenderStagedRow(row);
  else
    RenderCommitRow(row);
}

void CommitHistory::RenderUnstagedRow(const Table::RowContext& row) {
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, row.window_padding);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, row.item_spacing);
  if (ImGui::BeginPopupContextItem()) {
    if (selected_row_ != row.row)
      SelectCommit(row.row);
    bool busy = runner_.IsCommandBusy();
    if (ImGui::MenuItem("Stage All Files to Commit", nullptr, false, !busy))
      runner_.Run({"add", "-A"}, RefreshScope::kLocal);
    // The path filter from the command line can't be passed on reliably:
    // made relative to the top level, a pathspec with magic, such as
    // ":(exclude)dir", would no longer exclude anything.
    bool filtered = git_log_.HasPathFilter();
    if (ImGui::MenuItem("Revert All Files", nullptr, false, !busy && !filtered))
      delegate_.OnRevertAllRequested();
    if (filtered && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal |
                                         ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip("Not available with a path filter");
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(2);
  ImGui::SetCursorScreenPos(row.pos);
  ImGui::TextUnformatted("Unstaged changes");
}

void CommitHistory::RenderStagedRow(const Table::RowContext& row) {
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, row.window_padding);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, row.item_spacing);
  if (ImGui::BeginPopupContextItem()) {
    if (selected_row_ != row.row)
      SelectCommit(row.row);
    bool busy = runner_.IsCommandBusy();
    // Limited to paths, so that it keeps the state of a merge, cherry-pick or
    // revert, which a plain "git reset HEAD" ends, and works before the first
    // commit, when HEAD doesn't resolve.
    if (ImGui::MenuItem("Unstage All Files from Commit", nullptr, false, !busy))
      runner_.Run({"reset", "--", "."}, RefreshScope::kLocal);
    if (ImGui::MenuItem("Commit", nullptr, false, !busy))
      commit_modal_.Open(false);
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(2);
  ImGui::SetCursorScreenPos(row.pos);
  ImGui::TextUnformatted("Staged changes");
}

void CommitHistory::RenderCommitRow(const Table::RowContext& row) {
  int ci = row.row - SyntheticRows();
  const GitLog::CommitInfo& info = commits_[ci];
  ImVec2 cursor = row.pos;
  float lane_spacing = row.height * 0.75f;

  // Drop target for tag and branch labels dragged from another commit.
  if (ImGui::BeginDragDropTarget()) {
    RefDragPayload ref;
    if (DecodeRefDragPayload(ImGui::GetDragDropPayload(), ref) &&
        ref.commit != info.commit && !runner_.IsBusy() &&
        ImGui::AcceptDragDropPayload(kRefDragPayloadType)) {
      MoveRef(ref.kind == LabelKind::kTag, ref.name, info.commit);
    }
    ImGui::EndDragDropTarget();
  }

  // Right-click context menu for commit rows.
  if (context_menu_.RenderCommitMenu(
          info.commit, info.message.empty() ? std::string() : info.message[0],
          row.window_padding, row.item_spacing))
    SelectCommit(row.row);

  // Column 0: graph + commit message. Draw the graph on top of the highlight.
  ImGui::SetCursorScreenPos(cursor);
  float text_offset =
      graph_.RowColumns(ci) * lane_spacing + lane_spacing * 0.5f;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  graph_.Draw(dl, ci, cursor, row.height, lane_spacing);

  // Advance cursor past the graph for this row's text.
  ImGui::SetCursorScreenPos(ImVec2(cursor.x + text_offset, cursor.y));

  const RefDecorations::Decoration* decoration =
      ref_decorations_.Find(info.commit);
  CommitSearchRowState search_state = (*search_row_state_)(ci);
  bool flagged = search_state == CommitSearchRowState::kMatch;
  // The text is drawn in the disabled color, the labels' by
  // RenderBranchLabels() so their context menus aren't.
  bool unreachable = reset_reachability_.IsUnreachable(ci);

  TagTooltipArgs tooltip_args{any_tag_hovered_, tag_tooltip_suppressed_,
                              row.window_padding, ref_decorations_};
  ContextMenuArgs ctx_args{context_menu_, info.commit, row.window_padding,
                           row.item_spacing};
  bool has_labels = decoration != nullptr;
  LabelInteraction labels;
  if (flagged) {
    ImGui::SetCursorScreenPos(ImVec2(cursor.x + text_offset + 1, cursor.y));
    if (has_labels) {
      RenderBranchLabels(decoration->tags, decoration->branches,
                         decoration->is_stash, ref_decorations_, unreachable);
    }
    if (unreachable)
      ImGui::PushStyleColor(ImGuiCol_Text,
                            ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextUnformatted(info.message[0].c_str());
    if (unreachable)
      ImGui::PopStyleColor();
    ImGui::SetCursorScreenPos(ImVec2(cursor.x + text_offset, cursor.y));
  }
  if (has_labels) {
    labels = RenderBranchLabels(decoration->tags, decoration->branches,
                                decoration->is_stash, ref_decorations_,
                                unreachable, &tooltip_args, &ctx_args);
  }
  if (unreachable)
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
  ImGui::TextUnformatted(info.message[0].c_str());
  // The change-based searches check commits in git processes: mark the ones
  // not checked yet and the ones being checked. The table zeroes ItemSpacing,
  // so space them from the subject with the default spacing.
  if (search_state == CommitSearchRowState::kPending) {
    ImGui::SameLine(0, row.item_spacing.x);
    ImGui::TextDisabled("pending");
  } else if (search_state == CommitSearchRowState::kChecking) {
    ImGui::SameLine(0, row.item_spacing.x);
    float h = ImGui::GetTextLineHeight();
    ImVec2 p = ImGui::GetCursorScreenPos();
    DrawBusySpinner(p, ImVec2(p.x + h, p.y + h));
    ImGui::Dummy(ImVec2(h, h));
  }
  if (labels.clicked)
    SelectCommit(row.row, false, true);
  // A hovered label takes the hover from the row's selectable, so draw the
  // row's hover highlight in its place.
  if (labels.hovered && !row.highlighted && !ImGui::IsDragDropActive()) {
    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1,
                           ImGui::GetColorU32(ImGuiCol_HeaderHovered));
  }

  // Data columns. Bounded by the table's column count too, set up from the
  // settings at the start of the frame. An unreachable commit's are drawn in
  // the disabled color pushed above.
  int columns = ImGui::TableGetColumnCount();
  for (int col = 0; col + 1 < columns &&
                    col < static_cast<int>(settings_.table_columns.size());
       col++) {
    ImGui::TableSetColumnIndex(col + 1);
    ImVec2 cp = ImGui::GetCursorScreenPos();
    const std::string* text = nullptr;
    // Search matches are drawn in faux bold.
    bool bold = false;
    switch (settings_.table_columns[col]) {
      case ColumnData::kAuthor:
        text = &info.author;
        bold = flagged;
        break;
      case ColumnData::kAuthorDate:
        text = &info.author_date;
        bold = flagged;
        break;
      case ColumnData::kCommit:
        text = &info.commit;
        break;
      case ColumnData::kCommitter:
        text = &info.committer;
        break;
      case ColumnData::kCommitterDate:
        text = &info.committer_date;
        break;
      case ColumnData::kCount:
        break;
    }
    if (!text)
      continue;
    if (bold) {
      ImGui::SetCursorScreenPos(ImVec2(cp.x + row.cell_padding.x + 1, cp.y));
      ImGui::TextUnformatted(text->c_str());
    }
    ImGui::SetCursorScreenPos(ImVec2(cp.x + row.cell_padding.x, cp.y));
    ImGui::TextUnformatted(text->c_str());
  }
  if (unreachable)
    ImGui::PopStyleColor();
}
