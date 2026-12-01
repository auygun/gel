// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_MODULES_MARKDOWN_RENDERER_H
#define GEL_UI_MODULES_MARKDOWN_RENDERER_H

#include <string>
#include <utility>
#include <vector>

#include "base/text_search.h"
#include "gel/ui/modules/search_bar.h"
#include "third_party/imgui/imgui/imgui.h"

// Parses a subset of markdown into renderable blocks and renders them
// using ImGui.  Supports headings, lists, code blocks, paragraphs,
// inline bold/code, and text search with match highlighting.
//
// Owns everything about searching the document it holds: the search bar, the
// matches, the Ctrl+F, F3 and Escape gestures and the case-sensitivity toggle.
// The caller places the widget and is told, through search_active(), when the
// bar has a claim on Escape.
class MarkdownRenderer {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;

    // Called when the user completes a text selection with the mouse, or
    // selects all.
    virtual void OnTextSelected(const std::string& text) = 0;
  };

  explicit MarkdownRenderer(Delegate& delegate);
  ~MarkdownRenderer();

  // Parse markdown text into renderable blocks.  Call once.
  void Parse(const char* data, size_t len);
  bool parsed() const { return parsed_; }

  // Renders the search bar, when open, above the document, which goes in a
  // scrollable child window of |size|. |id| must be unique among the siblings
  // of the window this is placed in.
  // Returns true when a link was activated (caller should set animation timer).
  bool Render(const char* id, ImVec2 size);

  // Returns true while the search bar is open. A host that also acts on
  // Escape has to defer to the bar, which closes on it.
  bool search_active() const { return search_active_; }

  // Queues a jump to the next (|direction| > 0) or previous heading, applied
  // on the next Render(). Headings are ## level.
  void ScrollToHeading(int direction) { scroll_heading_dir_ = direction; }

  // Returns true when the right-click context menu is open.
  bool context_menu_open() const { return context_menu_open_; }

  // Text geometry recorded during Render() for mouse hit-testing.
  struct TextRect {
    float x, y, w, h;
    float font_scale;
    int block;
    int char_start, char_end;
  };

 private:
  struct Block {
    enum Type { kParagraph, kHeading, kList, kCodeBlock, kEmpty };
    Type type;
    std::string text;
    int level;
    std::string search_text;
  };

  struct Match {
    int block;
    int offset;
    int length;
  };

  Delegate& delegate_;

  std::vector<Block> blocks_;
  bool parsed_ = false;

  SearchBar search_bar_;
  bool search_active_ = false;
  base::MatchOptions search_options_;
  std::vector<Match> matches_;
  int current_match_ = -1;
  int scroll_to_match_ = -1;
  // What the current matches were built from.
  base::SearchTerm last_needle_;
  // Reusable fold buffer, avoids allocating per block while searching.
  std::string match_buf_;

  // Heading positions recorded during Render() (content-space Y).
  struct HeadingPos {
    int block_index;
    float y;
  };
  std::vector<HeadingPos> heading_positions_;
  int scroll_to_block_ = -1;
  int scroll_heading_dir_ = 0;

  std::vector<TextRect> text_rects_;
  // Screen-space vertical extent of the document's view, as of the last
  // Render(), to tell which of |text_rects_| are in view.
  float view_top_ = 0;
  float view_bottom_ = 0;

  // Character-level text selection state.
  int sel_start_block_ = -1;
  int sel_start_char_ = 0;
  int sel_end_block_ = -1;
  int sel_end_char_ = 0;
  bool sel_dragging_ = false;
  // Double-click selects a word; dragging then extends by whole words while
  // keeping the anchor word selected.
  bool sel_word_mode_ = false;
  int sel_anchor_block_ = -1;
  int sel_anchor_start_ = 0;
  int sel_anchor_end_ = 0;
  bool context_menu_open_ = false;

  // Where a shortcut asked to jump from, for UpdateSearchBar(). See
  // HandleFindShortcuts().
  struct FindRequest {
    int direction = 0;  // 1 for the next match, -1 for the previous, 0 none.
    // Searches from this character of the block's search_text when >= 0,
    // otherwise from the current match.
    int block = -1;
    int offset = 0;
  };

  // The selection Ctrl+F3 last searched for.
  struct FindSelection {
    int block = -1;
    int start = 0;
    int end = 0;
    bool operator==(const FindSelection&) const = default;
  };
  FindSelection last_find_selection_;

  void UpdateSearchBar(const FindRequest& find);
  // Handles F3 / Shift+F3 and, with a selection, Ctrl+F3 / Ctrl+Shift+F3:
  // opens the bar, putting the selected text in it for the latter, and
  // returns the jump to make.
  FindRequest HandleFindShortcuts();
  void FindMatches(const base::SearchTerm& needle);
  void SetCurrentMatch(int index);
  // Moves to the next (|direction| > 0) or previous match from the current
  // one, wrapping around. Without one, to the first match from the top of the
  // view going down, or from its bottom going up.
  void StepMatch(int direction);
  // Moves to the first match after (|block|, |offset|) when |direction| > 0,
  // or the last one before it otherwise, wrapping around.
  void StepMatchFrom(int block, int offset, int direction);

  // Renders the document blocks. Expects to be inside the child window.
  bool RenderBlocks();

  // Keyboard scrolling and queued heading jumps, inside the child window.
  void UpdateScroll();
  void ScrollToNextHeading(float current_scroll_y);
  void ScrollToPrevHeading(float current_scroll_y);

  void MouseToPos(float mx, float my, int& block, int& char_offset) const;
  // Bounds of the word, whitespace run or punctuation run at |ch|.
  static std::pair<int, int> WordBounds(const std::string& text, int ch);
  void SelectAll();
  // Passes the selected text, if any, to the delegate's OnTextSelected().
  void NotifyTextSelected();
  std::string GetSelectedText() const;
};

#endif  // GEL_UI_MODULES_MARKDOWN_RENDERER_H
