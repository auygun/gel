// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/persistent_settings.h"

#include <algorithm>
#include <fstream>
#include <random>

#include "gel/ui/style.h"
#include "gel/ui/upper_panel/commit_graph.h"
#include "third_party/json/json.h"
#include "third_party/kaliber/base/log.h"
#include "third_party/kaliber/platform/platform.h"

const char* GetDiffColorModeName(DiffColorMode mode) {
  switch (mode) {
    case DiffColorMode::kSyntax:
      return "Syntax highlighting";
    case DiffColorMode::kAnsi:
      return "ANSI colors";
    case DiffColorMode::kAnsiWithBackground:
      return "ANSI colors with background";
    case DiffColorMode::kCount:
      break;
  }
  return "ANSI colors";
}

const char* GetMergeDiffModeName(MergeDiffMode mode) {
  switch (mode) {
    case MergeDiffMode::kCombined:
      return "Combined";
    case MergeDiffMode::kFirstParent:
      return "First parent";
    case MergeDiffMode::kCount:
      break;
  }
  return "Combined";
}

const char* GetColumnDataName(ColumnData data) {
  switch (data) {
    case ColumnData::kAuthor:
      return "Author";
    case ColumnData::kAuthorDate:
      return "Author date";
    case ColumnData::kCommit:
      return "Commit hash";
    case ColumnData::kCommitter:
      return "Committer";
    case ColumnData::kCommitterDate:
      return "Committer date";
    case ColumnData::kCount:
      break;
  }
  return "";
}

const char* GetChartStyleName(ChartStyle chart_style) {
  switch (chart_style) {
    case ChartStyle::kDonut:
      return "Donut";
    case ChartStyle::kBar:
      return "Bar";
    case ChartStyle::kTreemap:
      return "Treemap";
    case ChartStyle::kCount:
      break;
  }
  return "Donut";
}

const char* GetSizeTreeSortName(SizeTreeSort sort) {
  switch (sort) {
    case SizeTreeSort::kSize:
      return "Size";
    case SizeTreeSort::kName:
      return "Name";
    case SizeTreeSort::kCount:
      break;
  }
  return "Size";
}

const char* GetDisplayBackendName(DisplayBackend backend) {
  switch (backend) {
    case DisplayBackend::kAuto:
      return "Auto";
    case DisplayBackend::kWayland:
      return "Wayland";
    case DisplayBackend::kX11:
      return "X11";
    case DisplayBackend::kCount:
      break;
  }
  return "Auto";
}

const char* GetRendererTypeName(eng::RendererType type) {
  switch (type) {
    case eng::RendererType::kVulkan:
      return "Vulkan";
    case eng::RendererType::kOpenGL:
      return "OpenGL";
    case eng::RendererType::kUnknown:
      break;
  }
  return "Vulkan";
}

namespace {

template <typename T, typename NameFunc>
T ParseEnum(const std::string& str, T max, NameFunc name_func, T fallback) {
  for (int i = 0; i < static_cast<int>(max); ++i) {
    T val = static_cast<T>(i);
    if (str == name_func(val))
      return val;
  }
  return fallback;
}

}  // namespace

void PersistentSettings::Load() {
  auto path = eng::Platform::GetSettingsPath();
  if (path.empty()) {
    LOG(0) << "Could not determine settings path";
    return;
  }

  std::ifstream file(path);
  if (!file)
    return;

  nlohmann::json j;
  try {
    file >> j;
  } catch (const std::exception& e) {
    LOG(0) << "Failed to parse " << path << ": " << e.what();
    return;
  }

  if (j.contains("font_scale") && j["font_scale"].is_number())
    font_scale = j["font_scale"].get<float>();
  if (j.contains("diff_tool") && j["diff_tool"].is_string())
    snprintf(diff_tool, sizeof(diff_tool), "%s",
             j["diff_tool"].get<std::string>().c_str());
  if (j.contains("font_name") && j["font_name"].is_string())
    snprintf(font_name, sizeof(font_name), "%s",
             j["font_name"].get<std::string>().c_str());
  if (j.contains("font_path") && j["font_path"].is_string())
    snprintf(font_path, sizeof(font_path), "%s",
             j["font_path"].get<std::string>().c_str());
  if (j.contains("vulkan_device") && j["vulkan_device"].is_string())
    snprintf(vulkan_device, sizeof(vulkan_device), "%s",
             j["vulkan_device"].get<std::string>().c_str());
  if (j.contains("font_face_index") && j["font_face_index"].is_number_integer())
    font_face_index = std::max(0, j["font_face_index"].get<int>());
  if (j.contains("style")) {
    if (j["style"].is_string())
      style = ParseEnum(j["style"].get<std::string>(), Style::kCount,
                        GetStyleName, Style::kSystem);
    else if (j["style"].is_number_integer())
      style = static_cast<Style>(j["style"].get<int>());
  }
  if (j.contains("layout")) {
    if (j["layout"].is_string())
      layout = ParseEnum(j["layout"].get<std::string>(), Layout::kCount,
                         GetLayoutName, Layout::kDefault);
    else if (j["layout"].is_number_integer())
      layout = static_cast<Layout>(j["layout"].get<int>());
  }
  if (j.contains("window_x") && j["window_x"].is_number_integer())
    window_x = j["window_x"].get<int>();
  if (j.contains("window_y") && j["window_y"].is_number_integer())
    window_y = j["window_y"].get<int>();
  if (j.contains("window_width") && j["window_width"].is_number_integer())
    window_width = j["window_width"].get<int>();
  if (j.contains("window_height") && j["window_height"].is_number_integer())
    window_height = j["window_height"].get<int>();
  if (j.contains("window_maximized") && j["window_maximized"].is_boolean())
    window_maximized = j["window_maximized"].get<bool>();
  if (j.contains("console_window_x") &&
      j["console_window_x"].is_number_integer())
    console_window_x = j["console_window_x"].get<int>();
  if (j.contains("console_window_y") &&
      j["console_window_y"].is_number_integer())
    console_window_y = j["console_window_y"].get<int>();
  if (j.contains("console_window_width") &&
      j["console_window_width"].is_number_integer())
    console_window_width = j["console_window_width"].get<int>();
  if (j.contains("console_window_height") &&
      j["console_window_height"].is_number_integer())
    console_window_height = j["console_window_height"].get<int>();
  if (j.contains("console_window_open") &&
      j["console_window_open"].is_boolean())
    console_window_open = j["console_window_open"].get<bool>();
  if (j.contains("console_window_collapsed") &&
      j["console_window_collapsed"].is_boolean())
    console_window_collapsed = j["console_window_collapsed"].get<bool>();
  if (j.contains("commit_window_x") && j["commit_window_x"].is_number_integer())
    commit_window_x = j["commit_window_x"].get<int>();
  if (j.contains("commit_window_y") && j["commit_window_y"].is_number_integer())
    commit_window_y = j["commit_window_y"].get<int>();
  if (j.contains("commit_window_width") &&
      j["commit_window_width"].is_number_integer())
    commit_window_width = j["commit_window_width"].get<int>();
  if (j.contains("commit_window_height") &&
      j["commit_window_height"].is_number_integer())
    commit_window_height = j["commit_window_height"].get<int>();
  if (j.contains("commit_window_open") && j["commit_window_open"].is_boolean())
    commit_window_open = j["commit_window_open"].get<bool>();
  if (j.contains("commit_window_collapsed") &&
      j["commit_window_collapsed"].is_boolean())
    commit_window_collapsed = j["commit_window_collapsed"].get<bool>();
  if (j.contains("commit_window_pane_width") &&
      j["commit_window_pane_width"].is_number())
    commit_window_pane_width = j["commit_window_pane_width"].get<float>();
  if (j.contains("commit_window_split_ratio") &&
      j["commit_window_split_ratio"].is_number())
    commit_window_split_ratio = j["commit_window_split_ratio"].get<float>();
  if (j.contains("commit_window_file_list_tree") &&
      j["commit_window_file_list_tree"].is_boolean())
    commit_window_file_list_tree =
        j["commit_window_file_list_tree"].get<bool>();
  if (j.contains("commit_window_context_lines") &&
      j["commit_window_context_lines"].is_number_integer())
    commit_window_context_lines = j["commit_window_context_lines"].get<int>();
  if (j.contains("upper_panel_height") && j["upper_panel_height"].is_number())
    upper_panel_height = j["upper_panel_height"].get<float>();
  // Before the views shared the side pane, it was the diff view's file list.
  if (j.contains("side_pane_width") && j["side_pane_width"].is_number())
    side_pane_width = j["side_pane_width"].get<float>();
  else if (j.contains("file_list_width") && j["file_list_width"].is_number())
    side_pane_width = j["file_list_width"].get<float>();

  if (j.contains("table_columns") && j["table_columns"].is_array()) {
    table_columns.clear();
    for (auto& v : j["table_columns"]) {
      if (v.is_string()) {
        auto str = v.get<std::string>();
        auto col = ParseEnum(str, ColumnData::kCount, GetColumnDataName,
                             ColumnData::kCount);
        if (col != ColumnData::kCount)
          table_columns.push_back(col);
      } else if (v.is_number_integer()) {
        int val = std::clamp(v.get<int>(), 0,
                             static_cast<int>(ColumnData::kCount) - 1);
        table_columns.push_back(static_cast<ColumnData>(val));
      }
    }
  }

  if (j.contains("table_column_widths") &&
      j["table_column_widths"].is_array()) {
    table_column_widths.clear();
    for (auto& v : j["table_column_widths"]) {
      if (v.is_number())
        table_column_widths.push_back(std::max(0.0f, v.get<float>()));
    }
  }

  if (j.contains("side_pane_on_right") && j["side_pane_on_right"].is_boolean())
    side_pane_on_right = j["side_pane_on_right"].get<bool>();
  else if (j.contains("file_list_on_right") &&
           j["file_list_on_right"].is_boolean())
    side_pane_on_right = j["file_list_on_right"].get<bool>();
  if (j.contains("file_list_tree") && j["file_list_tree"].is_boolean())
    file_list_tree = j["file_list_tree"].get<bool>();
  if (j.contains("fetch_prune") && j["fetch_prune"].is_boolean())
    fetch_prune = j["fetch_prune"].get<bool>();
  if (j.contains("fetch_skip_submodules") &&
      j["fetch_skip_submodules"].is_boolean())
    fetch_skip_submodules = j["fetch_skip_submodules"].get<bool>();
  if (j.contains("renderer")) {
    if (j["renderer"].is_string()) {
      auto str = j["renderer"].get<std::string>();
      if (str == GetRendererTypeName(eng::RendererType::kOpenGL))
        renderer_type = eng::RendererType::kOpenGL;
      else
        renderer_type = eng::RendererType::kVulkan;
    } else if (j["renderer"].is_number_integer()) {
      renderer_type = static_cast<eng::RendererType>(j["renderer"].get<int>());
    }
  }
  if (j.contains("context_lines") && j["context_lines"].is_number_integer())
    context_lines = j["context_lines"].get<int>();
  if (j.contains("merge_diff_mode") && j["merge_diff_mode"].is_string())
    merge_diff_mode = ParseEnum(j["merge_diff_mode"].get<std::string>(),
                                MergeDiffMode::kCount, GetMergeDiffModeName,
                                MergeDiffMode::kCombined);
  if (j.contains("display_backend")) {
    if (j["display_backend"].is_string())
      display_backend = ParseEnum(j["display_backend"].get<std::string>(),
                                  DisplayBackend::kCount, GetDisplayBackendName,
                                  DisplayBackend::kAuto);
    else if (j["display_backend"].is_number_integer())
      display_backend =
          static_cast<DisplayBackend>(j["display_backend"].get<int>());
  }
  if (j.contains("search_case_sensitive") &&
      j["search_case_sensitive"].is_boolean())
    search_options.case_sensitive = j["search_case_sensitive"].get<bool>();
  if (j.contains("search_whole_word") && j["search_whole_word"].is_boolean())
    search_options.whole_word = j["search_whole_word"].get<bool>();
  if (j.contains("search_regex") && j["search_regex"].is_boolean())
    search_regex = j["search_regex"].get<bool>();
  if (j.contains("diff_search_case_sensitive") &&
      j["diff_search_case_sensitive"].is_boolean())
    diff_search_options.case_sensitive =
        j["diff_search_case_sensitive"].get<bool>();
  if (j.contains("diff_search_whole_word") &&
      j["diff_search_whole_word"].is_boolean())
    diff_search_options.whole_word = j["diff_search_whole_word"].get<bool>();
  auto load_strings = [&j](const char* key, std::vector<std::string>& out) {
    if (!j.contains(key) || !j[key].is_array())
      return;
    out.clear();
    for (auto& v : j[key]) {
      if (v.is_string())
        out.push_back(v.get<std::string>());
    }
  };
  load_strings("search_history", search_history);
  load_strings("diff_search_history", diff_search_history);
  if (j.contains("show_line_numbers") && j["show_line_numbers"].is_boolean())
    show_line_numbers = j["show_line_numbers"].get<bool>();
  if (j.contains("commit_graph_max_lanes") &&
      j["commit_graph_max_lanes"].is_number_integer())
    commit_graph_max_lanes = std::clamp(j["commit_graph_max_lanes"].get<int>(),
                                        1, CommitGraph::kMaxLanes);
  if (j.contains("diff_color_mode")) {
    if (j["diff_color_mode"].is_string())
      diff_color_mode = ParseEnum(j["diff_color_mode"].get<std::string>(),
                                  DiffColorMode::kCount, GetDiffColorModeName,
                                  DiffColorMode::kAnsi);
    else if (j["diff_color_mode"].is_number_integer())
      diff_color_mode =
          static_cast<DiffColorMode>(j["diff_color_mode"].get<int>());
  } else if (j.contains("syntax_highlighting") &&
             j["syntax_highlighting"].is_boolean()) {
    diff_color_mode = j["syntax_highlighting"].get<bool>()
                          ? DiffColorMode::kSyntax
                          : DiffColorMode::kAnsi;
  }
  // lower_view is intentionally not loaded; always start in diff view.
  if (j.contains("chart_style")) {
    if (j["chart_style"].is_string())
      chart_style =
          ParseEnum(j["chart_style"].get<std::string>(), ChartStyle::kCount,
                    GetChartStyleName, ChartStyle::kDonut);
    else if (j["chart_style"].is_number_integer())
      chart_style = static_cast<ChartStyle>(j["chart_style"].get<int>());
  }
  if (j.contains("size_tree_sort")) {
    if (j["size_tree_sort"].is_string())
      size_tree_sort = ParseEnum(j["size_tree_sort"].get<std::string>(),
                                 SizeTreeSort::kCount, GetSizeTreeSortName,
                                 SizeTreeSort::kSize);
    else if (j["size_tree_sort"].is_number_integer())
      size_tree_sort =
          static_cast<SizeTreeSort>(j["size_tree_sort"].get<int>());
  }

  if (j.contains("ext_mappings") && j["ext_mappings"].is_object()) {
    ext_mappings.clear();
    for (auto& [key, val] : j["ext_mappings"].items()) {
      if (val.is_string())
        ext_mappings.emplace_back(key, val.get<std::string>());
    }
  }

  // Sanitize loaded values.
  font_scale = std::clamp(font_scale, 0.5f, 2.0f);
  style = static_cast<Style>(std::clamp(static_cast<int>(style), 0,
                                        static_cast<int>(Style::kCount) - 1));
  layout = static_cast<Layout>(std::clamp(
      static_cast<int>(layout), 0, static_cast<int>(Layout::kCount) - 1));
  renderer_type = static_cast<eng::RendererType>(
      std::clamp(static_cast<int>(renderer_type), 1, 2));
  display_backend = static_cast<DisplayBackend>(
      std::clamp(static_cast<int>(display_backend), 0,
                 static_cast<int>(DisplayBackend::kCount) - 1));
#if defined(OS_APPLE)
  if (renderer_type == eng::RendererType::kOpenGL)
    renderer_type = eng::RendererType::kVulkan;
#endif
  if (window_width != -1)
    window_width = std::clamp(window_width, 320, 7680);
  if (window_height != -1)
    window_height = std::clamp(window_height, 240, 4320);
  context_lines = std::max(context_lines, 0);
  commit_window_context_lines = std::max(commit_window_context_lines, 0);
  commit_window_split_ratio = std::clamp(commit_window_split_ratio, 0.1f, 0.9f);
  chart_style = static_cast<ChartStyle>(
      std::clamp(static_cast<int>(chart_style), 0,
                 static_cast<int>(ChartStyle::kCount) - 1));
  size_tree_sort = static_cast<SizeTreeSort>(
      std::clamp(static_cast<int>(size_tree_sort), 0,
                 static_cast<int>(SizeTreeSort::kCount) - 1));
  diff_color_mode = static_cast<DiffColorMode>(
      std::clamp(static_cast<int>(diff_color_mode), 0,
                 static_cast<int>(DiffColorMode::kCount) - 1));
}

void PersistentSettings::Save() {
  auto path = eng::Platform::GetSettingsPath();
  if (path.empty()) {
    LOG(0) << "Could not determine settings path";
    return;
  }

  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    LOG(0) << "Failed to create " << path.parent_path() << ": " << ec.message();
    return;
  }

  nlohmann::json j;
  j["font_scale"] = font_scale;
  j["diff_tool"] = diff_tool;
  j["font_name"] = font_name;
  j["font_path"] = font_path;
  j["font_face_index"] = font_face_index;
  j["style"] = GetStyleName(style);
  j["layout"] = GetLayoutName(layout);
  j["renderer"] = GetRendererTypeName(renderer_type);
  j["vulkan_device"] = vulkan_device;
  j["window_x"] = window_x;
  j["window_y"] = window_y;
  j["window_width"] = window_width;
  j["window_height"] = window_height;
  j["window_maximized"] = window_maximized;
  j["console_window_x"] = console_window_x;
  j["console_window_y"] = console_window_y;
  j["console_window_width"] = console_window_width;
  j["console_window_height"] = console_window_height;
  j["console_window_open"] = console_window_open;
  j["console_window_collapsed"] = console_window_collapsed;
  j["commit_window_x"] = commit_window_x;
  j["commit_window_y"] = commit_window_y;
  j["commit_window_width"] = commit_window_width;
  j["commit_window_height"] = commit_window_height;
  j["commit_window_open"] = commit_window_open;
  j["commit_window_collapsed"] = commit_window_collapsed;
  j["commit_window_pane_width"] = commit_window_pane_width;
  j["commit_window_split_ratio"] = commit_window_split_ratio;
  j["commit_window_file_list_tree"] = commit_window_file_list_tree;
  j["commit_window_context_lines"] = commit_window_context_lines;
  j["context_lines"] = context_lines;
  j["merge_diff_mode"] = GetMergeDiffModeName(merge_diff_mode);
  j["upper_panel_height"] = upper_panel_height;
  j["side_pane_width"] = side_pane_width;
  j["side_pane_on_right"] = side_pane_on_right;
  j["file_list_tree"] = file_list_tree;
  j["fetch_prune"] = fetch_prune;
  j["fetch_skip_submodules"] = fetch_skip_submodules;
  j["display_backend"] = GetDisplayBackendName(display_backend);
  j["search_case_sensitive"] = search_options.case_sensitive;
  j["search_whole_word"] = search_options.whole_word;
  j["search_regex"] = search_regex;
  j["diff_search_case_sensitive"] = diff_search_options.case_sensitive;
  j["diff_search_whole_word"] = diff_search_options.whole_word;
  j["search_history"] = search_history;
  j["diff_search_history"] = diff_search_history;
  j["show_line_numbers"] = show_line_numbers;
  j["commit_graph_max_lanes"] = commit_graph_max_lanes;
  j["diff_color_mode"] = GetDiffColorModeName(diff_color_mode);
  // lower_view is intentionally not saved; always start in diff view.
  j["chart_style"] = GetChartStyleName(chart_style);
  j["size_tree_sort"] = GetSizeTreeSortName(size_tree_sort);

  nlohmann::json cols = nlohmann::json::array();
  for (auto c : table_columns)
    cols.push_back(GetColumnDataName(c));
  j["table_columns"] = cols;

  nlohmann::json widths = nlohmann::json::array();
  for (auto w : table_column_widths)
    widths.push_back(w);
  j["table_column_widths"] = widths;

  if (!ext_mappings.empty()) {
    nlohmann::json mappings = nlohmann::json::object();
    for (const auto& [ext, lang] : ext_mappings)
      mappings[ext] = lang;
    j["ext_mappings"] = mappings;
  }

  // Strings that aren't valid UTF-8 (e.g. a path on Linux, which can be any
  // bytes) would make dump() throw; replace the invalid bytes instead.
  std::string text =
      j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
  text += '\n';

  // A symlinked settings file (e.g. into a dotfiles repository) stays a
  // symlink: the file it points to is the one replaced below.
  auto target = path;
  for (int i = 0; i < 40 && std::filesystem::is_symlink(target, ec); i++) {
    auto link = std::filesystem::read_symlink(target, ec);
    if (ec)
      break;
    target = link.is_absolute() ? link : target.parent_path() / link;
  }

  // Written to a temporary file that then replaces the settings file, so a
  // failed or interrupted write leaves the previous settings intact. The name
  // is unique so that another Gel window saving at the same time doesn't
  // write to the same temporary file.
  auto tmp_path = target;
  tmp_path += ".tmp" + std::to_string(std::random_device()());
  {
    std::ofstream file(tmp_path, std::ios::binary);
    if (!file) {
      LOG(0) << "Failed to open " << tmp_path << " for writing";
      return;
    }
    file << text;
    file.close();
    if (!file) {
      LOG(0) << "Failed to write " << tmp_path;
      std::filesystem::remove(tmp_path, ec);
      return;
    }
  }
  // Keeps permissions the user gave the file.
  auto status = std::filesystem::status(target, ec);
  if (!ec && std::filesystem::exists(status))
    std::filesystem::permissions(tmp_path, status.permissions(), ec);
  std::filesystem::rename(tmp_path, target, ec);
  if (ec) {
    LOG(0) << "Failed to replace " << target << ": " << ec.message();
    std::filesystem::remove(tmp_path, ec);
  }
}

void PersistentSettings::SanitizeLayoutValues(int width, int height) {
  if (width <= 0 || height <= 0)
    return;
  upper_panel_height =
      std::clamp(upper_panel_height, 50.0f, (float)height - 55.0f);
  side_pane_width = std::clamp(side_pane_width, 50.0f, (float)width - 55.0f);
}
