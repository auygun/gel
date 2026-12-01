// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_MODULES_TEXT_VIEWER_SEARCH_H
#define GEL_UI_MODULES_TEXT_VIEWER_SEARCH_H

#include <span>
#include <string>
#include <vector>

#include "base/text_search.h"

// Searches text content on the main thread using time-sliced processing.
// Each frame, processes a chunk of lines within a time budget so the UI stays
// responsive even for very large content. Uses a reusable string buffer to
// avoid per-line allocations in the hot loop.
class TextViewerSearch {
 public:
  struct Match {
    int line;
    int offset;
  };

  TextViewerSearch();
  ~TextViewerSearch();

  TextViewerSearch(TextViewerSearch const&) = delete;
  TextViewerSearch& operator=(TextViewerSearch const&) = delete;

  // Called each frame. Processes a chunk of search work if needed.
  // Returns true if the search is still in progress (caller should keep
  // rendering frames).
  bool Update(const std::string& term,
              base::MatchOptions options,
              std::span<const std::string> content);

  // Navigates to the first match after (|line|, |offset|) when |direction| >
  // 0, or to the last one before it otherwise, wrapping around at the ends.
  // |offset| is a byte offset into the line, -1 for its start. While the
  // search hasn't got far enough to tell, the jump waits for it; navigating
  // again, a new term or new content drops it.
  void NavigateFrom(int line, int offset, int direction);

  // Cancels the current search.
  void Cancel();

  // Resets state for new content (keeps the term for re-search).
  void Reset();

  const base::SearchTerm& term() const { return term_; }
  const std::vector<Match>& matches() const { return matches_; }
  int current() const { return current_; }
  bool search_complete() const { return search_complete_; }

  // Returns and clears the pending scroll request.
  bool ConsumeScrollRequest();

 private:
  base::SearchTerm term_;
  std::vector<Match> matches_;
  int current_ = -1;
  int search_progress_ = 0;
  int last_count_ = 0;
  bool search_complete_ = true;
  int settle_frames_ = 0;

  std::string buf_;  // Reusable fold buffer, avoids per-line allocations.
  bool scroll_to_current_ = false;

  // Jump queued by NavigateFrom(), waiting for the search to reach it.
  bool pending_ = false;
  Match pending_from_ = {};
  int pending_direction_ = 0;

  // Applies the pending jump once the matches found so far settle it.
  void ResolvePending();
};

#endif  // GEL_UI_MODULES_TEXT_VIEWER_SEARCH_H
