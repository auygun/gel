// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_TOOLBAR_H
#define GEL_UI_TOOLBAR_H

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "gel/persistent_settings.h"
#include "gel/ui/commit_search_mode.h"
#include "gel/ui/modules/search_bar.h"
#include "gel/ui/upper_panel/commit_context_menu.h"
#include "third_party/imgui/imgui/imgui.h"

class GitCmdRunner;
class GitRepo;
class PersistentSettings;
class RefDecorations;

// Toolbar rendered at the top of the main window.
class Toolbar {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    virtual void SelectCommitByHash(std::string_view query) = 0;
    virtual int GetTotalRowCount() const = 0;
    virtual int GetSelectedRowIndex() const = 0;
    virtual void OnRefreshRequested() = 0;
    virtual void OnSettingsRequested() = 0;
    // Steps to the next commit matching search_term() in |direction|.
    virtual void OnSearchRequested(int direction) = 0;
    virtual void OnHelpRequested() = 0;
    virtual bool HasDiffPathFilter() const = 0;
    virtual bool HasLogPathFilter() const = 0;
    virtual void OnClearPathFilterRequested() = 0;
    // Shows |view| in the lower panel.
    virtual void OnLowerViewRequested(LowerView view) = 0;
    virtual LowerView GetLowerView() const = 0;
    virtual void OnBranchSwitchRequested(const std::string& branch) = 0;
    // See FileList::Delegate.
    virtual bool IsSubmoduleCheckedOut(const std::string& path) const = 0;
    virtual void OnOpenSubmoduleRequested(const std::string& path) = 0;
    virtual void OnConsoleWindowRequested() = 0;
    // Asks the user to confirm |message| before running |on_confirm|.
    virtual void OnConfirmationRequested(std::string_view title,
                                         std::string message,
                                         std::function<void()> on_confirm) = 0;
    // Asks for another frame, for a transient message with nothing else
    // keeping the window redrawing.
    virtual void OnKeepDrawingRequested() = 0;
    // The diff content's search field, which Tab / Shift+Tab cycle to after
    // the toolbar's own fields while it is shown.
    virtual bool IsDiffSearchShown() const = 0;
    virtual bool IsDiffSearchFocused() const = 0;
    virtual void FocusDiffSearch() = 0;
  };

  Toolbar(Delegate& delegate,
          GitCmdRunner& runner,
          GitRepo& git_repo,
          const RefDecorations& ref_decorations,
          PersistentSettings& settings);

  // |search_matches| and |search_progress| report the state of the commit
  // search for search_term(); see SearchBar::Options.
  void Update(const SearchBar::MatchState& search_matches,
              float search_progress);

  const std::string& search_term() const { return search_term_; }

  // What the commit search matches search_term() against. Not persisted:
  // every start begins with kContaining.
  CommitSearchMode search_mode() const { return search_mode_; }

  // Puts |term| in the search field and switches to |mode|, as if the user
  // had typed it.
  void SetSearch(const std::string& term, CommitSearchMode mode);

  // Write a commit hash into the search input field.
  void SetCommitInput(const std::string& commit);

  // Re-reads HEAD and in-progress task state from the .git directory.
  void UpdateHeadStatus();

 private:
  // The menu of repository-wide commands (pull, fetch, ...) behind the
  // hamburger button at the right end of the toolbar.
  void RenderRepoMenu(bool& any_toolbar_hovered);
  // The repository menu's submenu of submodules: updating them all, and each
  // opening it in a new window. |tooltip| shows a tooltip for the last item.
  // |update_disabled|, if set, is why updating is disabled.
  void RenderSubmodulesMenu(const std::function<void(const char*)>& tooltip,
                            const char* update_disabled);

  Delegate& delegate_;
  GitCmdRunner& runner_;
  GitRepo& git_repo_;
  const RefDecorations& ref_decorations_;
  PersistentSettings& settings_;

  static constexpr int kCommitInputSize = 41;
  char commit_input_[kCommitInputSize] = {};

  SearchBar search_bar_;

  std::string pending_commit_input_;
  bool commit_input_changed_ = false;
  bool focus_input_ = false;
  // Fields Tab / Shift+Tab cycle through, in order.
  enum class Field { kNone = -1, kCommit, kSearch, kDiffSearch };
  Field active_field_ = Field::kNone;
  bool tooltip_suppressed_ = false;
  // Width of the toolbar's widgets as of the last frame, before the branch
  // name, which is truncated to fit in the room they leave.
  float widgets_width_ = 0.0f;

  std::string search_term_;
  CommitSearchMode search_mode_ = CommitSearchMode::kContaining;
  // How long the mode's name shows under its button after Ctrl+M, and until
  // when (ImGui time).
  static constexpr double kModeFlashSeconds = 1.5;
  double mode_flash_until_ = 0.0;
  std::string head_label_;
  bool head_detached_ = false;
  std::vector<std::string> local_branches_;
  BranchMenuInputs branch_inputs_;
  std::filesystem::path common_git_dir_;
  // Names of the remotes, as listed by "git remote", for the fetch menu.
  std::vector<std::string> remotes_;
  // Set once "git remote" has listed |remotes_|.
  bool remotes_known_ = false;
  // Whether the checked-out branch has an upstream to pull from, i.e.
  // branch.<name>.merge is set. Assumed until queried.
  bool head_has_upstream_ = true;
  // Paths of the submodules relative to the top level, as listed in
  // .gitmodules, sorted.
  std::vector<std::string> submodules_;
  // Dropped by replies of background queries outliving this object.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

#endif  // GEL_UI_TOOLBAR_H
