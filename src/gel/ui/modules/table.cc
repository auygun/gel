// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/modules/table.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

#include "third_party/imgui/imgui/imgui_internal.h"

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

// The exact scroll position |scroll_y| stands for. ImGui keeps it in a float,
// which can't hold every row boundary past 2^24 pixels: past 2^25, floats are 4
// apart, so with 18 pixel rows every other boundary falls between two, and the
// scroll lands on the nearest float instead. That is the row boundary it is the
// nearest float to, or |scroll_y| itself when it is off a boundary (e.g. at the
// bottom, or while the scrollbar is dragged).
double ExactScrollY(float scroll_y, float row_height) {
  double boundary = std::round(static_cast<double>(scroll_y) /
                               static_cast<double>(row_height)) *
                    static_cast<double>(row_height);
  return static_cast<float>(boundary) == scroll_y
             ? boundary
             : static_cast<double>(scroll_y);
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

// The number of whole rows that fit in the current window, at least one.
int RowsPerView(float row_height) {
  return std::max(1, static_cast<int>(ImGui::GetWindowHeight() / row_height));
}

constexpr char kTableId[] = "table_scrolly";

}  // namespace

Table::Table(Delegate& delegate) : delegate_(delegate) {}

bool Table::Update(ImVec2 size,
                   ImGuiChildFlags child_flags,
                   int row_count,
                   int column_count,
                   std::string_view status) {
  bool reset_scroll_pos = reset_scroll_pos_;
  reset_scroll_pos_ = false;
  if (reset_scroll_pos)
    center_row_ = -1;

  ImGui::PushID(this);
  // Compact table styling: zero window padding so the table's scrollbar sits
  // flush against the right edge, then indent to keep left padding.
  ImVec2 default_window_padding = ImGui::GetStyle().WindowPadding;
  float left_padding = 1.0f + default_window_padding.x / 2.0f;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  bool visible = ImGui::BeginChild("table", size, child_flags);
  if (visible) {
    size_ = ImGui::GetWindowSize();
    RowContext ctx;
    ctx.window_padding = default_window_padding;
    ctx.item_spacing = ImGui::GetStyle().ItemSpacing;
    ctx.cell_padding = ImGui::GetStyle().CellPadding;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0, 0));
    ImGui::Indent(left_padding);
    // Row height must be >= text height, so the table doesn't expand rows
    // beyond the clipper's item height, and a whole number of pixels, so that
    // every row lands on the same pixel offset.
    row_height_ = std::ceil(ImGui::GetTextLineHeight() + 2.0f);
    ctx.height = row_height_;
    // Leave room below the last row. The child's border clips the bottom pixel
    // of the table's scrolling window, and cells may draw a little past their
    // row (the commit history's labels do), which scrolled to the bottom would
    // otherwise be cut off.
    float bottom_margin = std::ceil(row_height_ * 0.2f);
    // Give the table's scrolling window an exact content height. Measured by
    // ImGui, it comes from float screen positions that lose precision past
    // 2^24 pixels and depend on the scroll offset, so with huge row counts it
    // changes by a few pixels as the scroll does. That moves the scroll limit,
    // which moves the scroll, every frame, so the list never comes to rest at
    // the bottom. Round up so the last row stays reachable.
    float content_height;
    {
      bool extra_row = !status.empty();
      double height = static_cast<double>(row_count_ + (extra_row ? 1 : 0)) *
                          static_cast<double>(row_height_) +
                      bottom_margin;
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
    int track_page = HandleTrackClick();
    if (ImGui::BeginTable(kTableId, column_count,
                          ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY |
                              ImGuiTableFlags_NoSavedSettings |
                              ImGuiTableFlags_BordersInnerV |
                              ImGuiTableFlags_PadOuterX,
                          ImVec2(-right_padding, 0.0f))) {
      for (int c = 0; c < column_count; c++) {
        float w =
            column_weights_ && c < static_cast<int>(column_weights_->size())
                ? (*column_weights_)[c]
                : 0.0f;
        ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthStretch, w);
      }

      if (!reset_scroll_pos) {
        UpdateScroll(track_page);
      } else {
        ImGui::SetScrollY(0);
        wheel_owned_ = false;
        wheel_rows_ = 0.0f;
      }

      // GetWindowScrollbarID() can't be used here because BeginTable() pushes
      // an override ID onto the inner window's ID stack, changing the seed used
      // by GetID(). Compute the scrollbar ID directly with the window's base ID
      // to match what Scrollbar() uses during Begin().
      ImGuiWindow* inner_window = ImGui::GetCurrentTable()->InnerWindow;
      ImGuiID scrollbar_id = ImHashStr("#SCROLLY", 0, inner_window->ID);
      bool scrollbar_active = ImGui::GetActiveID() == scrollbar_id;
      if (scrollbar_active) {
        center_row_ = -1;
        delegate_.OnUserScroll();
      }

      if (!reset_scroll_pos)
        delegate_.UpdateScrollTarget();

      // Scroll a row asked for with CenterOnRow() to the middle of the view.
      if (center_row_ >= 0) {
        double row_top = static_cast<double>(center_row_) * row_height_;
        double scroll_y = ExactScrollY(ImGui::GetScrollY(), row_height_);
        float window_h = ImGui::GetWindowHeight();
        if (row_top < scroll_y || row_top + row_height_ > scroll_y + window_h) {
          double target =
              std::max(0.0, row_top - (window_h - row_height_) * 0.5);
          ImGui::SetScrollY(static_cast<float>(target));
        }
        center_row_ = -1;
      }

      if (!reset_scroll_pos)
        UpdateDragAutoscroll();

      // Freeze the row count while the scrollbar is held. Inserting new rows
      // mid-drag causes the scroll position to jump because the scrollbar
      // ratio changes. Always clamp to the actual count to avoid out-of-bounds
      // access when the content is cleared.
      if (!scrollbar_active)
        row_count_ = row_count;
      else
        row_count_ = std::min(row_count_, row_count);

      int prev_selected_row = delegate_.GetSelectedRow();

      // Skip keyboard handling entirely when a modal popup is open so the
      // modal captures all keyboard input.
      if (row_count_ > 0 && !ImGui::GetTopMostPopupModal() &&
          ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
        HandleKeyboard();
      }

      // Keyboard navigation sets scroll_to_row_ to keep the selected row
      // visible. SetScrollY is clamped by the previous frame's content size,
      // so retry each frame while rows are streaming in.
      bool scrolling_to_row = false;
      if (scroll_to_row_ >= 0 && !reset_scroll_pos) {
        if (scrollbar_active)
          scroll_to_row_ = -1;
        else
          scrolling_to_row = ApplyScrollToRow();
      }

      // A scroll set now takes effect on the next frame, when the table's
      // window begins. Until then, keep the highlight on the row it was on,
      // so that it doesn't step onto the newly selected row and then move
      // back with the list as it scrolls.
      int highlight_row = delegate_.GetSelectedRow();
      if (scrolling_to_row && prev_selected_row >= 0)
        highlight_row = prev_selected_row;

      float scroll_y = ImGui::GetScrollY();
      double exact_scroll_y = ExactScrollY(scroll_y, row_height_);
      first_visible_row_ = static_cast<int>(exact_scroll_y / row_height_);
      last_visible_row_ =
          first_visible_row_ +
          static_cast<int>(ImGui::GetWindowHeight() / row_height_) + 1;

      // The window lays out its content from the float scroll position, so
      // when that misses the row boundary (see ExactScrollY()) the rows land
      // a few pixels off it, back and forth as the list scrolls row by row.
      // The clipper places the rows with the precision the window's cursor
      // lost added back. Add the scroll position's loss to it too.
      float cursor_lossyness = inner_window->DC.CursorStartPosLossyness.y;
      inner_window->DC.CursorStartPosLossyness.y =
          static_cast<float>(static_cast<double>(cursor_lossyness) +
                             (static_cast<double>(scroll_y) - exact_scroll_y));

      ImGuiListClipper clipper;
      clipper.Begin(row_count_, row_height_);
      while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
          ImGui::PushID(row);
          ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height_);
          // An invisible selectable spanning all columns provides row
          // selection and highlighting. The cursor is restored so the cells
          // render on top of it.
          ImGui::TableSetColumnIndex(0);
          ctx.row = row;
          ctx.pos = ImGui::GetCursorScreenPos();
          ctx.highlighted = highlight_row == row;
          if (ImGui::Selectable("##row", ctx.highlighted,
                                ImGuiSelectableFlags_SpanAllColumns |
                                    ImGuiSelectableFlags_AllowOverlap,
                                ImVec2(0, row_height_))) {
            delegate_.OnRowSelected(row, true);
          }
          delegate_.RenderRow(ctx);
          ImGui::PopID();
        }
      }

      if (!status.empty()) {
        ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height_);
        ImGui::TableSetColumnIndex(0);
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::TextUnformatted(status.data(), status.data() + status.size());
        ImGui::PopStyleColor();
      }
      inner_window->DC.CursorStartPosLossyness.y = cursor_lossyness;

      // Track current column stretch weights after layout is computed.
      if (column_weights_) {
        ImGuiTable* table = ImGui::GetCurrentTable();
        column_weights_->resize(column_count);
        for (int c = 0; c < column_count; c++)
          (*column_weights_)[c] = table->Columns[c].StretchWeight;
      }
      ImGui::EndTable();
    }
    ImGui::Unindent(left_padding);
    ImGui::PopStyleVar(2);
  }
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::PopID();
  return visible;
}

int Table::HandleTrackClick() {
  // A click on the scrollbar's track, above or below the grab, scrolls a page
  // at a time. ImGui pages by the view height, which is generally not a whole
  // number of rows, and does so as the table's window begins, so the list
  // would show off a row boundary for a frame before the snap in
  // UpdateScroll() pulled it back, making it wobble. Take the click from ImGui
  // before then and page by whole rows instead. Like ImGui, keep paging while
  // the button is held, until the grab reaches the mouse. Shift+click, which
  // jumps to the clicked spot, is left to ImGui, as is dragging the grab.
  ImGuiTable* table = ImGui::TableFindByID(ImGui::GetID(kTableId));
  ImGuiWindow* inner = table ? table->InnerWindow : nullptr;
  const ImGuiContext& g = *ImGui::GetCurrentContext();
  if (!inner || !inner->WasActive || !g.IO.MouseDown[ImGuiMouseButton_Left]) {
    track_paging_ = 0;
    return 0;
  }
  ImGuiID track_id = ImGui::GetID("##table_track");
  int side = ScrollbarTrackSide(inner);
  if (track_paging_ == 0 && side != 0 && g.IO.ConfigScrollbarScrollByPage &&
      !g.IO.KeyShift && g.ActiveId == 0 && g.HoveredWindow == inner &&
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
    // Scrolling by hand drops pending scrolls, as grabbing the scrollbar
    // does.
    CancelScroll();
    delegate_.OnUserScroll();
    return track_paging_;
  }
  return 0;
}

void Table::UpdateScroll(int track_page) {
  // Snap the scroll position to the nearest row boundary. With very large row
  // counts (>1M) the product row*height exceeds 2^24 and consecutive float
  // values differ by ±2, so the sub-pixel offset of the first visible row
  // shifts erratically, making row heights appear uneven. Snapping to a row
  // boundary (computed in double) keeps the first row aligned to the window
  // top on every frame. This must run before keyboard/programmatic scroll so
  // those can override the target.
  float scroll_y = ImGui::GetScrollY();
  float max_scroll = ImGui::GetScrollMaxY();
  double d = std::round((double)scroll_y / (double)row_height_);
  float snapped = (float)(d * (double)row_height_);
  // When already at the bottom or when the snapped value would exceed max,
  // stay at max. GetScrollMaxY() is generally not row-aligned, so normal
  // snapping would pull the scroll away from the bottom every frame, causing
  // a visible flicker when the user tries to scroll past the end.
  if (scroll_y >= max_scroll || snapped > max_scroll)
    snapped = max_scroll;
  ImGui::SetScrollY(snapped);

  // Scroll by whole rows on the mouse wheel. ImGui scrolls by a fraction of
  // the wheel input, and on Linux wheels and touchpads report small fractional
  // amounts many times per notch. Each of those would land on a fractional row
  // for a frame before the snap above pulled it back, making the list wobble.
  // Instead, take the wheel from ImGui and add up the input until it makes a
  // whole row. Like ImGui, a unit of wheel input moves five rows (at most two
  // thirds of the view), and Ctrl or Shift (horizontal) leaves the list alone.
  if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
    ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetID("##table_wheel"));
    const ImGuiIO& io = ImGui::GetIO();
    float wheel = io.MouseWheel;
    // ImGui already scrolled on the first hovered frame, before the wheel was
    // taken from it.
    if (!wheel_owned_ || io.KeyCtrl || io.MouseWheelRequestAxisSwap)
      wheel = 0.0f;
    float window_rows = ImGui::GetWindowHeight() / row_height_;
    float rows_per_unit =
        std::max(1.0f, std::min(5.0f, std::floor(window_rows * 0.67f)));
    if (wheel != 0.0f) {
      // Drop what is left over from scrolling the other way.
      if ((wheel > 0.0f) != (wheel_rows_ > 0.0f))
        wheel_rows_ = 0.0f;
      wheel_rows_ += wheel * rows_per_unit;
      // Whole notches are scaled by inexact factors (e.g. 0.6f * 5), so allow
      // for a tiny shortfall when taking the whole rows out.
      float rows =
          std::trunc(wheel_rows_ + (wheel_rows_ > 0.0f ? 1e-3f : -1e-3f));
      if (rows != 0.0f) {
        wheel_rows_ -= rows;
        // Wheel up (positive) scrolls toward the top.
        ImGui::SetScrollY(
            ScrollByRows(snapped, max_scroll, row_height_, -rows));
      }
    }
    wheel_owned_ = true;
  } else {
    wheel_owned_ = false;
    wheel_rows_ = 0.0f;
  }

  // A page from a click on the scrollbar's track, see HandleTrackClick().
  if (track_page != 0) {
    ImGui::SetScrollY(ScrollByRows(snapped, max_scroll, row_height_,
                                   track_page * RowsPerView(row_height_)));
  }
}

void Table::UpdateDragAutoscroll() {
  // Autoscroll while dragging near the top or bottom edge of the table, faster
  // the closer to (or further past) the edge the mouse is.
  float delta = 0.0f;
  const ImGuiPayload* payload = ImGui::GetDragDropPayload();
  if (payload && delegate_.AutoscrollsDuringDrag(*payload)) {
    ImVec2 mouse = ImGui::GetMousePos();
    ImVec2 win_pos = ImGui::GetWindowPos();
    float win_w = ImGui::GetWindowWidth();
    float win_h = ImGui::GetWindowHeight();
    float edge = std::min(row_height_ * 2.0f, win_h * 0.25f);
    if (edge > 0.0f && mouse.x >= win_pos.x && mouse.x < win_pos.x + win_w) {
      float from_top = mouse.y - win_pos.y;
      float from_bottom = win_pos.y + win_h - mouse.y;
      // Depth into the edge zone, in multiples of |edge|. Capped so dragging
      // far outside the table doesn't scroll absurdly fast.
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
      delta = dir * depth * kRowsPerSecondAtEdge * row_height_ *
              ImGui::GetIO().DeltaTime;
    }
  }
  if (delta == 0.0f) {
    autoscroll_remainder_ = 0.0f;
    return;
  }
  // The scroll position is snapped to whole rows each frame, so accumulate
  // fractional amounts and scroll by whole rows.
  autoscroll_remainder_ += delta;
  float rows = std::trunc(autoscroll_remainder_ / row_height_);
  if (rows != 0.0f) {
    autoscroll_remainder_ -= rows * row_height_;
    ImGui::SetScrollY(ScrollByRows(ImGui::GetScrollY(), ImGui::GetScrollMaxY(),
                                   row_height_, rows));
  }
}

void Table::HandleKeyboard() {
  // Home/End/Left/Right are skipped when a text input has focus so the input
  // field can handle them.
  bool ctrl = ImGui::GetIO().KeyCtrl;
  bool shift = ImGui::GetIO().KeyShift;
  bool text_input = ImGui::GetIO().WantTextInput;
  // A page is one row short of the view, keeping a row of the last one.
  int page = std::max(1, RowsPerView(row_height_) - 1);

  // Ctrl+navigation keys: scroll without changing selection.
  if (ctrl && (ImGui::IsKeyPressed(ImGuiKey_UpArrow) ||
               ImGui::IsKeyPressed(ImGuiKey_DownArrow) ||
               ImGui::IsKeyPressed(ImGuiKey_PageUp) ||
               ImGui::IsKeyPressed(ImGuiKey_PageDown) ||
               (!text_input && (ImGui::IsKeyPressed(ImGuiKey_Home) ||
                                ImGui::IsKeyPressed(ImGuiKey_End))))) {
    // Scrolling by hand drops a pending scroll to the selected row, which
    // would otherwise override it.
    scroll_to_row_ = -1;
    float scroll_y = ImGui::GetScrollY();
    float max_scroll = ImGui::GetScrollMaxY();
    if (ImGui::IsKeyPressed(ImGuiKey_Home)) {
      ImGui::SetScrollY(0);
    } else if (ImGui::IsKeyPressed(ImGuiKey_End)) {
      ImGui::SetScrollY(max_scroll);
    } else {
      // Scroll by whole rows, as the snap would round anything else to the
      // nearest row on the next frame, making the list jump. A page is the
      // step PageUp / PageDown move the selection.
      int rows = 1;
      if (ImGui::IsKeyPressed(ImGuiKey_PageUp) ||
          ImGui::IsKeyPressed(ImGuiKey_PageDown))
        rows = page;
      if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) ||
          ImGui::IsKeyPressed(ImGuiKey_PageUp))
        rows = -rows;
      ImGui::SetScrollY(ScrollByRows(scroll_y, max_scroll, row_height_, rows));
    }
  }

  int selected = std::max(0, delegate_.GetSelectedRow());
  int new_row = -1;
  if (!ctrl && !text_input && ImGui::IsKeyPressed(ImGuiKey_Home)) {
    new_row = 0;
  } else if (!ctrl && !text_input && ImGui::IsKeyPressed(ImGuiKey_End)) {
    new_row = row_count_ - 1;
  } else if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_PageUp)) {
    new_row = std::max(0, selected - page);
  } else if (!ctrl && !shift && IsUnownedKeyPressed(ImGuiKey_UpArrow)) {
    new_row = std::max(0, selected - 1);
  } else if (!ctrl && !shift && IsUnownedKeyPressed(ImGuiKey_DownArrow)) {
    new_row = std::min(row_count_ - 1, selected + 1);
  } else if (!ctrl && ImGui::IsKeyPressed(ImGuiKey_PageDown)) {
    new_row = std::min(row_count_ - 1, selected + page);
  }

  // Bring the selected row into view even when the key doesn't move the
  // selection, e.g. Home with the first row already selected after scrolling
  // it away with Ctrl+Down.
  if (new_row >= 0) {
    if (new_row != delegate_.GetSelectedRow())
      delegate_.OnRowSelected(new_row, false);
    scroll_to_row_ = delegate_.GetSelectedRow();
  }

  if (!ctrl && !text_input) {
    int direction = 0;
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
      direction = -1;
    else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow))
      direction = 1;
    if (direction != 0 && delegate_.OnLeftRightKey(direction))
      scroll_to_row_ = delegate_.GetSelectedRow();
  }
}

bool Table::ApplyScrollToRow() {
  double scroll_y = ExactScrollY(ImGui::GetScrollY(), row_height_);
  float window_h = ImGui::GetWindowHeight();
  // Keep a row of context visible beyond the selected one, as gitk does, so
  // the next row is in view before moving onto it. Drop it when the view is
  // too short to show it on both sides. Below the selected row, the row cut
  // off at the bottom of the view counts, as long as at least half of it
  // shows.
  int margin = window_h >= 3.0f * row_height_ ? 1 : 0;
  int first_row = std::max(0, scroll_to_row_ - margin);
  bool context_below = margin > 0 && scroll_to_row_ < row_count_ - 1;
  // How far down the view must reach.
  double bottom = static_cast<double>(scroll_to_row_ + 1) * row_height_ +
                  (context_below ? 0.5 * row_height_ : 0.0);
  double target = static_cast<double>(first_row) * row_height_;
  if (target < scroll_y) {
    ImGui::SetScrollY(static_cast<float>(target));
    return true;
  }
  if (bottom - (scroll_y + window_h) <= 1e-4 * row_height_) {
    scroll_to_row_ = -1;
    return false;
  }
  float max_scroll = ImGui::GetScrollMaxY();
  if (ImGui::GetScrollY() >= max_scroll) {
    scroll_to_row_ = -1;  // Already at bottom, can't go further.
    return false;
  }
  if (scroll_to_row_ >= row_count_ - 1) {
    ImGui::SetScrollY(max_scroll);
    return true;
  }
  // Bring |bottom| into view, rounded up to a row boundary. The window height
  // is generally not a whole number of rows, and the snap would round an
  // unaligned target to the nearest row on the next frame, making the list
  // jump. The tolerance matches the check above, so the target passes it.
  double top_row = std::ceil((bottom - window_h) / row_height_ - 1e-4);
  double aligned = top_row * static_cast<double>(row_height_);
  ImGui::SetScrollY(
      static_cast<float>(std::min(aligned, static_cast<double>(max_scroll))));
  return true;
}
