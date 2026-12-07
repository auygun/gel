// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/modules/links.h"

#include <algorithm>
#include <cctype>

#include "third_party/imgui/imgui/imgui.h"

std::vector<LinkRange> FindUrls(std::string_view text) {
  std::vector<LinkRange> urls;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t found =
        std::min(text.find("http://", pos), text.find("https://", pos));
    if (found == std::string_view::npos)
      break;

    size_t end = found;
    while (end < text.size()) {
      unsigned char c = static_cast<unsigned char>(text[end]);
      if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~' ||
          c == ':' || c == '/' || c == '?' || c == '#' || c == '[' ||
          c == ']' || c == '@' || c == '!' || c == '$' || c == '&' ||
          c == '\'' || c == '(' || c == ')' || c == '*' || c == '+' ||
          c == ',' || c == ';' || c == '%' || c == '=') {
        end++;
      } else {
        break;
      }
    }

    // Strip trailing punctuation that commonly follows URLs in prose.
    size_t min_end = found + 8;
    while (end > min_end) {
      char c = text[end - 1];
      if (c == '.' || c == ',' || c == ';' || c == ':' || c == '\'' ||
          c == '"' || c == '>') {
        end--;
      } else if (c == ')') {
        int open = 0, close = 0;
        for (size_t i = found; i < end; i++) {
          if (text[i] == '(')
            open++;
          else if (text[i] == ')')
            close++;
        }
        if (close > open)
          end--;
        else
          break;
      } else {
        break;
      }
    }

    if (end > min_end)
      urls.push_back({static_cast<int>(found), static_cast<int>(end)});
    pos = std::max(end, found + 1);
  }
  return urls;
}

std::optional<std::string> FindUrlAt(std::string_view text, int offset) {
  for (const LinkRange& url : FindUrls(text)) {
    if (offset >= url.start && offset < url.end)
      return std::string(text.substr(url.start, url.end - url.start));
  }
  return std::nullopt;
}

void OpenUrl(const std::string& url) {
  auto& pio = ImGui::GetPlatformIO();
  if (pio.Platform_OpenInShellFn)
    pio.Platform_OpenInShellFn(ImGui::GetCurrentContext(), url.c_str());
}

void RenderTextWithLinks(std::string_view text,
                         std::span<const LinkRange> links) {
  ImVec4 link_color = ImGui::GetStyleColorVec4(ImGuiCol_NavHighlight);
  ImU32 link_color_u32 = ImGui::ColorConvertFloat4ToU32(link_color);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const char* begin = text.data();
  int prev_end = 0;
  bool first = true;
  for (const LinkRange& link : links) {
    if (link.start > prev_end) {
      if (!first)
        ImGui::SameLine(0, 0);
      ImGui::TextUnformatted(begin + prev_end, begin + link.start);
      first = false;
    }
    if (!first)
      ImGui::SameLine(0, 0);
    ImGui::PushStyleColor(ImGuiCol_Text, link_color);
    ImVec2 pos_before = ImGui::GetCursorScreenPos();
    ImGui::TextUnformatted(begin + link.start, begin + link.end);
    ImGui::PopStyleColor();
    ImVec2 pos_after = ImGui::GetItemRectMax();
    float underline_y = pos_after.y - 1.0f;
    dl->AddLine(ImVec2(pos_before.x, underline_y),
                ImVec2(pos_after.x, underline_y), link_color_u32);
    ImVec2 mouse = ImGui::GetMousePos();
    if (mouse.x >= pos_before.x && mouse.x <= pos_after.x &&
        mouse.y >= pos_before.y && mouse.y <= pos_after.y) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    first = false;
    prev_end = link.end;
  }
  if (first || prev_end < static_cast<int>(text.size())) {
    if (!first)
      ImGui::SameLine(0, 0);
    ImGui::TextUnformatted(begin + prev_end, begin + text.size());
  }
}
