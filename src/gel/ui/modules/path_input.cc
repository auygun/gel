// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/modules/path_input.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

#include "base/text_search.h"
#include "base/utf8.h"
#include "gel/ui/style.h"
#include "gel/ui/utils.h"
#include "third_party/imgui/imgui/imgui_internal.h"

namespace {

// The best matches kept, and the rows of them shown without scrolling.
constexpr size_t kMaxSuggestions = 200;
constexpr int kMaxVisibleRows = 12;

// Paths matched per frame.
constexpr int kScanPerFrame = 50000;

// The file name part of |path|.
std::string_view FileName(std::string_view path) {
  size_t slash = path.rfind('/');
  return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

}  // namespace

PathInput::PathInput(std::function<int()> count,
                     std::function<const std::string&(int)> path_at,
                     std::function<void()> keep_drawing)
    : count_(std::move(count)),
      path_at_(std::move(path_at)),
      keep_drawing_(std::move(keep_drawing)) {}

PathInput::~PathInput() = default;

int PathInput::InputCallback(ImGuiInputTextCallbackData* data) {
  auto* self = static_cast<PathInput*>(data->UserData);
  const ImGuiIO& io = ImGui::GetIO();
  // Leave modified keys to their own shortcuts.
  if (io.KeyShift || io.KeyCtrl || io.KeyAlt || io.KeySuper)
    return 0;
  if (!self->list_shown() || self->suggestions_.empty())
    return 0;
  if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory) {
    self->MoveHighlight(data->EventKey == ImGuiKey_UpArrow ? -1 : 1);
  } else if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion) {
    std::string_view path =
        self->path_at_(self->suggestions_[self->highlight_].index);
    path = path.substr(0, base::Utf8SafePrefixLength(path, data->BufSize - 1));
    data->DeleteChars(0, data->BufTextLen);
    data->InsertChars(0, path.data(), path.data() + path.size());
  }
  return 0;
}

void PathInput::MoveHighlight(int delta) {
  int count = static_cast<int>(suggestions_.size());
  if (count == 0)
    return;
  highlight_ = std::clamp(highlight_ + delta, 0, count - 1);
  highlight_moved_ = true;
  scroll_to_highlight_ = true;
}

void PathInput::SetQuery(const char* query) {
  base::ToLowerAscii(query_, query);
  terms_.clear();
  std::string_view rest = query_;
  while (!rest.empty()) {
    size_t start = rest.find_first_not_of(' ');
    if (start == std::string_view::npos)
      break;
    rest.remove_prefix(start);
    size_t end = std::min(rest.find(' '), rest.size());
    terms_.emplace_back(rest.substr(0, end));
    rest.remove_prefix(end);
  }
  scanned_ = 0;
  suggestions_.clear();
  highlight_ = 0;
  highlight_moved_ = false;
  scroll_to_highlight_ = true;
}

int PathInput::Rank(const std::string& lower_path) const {
  for (const std::string& term : terms_) {
    if (lower_path.find(term) == std::string::npos)
      return -1;
  }
  // The path typed in full, then by where the last word is: what is typed
  // last is most often (part of) the file name.
  if (lower_path == query_)
    return 0;
  std::string_view name = FileName(lower_path);
  size_t pos = name.find(terms_.back());
  if (pos == 0)
    return 1;
  if (pos != std::string_view::npos)
    return 2;
  if (lower_path.starts_with(terms_.front()))
    return 3;
  return 4;
}

void PathInput::Scan() {
  if (!list_shown())
    return;
  int count = count_();
  int end = std::min(count, scanned_ + kScanPerFrame);
  for (; scanned_ < end; scanned_++) {
    const std::string& path = path_at_(scanned_);
    base::ToLowerAscii(scratch_, path);
    int tier = Rank(scratch_);
    if (tier < 0)
      continue;
    Suggestion s{tier, static_cast<int>(path.size()), scanned_};
    if (suggestions_.size() >= kMaxSuggestions && !(s < suggestions_.back()))
      continue;
    auto at = std::upper_bound(suggestions_.begin(), suggestions_.end(), s);
    // The highlight stays on the path the user moved it to.
    if (highlight_moved_ && at - suggestions_.begin() <= highlight_)
      highlight_++;
    suggestions_.insert(at, s);
    if (suggestions_.size() > kMaxSuggestions)
      suggestions_.pop_back();
    highlight_ =
        std::min(highlight_, static_cast<int>(suggestions_.size()) - 1);
  }
  if (scanned_ < count)
    keep_drawing_();
}

void PathInput::Render(float width,
                       const std::string& path,
                       const char* idle_hint,
                       int generation) {
  if (width <= 0)
    width = ImGui::GetContentRegionAvail().x;
  // Before the field's callback reads the suggestions, which index the paths.
  if (generation != generation_) {
    generation_ = generation;
    SetQuery(input_);
  }

  // A click on the list takes the focus from the field, and RenderSuggestions()
  // is too late to tell that the list was clicked rather than elsewhere.
  ImGuiWindow* hovered = ImGui::GetCurrentContext()->HoveredWindow;
  if (list_window_ != 0 && hovered && hovered->RootWindow->ID == list_window_ &&
      ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    list_held_ = true;

  // Shows the path while it isn't being edited.
  if (!active_ && !edited_ && path != input_) {
    std::string_view text = path;
    text = text.substr(0, base::Utf8SafePrefixLength(text, kInputSize - 1));
    memcpy(input_, text.data(), text.size());
    input_[text.size()] = '\0';
  }

  // Looks like the diff's file header bars.
  ImU32 bg = GetSyntaxPalette().file_header_bg;
  ImGui::PushStyleColor(ImGuiCol_FrameBg, bg);
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, bg);
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, bg);
  ImGui::PushStyleColor(ImGuiCol_Text, ResolveColor(ColorId::kDefaultBold));
  ImGui::SetNextItemWidth(width);
  ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue |
                              ImGuiInputTextFlags_ElideLeft |
                              ImGuiInputTextFlags_CallbackHistory |
                              ImGuiInputTextFlags_CallbackCompletion;
  // A click selects all of the path, to type another in its place; the
  // focus coming back after a click on the list keeps the text as it was.
  if (refocus_frames_ == 0)
    flags |= ImGuiInputTextFlags_AutoSelectAll;
  bool entered =
      ImGui::InputTextWithHint("##path_input", idle_hint, input_, kInputSize,
                               flags, &PathInput::InputCallback, this);
  ImGui::PopStyleColor(4);
  field_min_ = ImGui::GetItemRectMin();
  field_max_ = ImGui::GetItemRectMax();
  active_ = ImGui::IsItemActive();
  if (std::exchange(focus_, false)) {
    refocus_ = false;
    refocus_frames_ = 0;
    ImGui::SetKeyboardFocusHere(-1);
  } else if (std::exchange(refocus_, false)) {
    ImGui::SetKeyboardFocusHere(-1);
    refocus_frames_ = 3;
  } else if (active_ || list_held_) {
    refocus_frames_ = 0;
  } else if (refocus_frames_ > 0) {
    refocus_frames_--;
  }
  if (active_)
    InputTextPrimaryPaste(input_, kInputSize);

  // Any change, typed or pasted.
  bool changed = text_ != input_;
  if (changed)
    text_ = input_;
  if (changed && active_) {
    edited_ = true;
    SetQuery(input_);
  }

  if (entered && list_shown()) {
    if (highlight_moved_) {
      // The one the user chose.
      picked_ = suggestions_[highlight_].index;
    } else {
      // Scan the rest first, so that Enter picks the best match rather than
      // the best one found so far.
      while (scanned_ < count_())
        Scan();
      if (!suggestions_.empty())
        picked_ = suggestions_.front().index;
    }
  }
  if (!active_ && !list_held_ && refocus_frames_ == 0)
    edited_ = false;
  Scan();
}

void PathInput::RenderRow(int row, float width, float height, bool hovered) {
  const std::string& path = path_at_(suggestions_[row].index);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(width, height));
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (row == highlight_ || hovered) {
    dl->AddRectFilled(
        pos, ImVec2(pos.x + width, pos.y + height),
        ImGui::GetColorU32(row == highlight_ ? ImGuiCol_Header
                                             : ImGuiCol_HeaderHovered));
  }

  const char* begin = path.c_str();
  const char* end = begin + path.size();
  // A path too long for the row is cut off at its start, as the field does,
  // to keep the file name in view.
  float pad = ImGui::GetStyle().FramePadding.x;
  float overflow = ImGui::CalcTextSize(begin, end).x - (width - pad * 2);
  ImVec2 text_pos(pos.x + pad - std::max(0.0f, overflow),
                  pos.y + (height - ImGui::GetTextLineHeight()) * 0.5f);
  ImGui::PushClipRect(ImVec2(pos.x + pad, pos.y),
                      ImVec2(pos.x + width - pad, pos.y + height), true);

  // The words typed, behind the path: the last place each is found, which
  // is in the file name if it is anywhere in it.
  base::ToLowerAscii(scratch_, path);
  std::vector<bool>& matched = matched_scratch_;
  matched.assign(path.size(), false);
  ImU32 match_bg = GetSyntaxPalette().search_match_bg;
  float line_h = ImGui::GetTextLineHeight();
  for (const std::string& term : terms_) {
    size_t at = scratch_.rfind(term);
    if (at == std::string::npos)
      continue;
    std::fill_n(matched.begin() + at, term.size(), true);
    float x0 = ImGui::CalcTextSize(begin, begin + at).x;
    float x1 = x0 + ImGui::CalcTextSize(begin + at, begin + at + term.size()).x;
    dl->AddRectFilled(ImVec2(text_pos.x + x0, text_pos.y),
                      ImVec2(text_pos.x + x1, text_pos.y + line_h), match_bg);
  }

  // The directory dimmed, so that the file names stand out, but not where
  // it matches: dimmed text is hard to read on the match background.
  size_t name = path.size() - FileName(path).size();
  ImU32 text_col = ImGui::GetColorU32(ImGuiCol_Text);
  ImU32 dim_col = ResolveColor(ColorId::kTextDisabled);
  for (size_t i = 0; i < path.size();) {
    bool dim = i < name && !matched[i];
    size_t j = i + 1;
    while (j < path.size() && (j < name && !matched[j]) == dim)
      j++;
    dl->AddText(text_pos, dim ? dim_col : text_col, begin + i, begin + j);
    text_pos.x += ImGui::CalcTextSize(begin + i, begin + j).x;
    i = j;
  }
  ImGui::PopClipRect();
}

void PathInput::RenderSuggestions() {
  if (list_held_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    list_held_ = false;
    refocus_ = true;
  }
  list_window_ = 0;
  if (!list_shown() ||
      (!active_ && !list_held_ && !refocus_ && refocus_frames_ == 0))
    return;

  const ImGuiStyle& style = ImGui::GetStyle();
  float row_h = ImGui::GetTextLineHeightWithSpacing();
  float pad = std::floor(style.WindowPadding.y * 0.5f);
  // A note in place of the rows while there are none.
  int rows = std::max(1, static_cast<int>(suggestions_.size()));
  float height = std::min(rows, kMaxVisibleRows) * row_h + pad * 2;
  // Within the pane below the field.
  float bottom = ImGui::GetCurrentWindow()->InnerClipRect.Max.y;
  height = std::min(height, bottom - field_max_.y);
  if (height < row_h + pad * 2)
    return;
  ImVec2 pos(field_min_.x, field_max_.y);
  ImVec2 size(field_max_.x - field_min_.x, height);

  // A window of its own, over the content below the field, that leaves the
  // focus with the field.
  ImVec4 bg = ImGui::GetStyleColorVec4(ImGuiCol_PopupBg);
  bg.w = 1.0f;
  ImGui::PushStyleColor(ImGuiCol_WindowBg, bg);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, pad));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, style.PopupRounding);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,
                      std::max(1.0f, style.PopupBorderSize));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
  ImGui::SetNextWindowSize(size, ImGuiCond_Always);
  ImGui::Begin("##path_suggestions", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                   ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoFocusOnAppearing |
                   ImGuiWindowFlags_NoNav);
  ImGui::PopStyleVar(3);
  ImGui::PopStyleColor();
  list_window_ = ImGui::GetCurrentWindow()->ID;

  // Hovered even while the field, which keeps the keyboard, is active.
  bool window_hovered =
      ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
  bool clicked = list_held_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
  int clicked_row = -1;
  float row_w = ImGui::GetContentRegionAvail().x;

  if (suggestions_.empty()) {
    ImGui::SetCursorPosX(style.FramePadding.x);
    ImGui::TextDisabled(scanned_ < count_() ? "Searching..."
                                            : "No matching files");
  } else {
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(suggestions_.size()), row_h);
    if (scroll_to_highlight_)
      clipper.IncludeItemByIndex(highlight_);
    ImVec2 mouse = ImGui::GetMousePos();
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++) {
        ImVec2 row_pos = ImGui::GetCursorScreenPos();
        bool hovered = window_hovered && mouse.y >= row_pos.y &&
                       mouse.y < row_pos.y + row_h &&
                       mouse.x < row_pos.x + row_w;
        RenderRow(row, row_w, row_h, hovered);
        if (hovered && clicked)
          clicked_row = row;
        if (row == highlight_ && scroll_to_highlight_) {
          ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
          scroll_to_highlight_ = false;
        }
      }
    }
  }
  ImGui::PopStyleVar();
  ImGui::End();

  // Otherwise the scrollbar, or the space around the rows, was clicked:
  // back to the field once the mouse is released.
  if (clicked_row >= 0) {
    picked_ = suggestions_[clicked_row].index;
    list_held_ = false;
    edited_ = false;
  }
}
