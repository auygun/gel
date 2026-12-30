// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/diff/diff_staging.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "gel/commands/git_diff.h"

namespace {

// Quotes |token| -- a "---"/"+++" patch line's path with its "a/" or "b/"
// prefix included -- for when it holds characters git quotes there: a double
// quote, a backslash, or a control character. Git quotes the whole prefixed
// token, and the patch parser takes such a line's path up to its end, so
// spaces and UTF-8 need no quoting. The prefix holds no character that needs
// quoting itself, so quoting the token is the same as quoting the path and
// wrapping the prefix inside the quotes.
std::string QuotePatchPath(std::string_view path) {
  if (std::none_of(path.begin(), path.end(), [](char c) {
        unsigned char u = static_cast<unsigned char>(c);
        return c == '"' || c == '\\' || u < 0x20 || u == 0x7f;
      }))
    return std::string(path);
  std::string quoted = "\"";
  for (char c : path) {
    unsigned char u = static_cast<unsigned char>(c);
    switch (c) {
      case '"':
      case '\\':
        quoted += '\\';
        quoted += c;
        break;
      case '\a':
        quoted += "\\a";
        break;
      case '\b':
        quoted += "\\b";
        break;
      case '\f':
        quoted += "\\f";
        break;
      case '\n':
        quoted += "\\n";
        break;
      case '\r':
        quoted += "\\r";
        break;
      case '\t':
        quoted += "\\t";
        break;
      case '\v':
        quoted += "\\v";
        break;
      default:
        if (u < 0x20 || u == 0x7f) {
          char buf[5];
          snprintf(buf, sizeof(buf), "\\%03o", u);
          quoted += buf;
        } else {
          quoted += c;
        }
    }
  }
  quoted += '"';
  return quoted;
}

// The old side's start line of a hunk header line, 0 if it cannot be parsed:
// "@@ -10,4 +10,4 @@ ..." gives 10. The count is left out when it is 1, and
// the section heading after the closing "@@" can hold anything.
int ParseHunkOldStart(std::string_view header) {
  std::string_view old_side =
      header.substr(0, header.find(',')).substr(header.find('-') + 1);
  std::string number(old_side.substr(0, old_side.find(' ')));
  return atoi(number.c_str());
}

// Returns the extent [start, end) of the file section containing
// |line_index|, or nothing when the section's changes cannot be staged: the
// commit message, a submodule's commit list, or a conflicted file's combined
// diff.
std::optional<std::pair<int, int>> GetStageableFileExtent(
    std::span<const std::string> content,
    std::span<const FileEntry> files,
    int line_index) {
  if (line_index < 0 || line_index >= static_cast<int>(content.size()))
    return std::nullopt;
  int file_idx = FindFileForLine(files, line_index);
  if (file_idx < 0 || file_idx >= static_cast<int>(files.size()))
    return std::nullopt;
  const FileEntry& file = files[file_idx];
  // The commit message, a submodule's commit list, and a conflicted file's
  // combined diff have no hunks "git apply" can take.
  if (file.status == FileStatus::kCommit ||
      file.status == FileStatus::kSubmodule || file.unmerged)
    return std::nullopt;
  int end = file_idx + 1 < static_cast<int>(files.size())
                ? static_cast<int>(files[file_idx + 1].start_line)
                : static_cast<int>(content.size());
  return std::make_pair(static_cast<int>(file.start_line), end);
}

// Returns the extent [start, end) of hunk |hunk_idx|: from its "@@" line to
// the first line that is not part of it (the next hunk, the next file's
// header, or a blank separator line).
std::pair<int, int> GetHunkExtentAt(std::span<const std::string> content,
                                    std::span<const HunkEntry> hunks,
                                    std::span<const FileEntry> files,
                                    int hunk_idx) {
  int start = static_cast<int>(hunks[hunk_idx].start_line);
  // A hunk starts with its "@@" header line. Untracked files are shown as
  // one synthetic hunk of their content without one, which "git apply"
  // cannot take: an empty extent rules them out.
  if (!content[start].starts_with("@@"))
    return {start, start};
  // The hunk runs to the line before the next hunk, the next file's header,
  // or the first line that is not part of it (a blank separator).
  int end = start + 1;
  int limit = static_cast<int>(content.size());
  if (hunk_idx + 1 < static_cast<int>(hunks.size()))
    limit = std::min(limit, static_cast<int>(hunks[hunk_idx + 1].start_line));
  int file_idx = FindFileForLine(files, start);
  if (file_idx >= 0 && file_idx + 1 < static_cast<int>(files.size()))
    limit = std::min(limit, static_cast<int>(files[file_idx + 1].start_line));
  for (; end < limit && end < static_cast<int>(content.size()); end++) {
    char c = content[end].empty() ? '\0' : content[end][0];
    if (c != ' ' && c != '+' && c != '-' && c != '\\')
      break;
  }
  return {start, end};
}

// Returns the extent [start, end) of the hunk covering |line_index|, its
// "@@" line included, or nothing when the line is not in a normal diff hunk
// of a stageable file.
std::optional<std::pair<int, int>> GetHunkExtent(
    std::span<const std::string> content,
    std::span<const HunkEntry> hunks,
    std::span<const FileEntry> files,
    int line_index) {
  int hunk_idx = FindHunkForLine(hunks, line_index);
  // Only a normal diff hunk: a combined diff's has a prefix column per
  // parent, and "git apply" does not take it.
  if (hunk_idx < 0 || hunks[hunk_idx].at_count != 2)
    return std::nullopt;
  auto extent = GetHunkExtentAt(content, hunks, files, hunk_idx);
  if (line_index < extent.first || line_index >= extent.second)
    return std::nullopt;
  return extent;
}

// Appends the patch's file header for file |file_idx|: the raw lines between
// its file header and the first hunk (mode, rename and index lines), plus
// the "---"/"+++" lines the content drops. The "diff --git" line itself is
// left out: "git apply" takes the file names from the "---"/"+++" lines.
void AppendStageFileHeader(std::span<const std::string> content,
                           std::span<const FileEntry> files,
                           int file_idx,
                           std::string& patch) {
  const FileEntry& file = files[file_idx];
  int start = static_cast<int>(file.start_line);
  // The raw lines between the file header and the first hunk: the mode,
  // rename and index lines, in the order git emitted them.
  int limit = static_cast<int>(content.size());
  if (file_idx + 1 < static_cast<int>(files.size()))
    limit = static_cast<int>(files[file_idx + 1].start_line);
  int end = start + 1;
  while (end < limit && !content[end].starts_with("@@"))
    end++;
  for (int i = start + 1; i < end; i++) {
    patch += content[i];
    patch += '\n';
  }
  // The "---"/"+++" lines the content drops, from the entry's paths. A
  // deleted or added file's missing side is /dev/null. The "a/"/"b/" prefix
  // goes inside the quotes: git quotes the whole token, and "git apply"
  // looks the unquoted name up in the index.
  std::string old_path = !file.old_path.empty() ? file.old_path : file.path;
  patch += "--- ";
  patch += file.status == FileStatus::kAdded ? "/dev/null"
                                             : QuotePatchPath("a/" + old_path);
  patch += "\n+++ ";
  patch += file.status == FileStatus::kDeleted
               ? "/dev/null"
               : QuotePatchPath("b/" + file.path);
  patch += '\n';
}

// Whether git-gui unstages hunks and lines of file |file_idx|: only plain
// modifications. An added, deleted, renamed or copied file is unstaged as a
// whole through the file list's unstage, not piece by piece, so the unstage
// items are left out for those.
bool IsUnstageableFile(std::span<const FileEntry> files, int file_idx) {
  return file_idx >= 0 && file_idx < static_cast<int>(files.size()) &&
         files[file_idx].status == FileStatus::kModified;
}

// Builds the patch git-gui's apply_or_revert_range_or_line assembles for the
// lines |first|..|last| of the shown diff, walking the hunks the range
// touches. |to_context| is the sign of the change lines that, left out of the
// range, turn into context: '-' when staging, so a deletion's deferred
// context lands after a following "+" block and the two halves of a
// replacement can be staged in turn, and '+' when unstaging, where the
// context line is emitted in place and git-gui leaves the "-" lines alone.
// Each hunk's header recounts its old and new line counts over the lines kept,
// using the hunk's original old start for both sides, as git-gui does: "git
// apply" locates the hunk by its context, not by these numbers. An empty patch
// means the range holds no change to stage or unstage.
std::string BuildRangePatch(std::span<const std::string> content,
                            std::span<const FileEntry> files,
                            std::span<const HunkEntry> hunks,
                            int first,
                            int last,
                            char to_context) {
  if (first < 0 || first >= static_cast<int>(content.size()))
    return {};
  if (last < first || last >= static_cast<int>(content.size()))
    return {};

  // The hunks stay within the file the range starts in.
  auto file_extent = GetStageableFileExtent(content, files, first);
  if (!file_extent)
    return {};
  int file_idx = FindFileForLine(files, first);

  std::string patch;
  bool header_appended = false;
  bool any_change = false;
  for (int h = FindHunkForLine(hunks, first);
       h >= 0 && h < static_cast<int>(hunks.size()); h++) {
    int start = static_cast<int>(hunks[h].start_line);
    if (start > last)
      break;
    if (start < file_extent->first)
      continue;  // A hunk of the file before the range's.
    if (start >= file_extent->second)
      break;  // The next file's hunks.
    if (hunks[h].at_count != 2)
      continue;
    auto extent = GetHunkExtentAt(content, hunks, files, h);
    if (first >= extent.second)
      continue;

    // The selection's part of the hunk, past its "@@" line.
    int sel_hunk_first = std::max(first, start + 1);
    int sel_hunk_last = std::min(last, extent.second - 1);

    std::string body;
    // A change line outside the selection that becomes context is deferred
    // while staging (to_context == '-'), so that it lands after a "+" block
    // following it: git-gui's asymmetry that lets a "-" line and the "+" line
    // replacing it be staged as one change. While unstaging (to_context ==
    // '+') the context line is emitted in place instead.
    std::string pre_context;
    int old_count = 0, new_count = 0;
    for (int i = start + 1; i < extent.second; i++) {
      const std::string& line = content[i];
      bool in_selection = i >= sel_hunk_first && i <= sel_hunk_last;
      char sign = line.empty() ? '\0' : line[0];
      if (in_selection && (sign == '-' || sign == '+')) {
        any_change = true;
        if (sign == '-') {
          old_count++;
          body += pre_context;
          pre_context.clear();
        } else {
          new_count++;
        }
        body += line;
        body += '\n';
      } else if (sign != '-' && sign != '+') {
        // A context line, or a "\ No newline" marker, which counts towards
        // neither side.
        body += pre_context;
        pre_context.clear();
        body += line;
        body += '\n';
        if (!line.starts_with("\\ ")) {
          old_count++;
          new_count++;
        }
      } else if (sign == to_context) {
        // A change line outside the selection, in the direction that becomes
        // context.
        if (sign == '-') {
          pre_context += ' ';
          pre_context.append(line, 1, std::string::npos);
          pre_context += '\n';
        } else {
          body += ' ';
          body.append(line, 1, std::string::npos);
          body += '\n';
        }
        old_count++;
        new_count++;
      } else {
        // A change line outside the selection in the opposite direction: left
        // out of the patch.
        body += pre_context;
        pre_context.clear();
      }
    }
    body += pre_context;
    if (old_count == 0 && new_count == 0)
      continue;
    if (!header_appended) {
      AppendStageFileHeader(content, files, file_idx, patch);
      header_appended = true;
    }
    // The hunk header's old start line, for both sides of the new header, as
    // git-gui does.
    int old_start = ParseHunkOldStart(content[start]);
    patch += "@@ -" + std::to_string(old_start) + "," +
             std::to_string(old_count) + " +" + std::to_string(old_start) +
             "," + std::to_string(new_count) + " @@\n";
    patch += body;
  }
  // Nothing but context lines selected: the patch would stage nothing.
  if (!any_change)
    return {};
  return patch;
}

}  // namespace

std::string BuildStageHunkPatch(const GitDiff& git_diff, int click_line) {
  auto content = git_diff.GetDiffContent();
  auto files = git_diff.GetFileList();
  auto hunks = git_diff.GetHunkEntries();
  if (click_line < 0 || click_line >= static_cast<int>(content.size()))
    return {};

  auto hunk = GetHunkExtent(content, hunks, files, click_line);
  if (!hunk || !GetStageableFileExtent(content, files, click_line))
    return {};
  std::string patch;
  AppendStageFileHeader(content, files, FindFileForLine(files, click_line),
                        patch);
  for (int i = hunk->first; i < hunk->second; i++) {
    patch += content[i];
    patch += '\n';
  }
  return patch;
}

std::string BuildStageLinesPatch(const GitDiff& git_diff, int first, int last) {
  return BuildRangePatch(git_diff.GetDiffContent(), git_diff.GetFileList(),
                         git_diff.GetHunkEntries(), first, last, '-');
}

std::string BuildUnstageHunkPatch(const GitDiff& git_diff, int click_line) {
  auto content = git_diff.GetDiffContent();
  auto files = git_diff.GetFileList();
  if (click_line < 0 || click_line >= static_cast<int>(content.size()))
    return {};
  if (!IsUnstageableFile(files, FindFileForLine(files, click_line)))
    return {};
  // The patch is the whole hunk, as staging builds it; the caller runs it
  // through "git apply --cached --reverse".
  return BuildStageHunkPatch(git_diff, click_line);
}

std::string BuildUnstageLinesPatch(const GitDiff& git_diff,
                                   int first,
                                   int last) {
  auto content = git_diff.GetDiffContent();
  auto files = git_diff.GetFileList();
  if (first < 0 || first >= static_cast<int>(content.size()))
    return {};
  if (last < first || last >= static_cast<int>(content.size()))
    return {};
  if (!IsUnstageableFile(files, FindFileForLine(files, first)))
    return {};
  return BuildRangePatch(content, files, git_diff.GetHunkEntries(), first, last,
                         '+');
}
