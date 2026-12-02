// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_MODULES_PATH_INPUT_H
#define GEL_UI_MODULES_PATH_INPUT_H

#include <compare>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "third_party/imgui/imgui/imgui.h"

// A field showing a path, which the user can edit to go to another one: as
// they type, a list below it suggests the paths that have every word typed,
// best first. Up / Down move through the list, Tab fills the field with the
// highlighted path, and Enter or a click picks it. Escape, or leaving the
// field, puts the shown path back.
//
// The paths come from the caller, by index, and may grow while the field is
// in use, e.g. while a listing streams in. Matching scans them a slice per
// frame, so that a huge list doesn't stall the frame.
class PathInput {
 public:
  // |count| and |path_at| give the paths to suggest. |keep_drawing| is
  // called while matching still has paths to scan, to get another frame.
  PathInput(std::function<int()> count,
            std::function<const std::string&(int)> path_at,
            std::function<void()> keep_drawing);
  ~PathInput();

  PathInput(const PathInput&) = delete;
  PathInput& operator=(const PathInput&) = delete;

  // Renders the field, |width| wide (a non-positive |width| fills the rest of
  // the line), showing |path| while it isn't being edited, or |idle_hint|
  // while that is empty. |generation| changes whenever the paths are replaced
  // rather than added to, to match them anew.
  void Render(float width,
              const std::string& path,
              const char* idle_hint,
              int generation);

  // Renders the suggestions in a window of their own, over what is below the
  // field, down to the bottom of the window the field is in. Call after
  // Render(), in the same window.
  void RenderSuggestions();

  // Focuses the field on the next Render(), selecting all of its text, as a
  // click on it does.
  void Focus() { focus_ = true; }

  // Index of the path the user picked, or -1. Call after RenderSuggestions().
  int ConsumePicked() { return std::exchange(picked_, -1); }

 private:
  // A matching path. Ordered best first.
  struct Suggestion {
    int tier = 0;    // How well it matches, see Rank().
    int length = 0;  // Then shorter paths first.
    int index = 0;   // Then in the paths' own order.
    auto operator<=>(const Suggestion&) const = default;
  };

  static int InputCallback(ImGuiInputTextCallbackData* data);

  // Starts matching the paths against |query| anew.
  void SetQuery(const char* query);
  // Matches another slice of the paths.
  void Scan();
  // How well |lower_path|, lowercased, matches the query: a tier, lower is
  // better, or -1 if it lacks a word of it.
  int Rank(const std::string& lower_path) const;
  void RenderRow(int row, float width, float height, bool hovered);
  // Moves the highlight by |delta| rows, within the list.
  void MoveHighlight(int delta);
  bool list_shown() const { return edited_ && !terms_.empty(); }

  std::function<int()> count_;
  std::function<const std::string&(int)> path_at_;
  std::function<void()> keep_drawing_;

  static constexpr int kInputSize = 4096;
  char input_[kInputSize] = {};
  // The text the query was last set from.
  std::string text_;
  bool active_ = false;
  // Whether the user changed the text since starting to edit it. The list
  // shows from then on.
  bool edited_ = false;
  // Set to focus the field again, keeping its text and cursor, after a click
  // on the list that wasn't a pick, e.g. on its scrollbar, took the focus.
  bool refocus_ = false;
  // Set by Focus().
  bool focus_ = false;
  // Frames left for the field to get the focus back: it takes a frame or
  // two, while the edit is kept.
  int refocus_frames_ = 0;
  // Whether the mouse went down on the list and is still down: the list
  // stays while the field is without focus for it.
  bool list_held_ = false;
  // The list's window, last frame, or 0 if it wasn't shown.
  ImGuiID list_window_ = 0;
  // The field's screen rectangle, to put the list below it.
  ImVec2 field_min_{0, 0};
  ImVec2 field_max_{0, 0};

  // The text matched, lowercased, as typed and split into words.
  std::string query_;
  std::vector<std::string> terms_;
  int generation_ = 0;
  // Paths matched so far.
  int scanned_ = 0;
  std::string scratch_;
  // Which bytes of the row's path match, reused from row to row.
  std::vector<bool> matched_scratch_;
  // The best matches so far, sorted.
  std::vector<Suggestion> suggestions_;
  int highlight_ = 0;
  // Whether the user moved the highlight. Until then it stays on the best
  // match, which can change as more paths are matched.
  bool highlight_moved_ = false;
  bool scroll_to_highlight_ = false;

  int picked_ = -1;
};

#endif  // GEL_UI_MODULES_PATH_INPUT_H
