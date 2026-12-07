// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_MODULES_LINKS_H
#define GEL_UI_MODULES_LINKS_H

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The byte range [start, end) of a link in a line of text.
struct LinkRange {
  int start;
  int end;
};

// Finds the http:// and https:// URLs in |text|, sorted by position. Trailing
// punctuation that commonly follows a URL in prose is left out.
std::vector<LinkRange> FindUrls(std::string_view text);

// Returns the URL in |text| containing the byte |offset|, if any.
std::optional<std::string> FindUrlAt(std::string_view text, int offset);

// Opens |url| in the default browser.
void OpenUrl(const std::string& url);

// Renders |text| as a single line in the current text color, with |links|
// (sorted and not overlapping) drawn underlined in the link color, and a hand
// cursor while the mouse is over one.
void RenderTextWithLinks(std::string_view text,
                         std::span<const LinkRange> links);

#endif  // GEL_UI_MODULES_LINKS_H
