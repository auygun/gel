// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_UTILS_H
#define GEL_UI_UTILS_H

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

struct ColoredLine;
struct ImDrawList;
struct ImVec2;

// Renders a ColoredLine with per-segment colors resolved via ResolveColor.
void RenderColoredLine(const ColoredLine& line);

// One command of BuildGitPathCommands(): its arguments, and what to write to
// its standard input.
struct GitPathCommand {
  std::vector<std::string> args;
  std::string stdin_data;
};

// The commands that run "git <cmd> <flags...>" on |paths|, as literal
// pathspecs. Run them in order, as one chain. A selection can hold as many
// paths as the working tree has changes, more than fit on one command line.
// With |from_file| (the command takes --pathspec-from-file, which git clean
// doesn't) and git 2.26 or later, it is one command that reads the paths
// from its standard input. Otherwise the paths are split among commands
// whose command lines stay under the platform's limit: exec()'s, or
// CreateProcess()'s 32767 characters.
std::vector<GitPathCommand> BuildGitPathCommands(
    const char* cmd,
    const std::vector<std::string>& paths,
    const std::vector<std::string>& flags = {},
    bool from_file = true);

// Reads git's saved commit message files from |git_dir|, MERGE_MSG first and
// then SQUASH_MSG, and returns their contents, or an empty string when there
// are none. Used to prefill a commit message mid-merge or mid-squash.
std::string FetchSavedCommitMessage(const std::filesystem::path& git_dir);

// Middle-click paste of the primary selection (Linux convention) into an
// InputText. Call immediately after ImGui::InputText(). Use it on its own where
// the right-click menu of InputTextContextMenu() would get in the way, e.g. in
// a popup menu.
void InputTextPrimaryPaste(char* buf, size_t buf_size);

// Right-click context menu for InputText widgets (Select all, Copy, Cut,
// Paste), plus middle-click paste (see InputTextPrimaryPaste()). Call
// immediately after ImGui::InputText(). With |secret| (a password field),
// Copy and Cut are disabled, as ImGui does for their shortcuts.
void InputTextContextMenu(char* buf, size_t buf_size, bool secret = false);
// The same for an InputText on a std::string (see InputTextMultiline()), which
// Paste grows to fit, rather than doing nothing when the text doesn't fit.
void InputTextContextMenu(std::string& str);

// ImGui::InputTextMultiline() on a std::string, which grows to fit the text,
// so typing and pasting are not cut off at a fixed size.
bool InputTextMultiline(const char* label,
                        std::string& str,
                        const ImVec2& size);

// Shows a delayed tooltip for the last ImGui item. Tracks hover state via
// |any_hovered|. When |tooltip_suppressed| is true (e.g. after a click),
// the tooltip text is hidden but animation frames are still requested so
// the delay timer keeps ticking.
void ItemTooltip(const char* text, bool& any_hovered, bool tooltip_suppressed);

// Renders a two-state (toggle) button. Same geometry as ImGui::Button(), but
// the on state keeps its own fill and an accent outline, and both states get
// hover/press fills that step away from the window background, so on, off,
// hovered and pressed all stay apart in every theme. Draw the icon right
// after the call, as with ImGui::Button(). Returns true when clicked.
bool ToggleButton(const char* id, bool on, const ImVec2& size);

// Draws an animated spinner arc near the mouse cursor, for work the user is
// waiting on.
void DrawMouseSpinner();

// Draws the same spinner centered in the rect [min, max], for the toolbar's
// background git commands indicator.
void DrawBusySpinner(ImVec2 min, ImVec2 max);

// Fills the part of the rounded rect [min, max] left of min.x + |fill_w|, for
// progress bars inside rounded frames. A plain rect with only its own left
// corners rounded leaks past the rounded outline: ImGui shrinks the corner
// radius of a fill narrower than two radii, and the fill's square right edge
// sticks out of the right corners near the end. Clipping the rounded outline
// itself keeps the fill inside at any width.
void DrawRoundedFill(ImDrawList* dl,
                     ImVec2 min,
                     ImVec2 max,
                     float rounding,
                     float fill_w,
                     unsigned int color);

// Gets the horizontal extent of full-row backgrounds in the current window.
// They are inset from the window edges like Selectable rows (window padding
// minus half the item spacing), so they stay clear of the rounded corners of a
// child frame. A vertical scrollbar already covers the right corners, so when
// there is one they run up to it. Clip the row contents to the same extent, so
// text scrolled horizontally doesn't show in the margins beside them.
void GetRowExtent(float& min_x, float& max_x);

#endif  // GEL_UI_UTILS_H
