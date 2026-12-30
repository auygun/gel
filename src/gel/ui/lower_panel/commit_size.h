// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_LOWER_PANEL_COMMIT_SIZE_H
#define GEL_UI_LOWER_PANEL_COMMIT_SIZE_H

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "gel/commands/git_cat_file.h"
#include "gel/commands/git_diff_tree.h"
#include "gel/ui/lower_panel/charts/chart_renderer.h"
#include "gel/ui/lower_panel/lower_panel.h"
#include "gel/ui/lower_panel/size_file_tree.h"
#include "gel/ui/modules/overlay_toolbar.h"
#include "third_party/imgui/imgui/imgui.h"

class BarChart;
class DonutChart;
class PersistentSettings;
class TreemapChart;

// Lower panel: file tree with sizes on the left, pie chart on the right.
// The tree shows all files touched by the selected commit. Clicking a
// directory in the tree updates the pie chart to show that directory's
// breakdown.
class CommitSize : public LowerPanel::View,
                   public ChartRenderer::Delegate,
                   public SizeFileTree::Delegate {
 public:
  CommitSize(PersistentSettings& settings,
             std::function<void(bool)> busy_callback);
  ~CommitSize();

  // Feeds the git results in. Call once per frame, before the panel renders
  // the view.
  void Update();

  // LowerPanel::View implementation: the size tree and the chart.
  void RenderSidePane(float width) final;
  void RenderMainPane(float width) final;
  void FinishFrame() final;

  void SetCommit(const std::string& commit_hash);

 private:
  // ChartRenderer::Delegate implementation.
  int GetChildCount() const override;
  int64_t GetTotalSize() const override;
  const std::string& GetChildName(int child_index) const override;
  int64_t GetChildSize(int child_index) const override;
  bool IsChildDirectory(int child_index) const override;
  void DrillDown(int child_index) override;
  void NavigateToParent() override;

  // SizeFileTree::Delegate implementation.
  void OnDirectorySelected(SizeFileTree::TreeNode* node) override;

  // Whether the tree has the selected commit's files to show.
  bool HasTreeData() const;

  static float OverlayContentWidth();
  // Renders the overlay toolbar with the tree's and the chart's controls over
  // the chart's window, whose top-right corner is |anchor|. Call after the
  // chart's window ends.
  void RenderOverlay(const ImVec2& anchor);
  void RenderBreadcrumb();
  std::vector<SliceInfo> ComputeSlices();

  PersistentSettings& settings_;

  GitDiffTree git_diff_tree_;
  GitCatFile git_cat_file_;

  SizeFileTree file_tree_;

  std::string commit_;

  // Intermediate state: diff-tree entries waiting for cat-file sizes.
  std::vector<DiffTreeEntry> pending_entries_;

  std::unique_ptr<DonutChart> donut_chart_;
  std::unique_ptr<BarChart> bar_chart_;
  std::unique_ptr<TreemapChart> treemap_chart_;

  OverlayToolbar overlay_;
  // Where the chart's window was this frame, for the overlay over it; unset
  // while the chart shows nothing to control.
  std::optional<ImVec2> overlay_anchor_;
};

#endif  // GEL_UI_LOWER_PANEL_COMMIT_SIZE_H
