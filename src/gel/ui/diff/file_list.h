// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_DIFF_FILE_LIST_H
#define GEL_UI_DIFF_FILE_LIST_H

#include <span>
#include <string>
#include <vector>

#include "gel/ui/modules/path_tree.h"
#include "third_party/imgui/imgui/imgui.h"

class FileListSource;
class GitCmdRunner;
class GitLog;
class PersistentSettings;
struct FileEntry;

// Renders the file list sidebar showing changed files for the current diff,
// either as a flat list of paths or as a directory tree.
class FileList {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    // Returns the index of the selected row in GitLog::GetCommits(),
    // or -1 if no real commit is selected.
    virtual int GetSelectedCommitIndex() const = 0;
    virtual bool IsUnstagedSelected() const = 0;
    virtual bool IsStagedSelected() const = 0;
    // The commit the staged side is compared against — the image diff's old
    // side and the external diff tool's base commit — "HEAD" by default. The
    // commit window's lists answer with the amend base while amending, as
    // their staged diffs do.
    virtual std::string StagedOldRef() const { return "HEAD"; }
    virtual void OnShowImageDiff(const std::string& old_ref,
                                 const std::string& new_ref,
                                 const std::string& path,
                                 bool new_from_worktree = false) = 0;
    // Searches the commit history for commits touching |paths|, relative to
    // the repository's top level.
    virtual void OnSearchTouchingPaths(
        const std::vector<std::string>& paths) = 0;
    // Whether the submodule at |path|, relative to the top level, is checked
    // out, with a repository of its own to open.
    virtual bool IsSubmoduleCheckedOut(const std::string& path) const = 0;
    // Opens the submodule at |path|, relative to the top level, in a new
    // window.
    virtual void OnOpenSubmoduleRequested(const std::string& path) = 0;
    // Renders the staging section of a local change's context menu — stage,
    // revert, unstage — for the list's current selection. |is_unstaged| and
    // |is_staged| tell which side the file is on. Hosts that do not stage
    // through the list leave it alone, which leaves the section out, as the
    // main window's does: staging lives in the commit window.
    virtual void RenderStagingMenuItems(bool is_unstaged, bool is_staged) {}
    // Whether files can be dragged out of this list, the commit window's
    // staging moving them between its two sections. Hosts that do not drag
    // leave it off, as the main window's list is.
    virtual bool IsFileDragEnabled() const { return false; }
  };

  // |git_log| decorates the commit menu's parent items with the subjects from
  // the loaded history; null when the list never shows them, as with the
  // commit window's local lists. |multi_select| enables selecting several
  // files at once, for hosts that act on the selection themselves, the commit
  // window's staging; lists that select one file at a time, as the main
  // window's does, leave it off.
  FileList(Delegate& delegate,
           FileListSource& source,
           GitLog* git_log,
           GitCmdRunner& runner,
           PersistentSettings& settings,
           bool multi_select);

  FileList(const FileList&) = delete;
  FileList& operator=(const FileList&) = delete;

  // Renders the file list panel. |width| is the child window width.
  void Update(float width);

  // Returns the currently selected file index, or -1 if none.
  int selected_file() const { return selected_file_; }

  // Returns the file index clicked this frame, or -1 if none. Resets after
  // being read.
  int ConsumeClickedFile();

  // Returns the indices of the selected files: the multi-selection when there
  // is one, the selected file alone otherwise. For hosts acting on the
  // selection themselves, the commit window's staging.
  std::vector<int> GetSelectedFileIndices();

  // Returns the paths of the selected files, relative to the top level.
  std::vector<std::string> GetSelectedPaths();

  // Sets the selected file and optionally scrolls it into view.
  void SetSelectedFile(int index, bool scroll_into_view);

  // Clears the selection — the selected file and the multi-selection — but
  // leaves the tree's expanded state and the scroll position alone, unlike
  // Reset(). The commit window uses it to keep the unstaged and the staged
  // lists' selections exclusive: selecting a file in one list clears the
  // other's, so the highlight says which file the preview shows.
  void ClearSelection();

  // Scrolls the list to show the selected file.
  void ScrollToSelected();

  // Drag and drop, the commit window's staging moving files between its two
  // sections. The list owns the drag state: IsFileDragActive() and
  // DraggedPaths() report the drag in progress — DraggedPaths() being the
  // selection the grabbed row belongs to, relative to the top level — and
  // ConsumeDragEnded() hands the host the drag's end, once per end, with its
  // paths: |released| says the mouse released the drag — a drop — rather
  // than it being cancelled, Escape or a mouse-up the frames missed aside.
  // A drag starts by pressing a row that is already selected and moving past
  // the drag threshold: the drag moves that selection. Pressing an unselected
  // row, or empty space, leaves the gesture to box-selection, as it always
  // was, so the two never fight over the mouse.
  bool IsFileDragActive() const { return drag_active_; }
  const std::vector<std::string>& DraggedPaths() const { return drag_paths_; }
  bool ConsumeDragEnded(std::vector<std::string>& paths, bool& released);
  // Where in the row the drag's press landed, relative to its top-left, for
  // RenderDragGhostLabel()'s anchoring.
  ImVec2 DragGrabOffset() const { return drag_grab_offset_; }

  // Draws a file drag's label on |dl|: the dragged file's status letter and
  // path, as the row shows them, or how many files are dragged. The label is
  // placed so the point the mouse grabbed the row at — |grab_offset|, clamped
  // into the label — stays under the mouse, the way a dragged branch or tag
  // label follows the hand.
  void RenderDragGhostLabel(ImDrawList* dl,
                            const ImVec2& grab_offset,
                            const std::vector<std::string>& paths) const;

  // Expands or collapses all directories of the tree view, including ones
  // that arrive later, in this and other commits.
  void SetAllDirsOpen(bool open);

  // Overrides the tree/list view flag this list reads, for hosts that keep
  // their own setting (the commit window). Defaults to
  // settings.file_list_tree.
  void set_tree_view_flag(const bool* flag) { tree_view_flag_ = flag; }

  void Reset();

  // Returns the parent hashes of |commit| in order, read from the diff. Empty
  // if the diff is not showing |commit| (yet).
  std::vector<std::string> GetCommitParents(const std::string& commit) const;

 private:
  // Flag marking the selection storage ID of a directory row in the tree
  // view. Directory rows are not multi-select items, but a range selection
  // spanning them adds them. They are removed from the selection right away.
  static constexpr ImGuiID kDirRowIdFlag = 0x80000000u;

  void RenderFileRow(std::span<const FileEntry> files,
                     int index,
                     int row,
                     float text_offset,
                     const char* label,
                     bool is_multi,
                     bool is_unstaged,
                     bool is_staged);
  void RenderFileContextMenu(std::span<const FileEntry> files,
                             int index,
                             bool is_multi,
                             bool is_unstaged,
                             bool is_staged);

  // Maps a tree row to a selection storage ID: the file index, or the row
  // with kDirRowIdFlag set for a directory row.
  ImGuiID RowToStorageId(int row) const;
  // Applies multi-selection requests from ImGui to |multi_selection_|.
  void ApplySelectionRequests(ImGuiMultiSelectIO* ms_io, bool tree);

  // Adds files appended to the diff since the last call to the tree and
  // reflattens it if needed.
  void SyncTree(std::span<const FileEntry> files);

  // Advances the drag and drop state: a left press on a row waits for the
  // mouse to move past the drag threshold to become a drag of the selection
  // the row belongs to, which ends on the mouse's release. See the delegate's
  // drag methods.
  void UpdateDragState();

  Delegate& delegate_;
  FileListSource& source_;
  GitLog* git_log_;
  GitCmdRunner& runner_;
  PersistentSettings& settings_;
  bool multi_select_;
  // The tree/list view flag, which the host may point elsewhere.
  const bool* tree_view_flag_;

  // Renders one menu item per parent in |parents|, labeled with its short
  // hash and subject. Returns the 1-based index of the clicked parent, or 0.
  int ParentMenuItems(const std::vector<std::string>& parents) const;

  int selected_file_ = -1;
  int clicked_file_ = -1;
  int file_count_ = 0;
  bool scroll_file_list_ = false;

  // Drag and drop: the file index a left press landed on, waiting for the
  // mouse to move past the drag threshold, the drag once it has, and the
  // ended drag's paths and release, for ConsumeDragEnded().
  int drag_candidate_ = -1;
  bool drag_active_ = false;
  std::vector<std::string> drag_paths_;
  ImVec2 drag_grab_offset_;
  bool drag_ended_ = false;
  bool drag_ended_released_ = false;
  std::vector<std::string> drag_ended_paths_;

  // Keyed by file index in both views.
  ImGuiSelectionBasicStorage multi_selection_;

  // Tree view state. Built lazily and incrementally while in tree view.
  PathTree tree_;
};

#endif  // GEL_UI_DIFF_FILE_LIST_H
