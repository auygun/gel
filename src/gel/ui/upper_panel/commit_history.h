// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_UPPER_PANEL_COMMIT_HISTORY_H
#define GEL_UI_UPPER_PANEL_COMMIT_HISTORY_H

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gel/commands/git_log.h"
#include "gel/ui/commit_search_mode.h"
#include "gel/ui/modules/table.h"
#include "gel/ui/upper_panel/commit_context_menu.h"
#include "gel/ui/upper_panel/commit_graph.h"
#include "gel/ui/upper_panel/commit_modal.h"
#include "gel/ui/upper_panel/reset_reachability.h"

class GitCmdRunner;
class GitRepo;
class PersistentSettings;
class RefDecorations;

// Upper panel: scrollable table of commits (message, author, date).
class CommitHistory : public Table::Delegate {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    // |reselected| is set when the already-selected row was clicked again.
    // |from_history| is set when the selection came from navigating the
    // selection history with Left/Right.
    virtual void OnCommitSelected(const std::string& commit,
                                  bool reselected,
                                  bool from_history) = 0;
    virtual void OnRevertAllRequested() = 0;
    // Asks the user to confirm |message| before running |on_confirm|.
    virtual void OnConfirmationRequested(std::string_view title,
                                         std::string message,
                                         std::function<void()> on_confirm) = 0;
    // Asks to reset HEAD to listed commit |commit|. |mode| is "--soft",
    // "--mixed", "--hard" or "--keep".
    virtual void OnResetToCommitRequested(const std::string& mode,
                                          const std::string& commit) = 0;
    // Asks for another frame, to continue work spread over frames with
    // nothing else keeping the window redrawing.
    virtual void OnKeepDrawingRequested() = 0;
  };

  CommitHistory(Delegate& delegate,
                GitLog& git_log,
                RefDecorations& ref_decorations,
                GitCmdRunner& runner,
                GitRepo& git_repo,
                PersistentSettings& settings,
                std::function<void(const std::string&)> open_in_new_window);

  // What the toolbar search knows about the commit at index |ci|: a match is
  // drawn highlighted, a commit not checked yet is marked "pending" after its
  // subject, and one being checked by git with a spinner.
  using SearchRowStates = std::function<CommitSearchRowState(int ci)>;

  // Renders the commit history table.
  void Update(const SearchRowStates& search_row_state);

  // The range of commit indices visible in the table as of the last Update(),
  // [first, last], or -1 for both when there are no commits.
  int visible_first() const { return visible_first_; }
  int visible_last() const { return visible_last_; }

  // Resets the scroll position to the top on the next frame.
  void ResetScrollPos() { table_.ResetScrollPos(); }

  // Select a commit by row index.
  void SelectCommit(int row, bool skip_record = false, bool user_click = false);

  // Scroll the table to the currently selected commit and reset the search
  // start index. Called after a log refresh or commit search.
  void ScrollToSelected();

  // Resets the commit graph so it is rebuilt from scratch on the next frame.
  void ResetGraph();

  // HEAD was reset to listed commit |commit| without reloading the history:
  // the commits it doesn't reach, which a reload would drop, are drawn
  // disabled until ClearResetTarget(), which must be called before the
  // history reloads.
  void SetResetTarget(std::string commit) {
    reset_reachability_.SetTarget(std::move(commit));
  }
  // Stops drawing commits disabled, and frees the memory used to find them.
  void ClearResetTarget() { reset_reachability_.Clear(); }
  // The history was cleared to reload: finds the commits to draw disabled
  // again, in the new history. Does nothing without a reset target.
  void RestartResetTarget() { reset_reachability_.Restart(); }

  // Adjust selection state when synthetic rows appear or disappear.
  void HandleLocalStatusUpdate(bool has_unstaged, bool has_staged);

  // Auto-select the first real commit once it arrives.
  void AutoSelectFirst();

  void ClearSelectionHistory();

  void SetInfoMessage(std::string message) {
    info_message_ = std::move(message);
  }

  // Returns the selected row index, or -1 if nothing is selected.
  int GetSelectedRowIndex() const { return selected_row_; }

  bool IsUnstagedSelected() const { return unstaged_selected_; }
  bool IsStagedSelected() const { return staged_selected_; }
  const std::string& GetSelectedCommit() const { return selected_commit_; }

  // Returns the index into the commit list, or -1 if nothing or a synthetic
  // row is selected.
  int GetSelectedCommitIndex() const;

  int SyntheticRows() const {
    return (has_unstaged_changes_ ? 1 : 0) + (has_staged_changes_ ? 1 : 0);
  }

 private:
  Delegate& delegate_;
  GitLog& git_log_;
  RefDecorations& ref_decorations_;
  GitCmdRunner& runner_;
  CommitContextMenu context_menu_;
  PersistentSettings& settings_;
  CommitModal commit_modal_;

  Table table_;

  int selected_row_ = -1;
  bool unstaged_selected_ = false;
  bool staged_selected_ = false;
  std::string selected_commit_;
  std::string scroll_to_commit_;
  size_t scroll_search_offset_ = 0;
  int visible_first_ = -1;
  int visible_last_ = -1;

  bool has_unstaged_changes_ = false;
  bool has_staged_changes_ = false;

  CommitGraph graph_;

  bool tag_tooltip_suppressed_ = false;
  std::string info_message_;

  // Valid during Update(), for the table's delegate methods.
  std::span<const GitLog::CommitInfo> commits_;
  const SearchRowStates* search_row_state_ = nullptr;
  bool any_tag_hovered_ = false;

  // The commits drawn disabled, see SetResetTarget().
  ResetReachability reset_reachability_;

  // A selection history entry. Stored row-independently so entries stay valid
  // when the synthetic (unstaged/staged) rows appear or disappear and shift
  // every row index below them.
  struct HistoryEntry {
    enum class Kind { kCommit, kUnstaged, kStaged };
    Kind kind = Kind::kCommit;
    // Index into the commit list; kCommit only. -1 for "nothing selected",
    // which never resolves back to a row.
    int commit_index = -1;

    bool operator==(const HistoryEntry&) const = default;
  };

  std::vector<HistoryEntry> selection_history_;
  int history_index_ = -1;
  bool restoring_selection_ = false;

  // Table::Delegate implementation.
  int GetSelectedRow() const override { return selected_row_; }
  void OnRowSelected(int row, bool user_click) override;
  void RenderRow(const Table::RowContext& row) override;
  bool OnLeftRightKey(int direction) override;
  bool AutoscrollsDuringDrag(const ImGuiPayload& payload) const override;
  void OnUserScroll() override;
  void UpdateScrollTarget() override;

  // Draw the rows of RenderRow().
  void RenderUnstagedRow(const Table::RowContext& row);
  void RenderStagedRow(const Table::RowContext& row);
  void RenderCommitRow(const Table::RowContext& row);

  // Force-moves a tag or branch to |commit|.
  void MoveRef(bool is_tag, const std::string& name, const std::string& commit);

  HistoryEntry CurrentHistoryEntry() const;
  void RecordSelection(bool skip = false);
  bool RestoreSelection(int history_index);
};

#endif  // GEL_UI_UPPER_PANEL_COMMIT_HISTORY_H
