// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_PERSISTENT_SETTINGS_H
#define GEL_PERSISTENT_SETTINGS_H

#include <string>
#include <utility>
#include <vector>

#include "base/text_search.h"
#include "gel/commands/merge_diff_mode.h"
#include "gel/ui/style.h"
#include "third_party/kaliber/renderer/renderer_types.h"

enum class ChartStyle { kDonut, kBar, kTreemap, kCount };

enum class SizeTreeSort { kSize, kName, kCount };

// The lower panel's views, in the order F6 cycles through them.
enum class LowerView { kDiff, kTree, kSize, kCount };

enum class DisplayBackend { kAuto, kWayland, kX11, kCount };

enum class DiffColorMode { kSyntax, kAnsi, kAnsiWithBackground, kCount };

enum class ColumnData {
  kAuthor,
  kAuthorDate,
  kCommit,
  kCommitter,
  kCommitterDate,
  kCount
};

const char* GetDiffColorModeName(DiffColorMode mode);
const char* GetMergeDiffModeName(MergeDiffMode mode);
const char* GetColumnDataName(ColumnData data);
const char* GetChartStyleName(ChartStyle chart_style);
const char* GetSizeTreeSortName(SizeTreeSort sort);
const char* GetDisplayBackendName(DisplayBackend backend);
const char* GetRendererTypeName(eng::RendererType type);

// A font selection in flight: the atlas is rebuilt between frames, so the
// choice travels from the settings modal to Gel rather than being applied on
// the spot. An empty path means the built-in default font.
struct PendingFont {
  std::string path;
  int face_index = 0;
};

class PersistentSettings {
 public:
  float font_scale = 1;
  char diff_tool[128] = "";
  char font_name[256] = "";
  char font_path[512] = "";
  int font_face_index = 0;
  Style style = Style::kSystem;
  Layout layout = Layout::kDefault;
  eng::RendererType renderer_type = eng::RendererType::kVulkan;
  char vulkan_device[256] = "";
  DisplayBackend display_backend = DisplayBackend::kAuto;

  int window_x = -1;
  int window_y = -1;
  int window_width = -1;
  int window_height = -1;
  bool window_maximized = false;

  int console_window_x = -1;
  int console_window_y = -1;
  int console_window_width = -1;
  int console_window_height = -1;
  bool console_window_open = false;
  bool console_window_collapsed = false;

  int commit_window_x = -1;
  int commit_window_y = -1;
  int commit_window_width = -1;
  int commit_window_height = -1;
  bool commit_window_open = false;
  bool commit_window_collapsed = false;
  // Width of the commit window's file-tree pane, as dragged.
  float commit_window_pane_width = 300.0f;
  // The unstaged section's share of the commit window's file lists' height,
  // as dragged, 0..1.
  float commit_window_split_ratio = 0.5f;
  // The commit window's file lists as directory trees instead of flat lists,
  // independent of the main window's file_list_tree.
  bool commit_window_file_list_tree = false;
  // The commit window's diff preview lines of context, independent of the
  // main window's context_lines.
  int commit_window_context_lines = 3;

  int context_lines = 3;
  MergeDiffMode merge_diff_mode = MergeDiffMode::kCombined;
  float upper_panel_height = 300.0f;
  // The lower panel's side pane (file list, size tree, ...), shared by all
  // its views.
  float side_pane_width = 200.0f;
  bool side_pane_on_right = false;
  // Show the changed files as a directory tree instead of a flat list.
  bool file_list_tree = false;
  // Fetch with --prune, deleting remote-tracking branches whose branch is
  // gone from the remote.
  bool fetch_prune = false;
  // Fetch with --no-recurse-submodules, so submodules aren't fetched along
  // with the repository.
  bool fetch_skip_submodules = false;
  base::MatchOptions search_options;
  base::MatchOptions diff_search_options;
  // Adding/removing string and changing lines matching commit search: the
  // term is a regex rather than a literal string.
  bool search_regex = false;
  // Past commit and diff search terms, most recent first.
  std::vector<std::string> search_history;
  std::vector<std::string> diff_search_history;
  bool show_line_numbers = true;
  // The most lanes the commit graph lays out side by side, up to
  // CommitGraph::kMaxLanes.
  int commit_graph_max_lanes = 2;
  DiffColorMode diff_color_mode = DiffColorMode::kSyntax;
  LowerView lower_view = LowerView::kDiff;
  ChartStyle chart_style = ChartStyle::kDonut;
  SizeTreeSort size_tree_sort = SizeTreeSort::kSize;
  std::vector<ColumnData> table_columns = {ColumnData::kAuthor,
                                           ColumnData::kAuthorDate};
  std::vector<float> table_column_widths;
  // Custom file extension -> language name mappings for syntax highlighting.
  std::vector<std::pair<std::string, std::string>> ext_mappings;

  void Load();
  void Save();

  void SanitizeLayoutValues(int width, int height);
};

#endif  // GEL_PERSISTENT_SETTINGS_H
