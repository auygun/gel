// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_MODULES_TABLE_H
#define GEL_UI_MODULES_TABLE_H

#include <string_view>
#include <vector>

#include "third_party/imgui/imgui/imgui.h"

// A reusable ImGui widget for a scrollable list of selectable rows laid out in
// resizable columns, made to stay steady with millions of rows:
// - Only the visible rows are submitted (ImGuiListClipper), and the content
//   height is computed exactly, in double precision
// - The scroll position rests on a row boundary: the mouse wheel, clicks on
//   the scrollbar's track, the keyboard and autoscrolling during a drag all
//   move by whole rows
// - Keyboard navigation: Up / Down, PageUp / PageDown and Home / End move the
//   selection, keeping a row of context around it; with Ctrl they scroll
//   without moving it
// - The row count is frozen while the scrollbar is held, so rows streaming in
//   don't make it jump
//
// The selection belongs to the delegate, which maps rows to its own items and
// draws their cells.
class Table {
 public:
  // What the delegate needs to draw a row.
  struct RowContext {
    int row = 0;
    // The top-left corner of the row's first cell, in screen coordinates.
    // Window-local ones grow with the scroll offset and lose precision past
    // 2^24 pixels, so use screen coordinates throughout the row.
    ImVec2 pos;
    float height = 0.0f;
    // Whether the row is drawn selected.
    bool highlighted = false;
    // The table lays out its rows with zero item spacing and cell padding, in
    // a child window with zero padding. These are the style's values outside
    // of it, for cell content, popups and tooltips to use.
    ImVec2 window_padding;
    ImVec2 item_spacing;
    ImVec2 cell_padding;
  };

  class Delegate {
   public:
    virtual ~Delegate() = default;

    // Returns the selected row, or -1 if nothing is selected.
    virtual int GetSelectedRow() const = 0;

    // Asks to select |row|. |user_click| is set when the row was clicked,
    // rather than reached with the keyboard. The delegate may select another
    // row instead, e.g. to clamp it.
    virtual void OnRowSelected(int row, bool user_click) = 0;

    // Draws the cells of a row. Called with the first column current and the
    // cursor at |row.pos|, right after the row's selectable, which spans all
    // columns and is still the last item: BeginPopupContextItem() and
    // BeginDragDropTarget() apply to the whole row. Items submitted over it
    // need ImGuiSelectableFlags_AllowOverlap, which the selectable has.
    virtual void RenderRow(const RowContext& row) = 0;

    // Left (|direction| -1) or Right (1) was pressed while the table had
    // focus. Returns true if the selection moved, to scroll it into view.
    virtual bool OnLeftRightKey(int direction) { return false; }

    // Returns true if a drag carrying |payload| should autoscroll the table
    // when near its top or bottom edge.
    virtual bool AutoscrollsDuringDrag(const ImGuiPayload& payload) const {
      return false;
    }

    // The user scrolled by hand in a way that drops pending scrolls: paged
    // with a click on the scrollbar's track, or holds the scrollbar. Called
    // every frame the scrollbar is held.
    virtual void OnUserScroll() {}

    // Called each frame, unless the scroll position is being reset, once the
    // table has taken the user's scrolling and before it applies other
    // scrolls: the place to select a row and CenterOnRow() it, e.g. once it
    // appears among rows streaming in.
    virtual void UpdateScrollTarget() {}
  };

  explicit Table(Delegate& delegate);

  // Renders the table in a child window of |size| with |child_flags|: rows
  // [0, |row_count|) in |column_count| columns, followed by |status| in a row
  // of disabled text unless it is empty. Returns false if the child window is
  // hidden.
  bool Update(ImVec2 size,
              ImGuiChildFlags child_flags,
              int row_count,
              int column_count,
              std::string_view status);

  // The stretch weights of the columns, read when they are set up and written
  // back after the layout so the caller can persist them. Missing weights get
  // the default. Null (the default) leaves all columns at the default.
  void set_column_weights(std::vector<float>* weights) {
    column_weights_ = weights;
  }

  // Resets the scroll position to the top on the next Update().
  void ResetScrollPos() { reset_scroll_pos_ = true; }

  // Scrolls |row| to the middle of the view on the next Update(), unless it is
  // in view already.
  void CenterOnRow(int row) { center_row_ = row; }

  // Drops pending scrolls to a row, from the keyboard or CenterOnRow().
  void CancelScroll() {
    scroll_to_row_ = -1;
    center_row_ = -1;
  }

  // The size of the child window, as of the last Update() it was shown.
  ImVec2 size() const { return size_; }

  // The height of a row, as of the last Update().
  float row_height() const { return row_height_; }

  // The range of rows that fit in the view as of the last Update(), [first,
  // last]. Not clamped to the rows there are.
  int first_visible_row() const { return first_visible_row_; }
  int last_visible_row() const { return last_visible_row_; }

 private:
  Delegate& delegate_;
  std::vector<float>* column_weights_ = nullptr;

  ImVec2 size_{0.0f, 0.0f};
  float row_height_ = 0.0f;
  // The number of rows shown, frozen while the scrollbar is held.
  int row_count_ = 0;
  int first_visible_row_ = 0;
  int last_visible_row_ = 0;

  bool reset_scroll_pos_ = false;
  // A row to keep in view, set by keyboard navigation, or -1.
  int scroll_to_row_ = -1;
  // A row to scroll to the middle of the view, or -1. See CenterOnRow().
  int center_row_ = -1;
  // Scroll distance not yet applied while autoscrolling a drag.
  float autoscroll_remainder_ = 0.0f;
  // Whether the table had the mouse wheel when ImGui handled it this frame.
  bool wheel_owned_ = false;
  // Wheel input, in rows, not yet scrolled.
  float wheel_rows_ = 0.0f;
  // The direction of a page by page scroll from a click on the scrollbar's
  // track: -1 up, 1 down, 0 none.
  int track_paging_ = 0;

  // Handles a click on the scrollbar's track, before the table's window
  // begins. Returns the direction to page this frame: -1 up, 1 down, 0 none.
  int HandleTrackClick();
  // Snaps the scroll position to a row boundary, and scrolls by whole rows on
  // the mouse wheel and |track_page|.
  void UpdateScroll(int track_page);
  // Autoscrolls while a drag the delegate wants is near the top or bottom
  // edge.
  void UpdateDragAutoscroll();
  // Handles the navigation keys while the table has focus.
  void HandleKeyboard();
  // Applies scroll_to_row_. Returns true if it scrolled.
  bool ApplyScrollToRow();
};

#endif  // GEL_UI_MODULES_TABLE_H
