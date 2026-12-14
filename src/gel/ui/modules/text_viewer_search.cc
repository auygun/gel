// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/modules/text_viewer_search.h"

#include <algorithm>

#include "third_party/kaliber/base/timer.h"

TextViewerSearch::TextViewerSearch() = default;

TextViewerSearch::~TextViewerSearch() = default;

bool TextViewerSearch::Update(const std::string& term,
                              base::MatchOptions options,
                              std::span<const std::string> content) {
  base::SearchTerm new_term(term, options);
  int line_count = static_cast<int>(content.size());

  if (new_term != term_) {
    term_ = std::move(new_term);
    matches_.clear();
    current_ = -1;
    settle_frames_ = 0;
    search_progress_ = 0;
    last_count_ = line_count;
    search_complete_ = term_.empty();
    pending_ = false;
  } else if (!term_.empty() && line_count != last_count_) {
    if (last_count_ < 0 || line_count < last_count_) {
      // Content changed entirely, or lines were removed (e.g. a cleared
      // console) without a Reset(), which would leave matches on lines that
      // no longer exist. Full rebuild.
      matches_.clear();
      current_ = -1;
      search_progress_ = 0;
      search_complete_ = false;
      settle_frames_ = 0;
      pending_ = false;
    } else if (line_count > last_count_) {
      // New lines streamed in. Resume searching from where we left off.
      search_progress_ = std::min(search_progress_, last_count_);
      search_complete_ = false;
      settle_frames_ = 0;
    }
    last_count_ = line_count;
  }

  // Process a chunk of lines within a time budget.
  if (!search_complete_) {
    base::ElapsedTimer timer;
    constexpr double kBudgetSeconds = 0.008;
    int i = search_progress_;

    while (i < line_count) {
      base::ForEachMatch(content[i], term_, buf_, [&](size_t pos) {
        matches_.push_back({i, static_cast<int>(pos)});
      });
      i++;

      // Check time budget every 1024 lines to amortize the clock call.
      if ((i & 1023) == 0 && timer.Elapsed() >= kBudgetSeconds)
        break;
    }

    search_progress_ = i;
    if (i >= line_count) {
      // All known lines searched. Wait a few frames for more lines to stream
      // in before reporting complete, to avoid the "+" indicator blinking.
      constexpr int kSettleFrames = 30;
      settle_frames_++;
      if (settle_frames_ >= kSettleFrames)
        search_complete_ = true;
    }
  }

  ResolvePending();
  return !search_complete_;
}

void TextViewerSearch::NavigateFrom(int line, int offset, int direction) {
  pending_ = true;
  pending_from_ = {line, offset};
  pending_direction_ = direction;
  ResolvePending();
}

void TextViewerSearch::ResolvePending() {
  if (!pending_)
    return;

  // Lines are searched in order, so the matches found so far are every match
  // in the lines before |search_progress_|, in order.
  bool searched_all = search_complete_ || search_progress_ >= last_count_;
  auto before = [](const Match& a, const Match& b) {
    return a.line < b.line || (a.line == b.line && a.offset < b.offset);
  };
  int n = static_cast<int>(matches_.size());
  int index;
  if (pending_direction_ > 0) {
    auto it = std::upper_bound(matches_.begin(), matches_.end(), pending_from_,
                               before);
    if (it != matches_.end())
      index = static_cast<int>(it - matches_.begin());
    else if (searched_all)
      index = n > 0 ? 0 : -1;  // Wrap around to the first match.
    else
      return;
  } else {
    // The matches before the anchor are all known once its line is searched.
    if (!searched_all && search_progress_ <= pending_from_.line)
      return;
    auto it = std::lower_bound(matches_.begin(), matches_.end(), pending_from_,
                               before);
    if (it != matches_.begin())
      index = static_cast<int>(it - matches_.begin()) - 1;
    else if (searched_all)
      index = n - 1;  // Wrap around to the last match.
    else
      return;
  }

  pending_ = false;
  if (index >= 0) {
    current_ = index;
    scroll_to_current_ = true;
  }
}

void TextViewerSearch::Cancel() {
  current_ = -1;
  pending_ = false;
}

void TextViewerSearch::Reset() {
  current_ = -1;
  last_count_ = -1;
  pending_ = false;
}

bool TextViewerSearch::ConsumeScrollRequest() {
  bool request = scroll_to_current_;
  scroll_to_current_ = false;
  return request;
}
