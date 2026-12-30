// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_LOWER_PANEL_DIFF_CONTENT_H
#define GEL_UI_LOWER_PANEL_DIFF_CONTENT_H

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/text_search.h"
#include "gel/commands/merge_diff_mode.h"
#include "gel/ui/modules/text_viewer.h"
#include "gel/ui/syntax_highlight.h"

class GitDiff;
class PersistentSettings;

// Renders the diff content panel with text selection and search.
// Wraps TextViewer and adds Gel-specific behavior: file header backgrounds,
// +/- line tinting, syntax highlighting, commit message search highlighting,
// blame context menu items, and auto-file-selection tracking.
class DiffContent : public TextViewer::Delegate {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    virtual void SetPrimarySelection(const std::string& text) = 0;
    // |line_number| is a line of |file| in the selected commit when |parent|
    // is 0, or in its |parent|th parent otherwise.
    virtual void OnShowLineOrigin(const std::string& file,
                                  int line_number,
                                  int parent) = 0;
    virtual void OnRunGitGuiBlame(const std::string& file,
                                  int line_number,
                                  int parent) = 0;
    virtual bool IsUnstagedSelected() const = 0;
    virtual bool IsStagedSelected() const = 0;
    virtual void OnBlameSearchCancel() = 0;
    virtual void OnNavigateToCommit(const std::string& commit) = 0;
    // Whether the context menu offers staging and unstaging hunks and lines
    // through OnStageDiffPatch() and OnUnstageDiffPatch(). Opt-in: only the
    // hosts that rerun the diff those changes — the commit window's preview —
    // offer them; the main window's diff does not, staging living in the
    // commit window.
    virtual bool CanStageDiff() const { return false; }
    // Stages |patch|, a "git apply --cached" patch built from the shown
    // unstaged diff. Does nothing where CanStageDiff() is false.
    virtual void OnStageDiffPatch(std::string) {}
    // Unstages |patch|, a "git apply --cached --reverse" patch built from the
    // shown staged diff. Does nothing where CanStageDiff() is false.
    virtual void OnUnstageDiffPatch(std::string) {}
    // True while a serialized git command runs: the staging items are left
    // out then, as for the history rows'.
    virtual bool IsGitCommandBusy() const { return false; }
  };

  DiffContent(Delegate& delegate,
              GitDiff& git_diff,
              PersistentSettings& settings,
              std::function<void()> main_thread_busy);

  ~DiffContent();

  // Renders the diff content panel. |width| is the child window width.
  // |search_term| highlights commit message matches from the toolbar search.
  void Update(float width, const std::string& search_term);

  // Scrolls to the given diff line. Cancels a pending scroll anchor: this is
  // the user navigating, which outranks restoring an earlier position.
  void ScrollToLine(int line);

  // Scrolls to the top of the diff.
  void ScrollToTop();

  // Returns the file index whose diff section is visible at the top,
  // or -1 if none. Resets after being read.
  int ConsumeAutoSelectedFile();

  // Scrolls to and highlights the given diff line with selection background.
  void HighlightLine(int line);

  // Captures the current scroll position as a content anchor (file plus source
  // line number). The position is restored once the diff has been re-run and
  // the content covering it has been parsed. Call right before re-running the
  // diff with different options (e.g. lines of context) so the user keeps
  // looking at the same code. Does nothing if an anchor is still pending.
  void CaptureScrollAnchor();

  // Remembers where the diff currently shown is scrolled to, keyed by the
  // commit it belongs to. Call when leaving a commit.
  void SaveScrollPosition();

  // Restores the position remembered for the given commit (empty hash for the
  // unstaged/staged rows, told apart by the flags) once its diff has been
  // re-run. Does nothing if nothing was remembered for it.
  void RestoreSavedScrollPosition(const std::string& commit,
                                  bool unstaged,
                                  bool staged);

  void Reset();
  void CancelSearch();

  // See the TextViewer methods of the same names.
  bool search_active() const { return text_viewer_.search_active(); }
  bool search_input_active() const {
    return text_viewer_.search_input_active();
  }
  void FocusSearch() { text_viewer_.FocusSearch(); }

  // Returns the top-right anchor for overlay controls, inset from the
  // scrollbar and below the search bar. Valid after Update().
  ImVec2 GetOverlayAnchor() const { return overlay_anchor_; }

 private:
  // TextViewer::Delegate implementation.
  void OnTextSelected(const std::string& text) override;
  void OnRightClick(int line_index, int char_offset) override;
  bool OnCtrlClick(int line_index, int char_offset) override;
  void DrawLineBackground(int line_index,
                          const std::string& line,
                          ImDrawList* draw_list,
                          ImVec2 line_pos,
                          float line_height,
                          float row_x,
                          float row_width) override;
  void RenderLine(int line_index, const std::string& line) override;
  float GetTextOffset(int line_index) const override;
  void DrawLineHighlights(int line_index,
                          const std::string& plain_text,
                          ImDrawList* draw_list,
                          ImVec2 line_pos,
                          float line_height,
                          ImFont* font,
                          float font_size) override;
  void OnContextMenu(int line_index) override;
  void OnSearchInput(char* buf, size_t buf_size) override;

  // Where to blame a diff line from: |line| of |file| in the commit when
  // |parent| is 0, or in its |parent|th parent otherwise.
  struct LineOrigin {
    std::string file;
    int line = 0;
    int parent = 0;
  };

  // Returns the origin of |line_index| in file |file_idx|, or nothing if the
  // line cannot be blamed.
  std::optional<LineOrigin> ComputeLineOrigin(int file_idx,
                                              int line_index) const;

  // Returns the number of line number columns of |line_index|: one per parent
  // followed by one for the result (2 for a normal diff hunk, more for a
  // combined diff hunk), or 0 if the line has no line numbers.
  int GetLineNumberColumns(int line_index) const;

  // Returns the line number of |line_index| in |column| out of |columns|, or
  // 0 if that side does not contain the line.
  int GetLineNumber(int line_index, int column, int columns) const;

  // Returns the line number of |line_index| on |side| (0 for the result, N
  // for the Nth parent), or 0 if that side does not contain the line.
  int GetSideLineNumber(int line_index, int side) const;

  // Returns the width of the line number area for |columns| columns.
  float GetLineNumberAreaWidth(int columns) const;

  // Scrolls to |line| without touching a pending scroll anchor.
  void ScrollToLineInternal(int line);

  // Returns {old_digits, new_digits} for line number columns. Old digits apply
  // to every parent column of a combined diff.
  std::pair<int, int> ComputeLineNumberDigits() const;

  // Returns the number of diff prefix characters of |line_index|: 1 for a
  // normal diff hunk, one per parent for a combined diff hunk.
  size_t GetDiffPrefixWidth(int line_index) const;

  // Finds the first '+' or '-' sign character at the start of |line|,
  // respecting combined-diff @-count (skipping leading '@' prefix chars).
  // Submodule commit lines ("  > " / "  < ") map to '+' / '-'.
  // Returns the sign character, or std::nullopt if none found.
  std::optional<char> FindDiffSign(int line_index, const std::string& line);

  Delegate& delegate_;
  GitDiff& git_diff_;
  PersistentSettings& settings_;

  TextViewer text_viewer_;

  int auto_selected_file_ = -1;
  int ctx_menu_char_ = 0;

  // The "git apply --cached" patches the context menu's staging items run,
  // built on the right-click that opens the menu. Empty when the item has
  // nothing to stage, which leaves it out of the menu.
  std::string stage_hunk_patch_;
  std::string stage_lines_patch_;
  // The "git apply --cached --reverse" patches the context menu's unstaging
  // items run, built like the staging ones. Empty when the item has nothing
  // to unstage, which leaves it out of the menu.
  std::string unstage_hunk_patch_;
  std::string unstage_lines_patch_;

  // Last line reported at the top of the viewport, kept across reloads so a
  // scroll anchor can still be captured while the viewer reports no position.
  int last_top_line_ = 0;

  // Diff worker state at the end of the last frame, used to tell a finished
  // re-run from one that is still streaming lines in.
  bool diff_was_busy_ = false;
  size_t last_content_size_ = 0;

  // Scroll position captured before a diff re-run, restored once the new
  // content covering it has been parsed.
  struct ScrollAnchor {
    // Diff identity at capture time. The anchor is dropped if the panel moved
    // on to a different commit in the meantime.
    std::string commit;
    bool unstaged = false;
    bool staged = false;
    // Anchored file, by index with the path as the identity check.
    int file_index = -1;
    std::string file;
    // Source line number of the anchored line on |side|, 0 if it has none.
    // Side 0 is the result, side N the Nth parent: lines missing from the
    // result are identified by the first parent containing them.
    int line = 0;
    int side = 0;
    // Distance from the top line to the numbered line the anchor was taken
    // from, negative when that line is above the top line.
    int lead = 0;
    // Merge diff mode at capture time. Parents 2..N only have line numbers in
    // a combined diff. When the mode changed and the anchor is on one of
    // them, the nearest line in the result is used instead.
    MergeDiffMode merge_mode = MergeDiffMode::kCombined;
    int result_line = 0;
    int result_lead = 0;
    // Fallback for lines with no numbers: offset from the file's start line.
    int line_offset = 0;
    // Set once the old content has been cleared, so the anchor is not matched
    // against the content it was captured from.
    bool armed = false;
    // Resume position of the scan for the anchored line, and the line it
    // settled on. Both index into the content being parsed, so a further
    // re-run invalidates them.
    int scan_pos = -1;
    int resolved_line = -1;
    // Top line the viewport is expected to report while the anchor is pending:
    // the captured line until the content is cleared, then the top of the
    // reloading content. Anything else means the user scrolled, which drops
    // the anchor.
    int expected_top = 0;
  };
  std::optional<ScrollAnchor> scroll_anchor_;

  // Positions remembered per commit for navigating the selection history,
  // oldest first. Bounded: the history itself is not.
  static constexpr size_t kMaxSavedPositions = 64;
  std::vector<ScrollAnchor> saved_positions_;

  // Builds an anchor for what the viewport is showing, or nothing when it is
  // at the top or has no content.
  std::optional<ScrollAnchor> MakeScrollAnchor() const;

  // Restores the pending scroll anchor. Returns true once the anchor has been
  // consumed (position restored, or dropped because it can no longer be
  // matched), false while waiting for more diff output.
  bool TryRestoreScrollAnchor(ScrollAnchor& anchor);

  // Max line numbers for dynamic column width. The old one covers all parents.
  int max_old_line_ = 0;
  int max_new_line_ = 0;

  // State for commit message search highlighting. The term is rebuilt only
  // when it or the case setting changes, not per highlighted line.
  std::string search_term_;
  base::SearchTerm search_needle_;
  base::MatchOptions search_needle_options_;
  std::string match_buf_;
  int commit_msg_end_ = 0;

  // Cached language detection for syntax highlighting.
  Language current_lang_ = Language::kNone;
  int current_lang_file_idx_ = -1;

  ImVec2 overlay_anchor_{0, 0};
};

#endif  // GEL_UI_LOWER_PANEL_DIFF_CONTENT_H
