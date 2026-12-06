// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_REPO_MENU_H
#define GEL_UI_REPO_MENU_H

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class GitCmdRunner;
class GitRepo;
class PersistentSettings;
class RefDecorations;

// The menu of repository-wide commands (pull, push, fetch, stash, ...)
// behind the hamburger button at the right end of the toolbar.
class RepoMenu {
 public:
  class Delegate {
   public:
    virtual ~Delegate() = default;
    // See FileList::Delegate.
    virtual bool IsSubmoduleCheckedOut(const std::string& path) const = 0;
    virtual void OnOpenSubmoduleRequested(const std::string& path) = 0;
    // Asks the user to confirm |message| before running |on_confirm|.
    virtual void OnConfirmationRequested(std::string_view title,
                                         std::string message,
                                         std::function<void()> on_confirm) = 0;
  };

  RepoMenu(Delegate& delegate,
           GitCmdRunner& runner,
           GitRepo& git_repo,
           const RefDecorations& ref_decorations,
           PersistentSettings& settings);

  // Renders the button, and the menu while it's open. |any_toolbar_hovered|
  // and |tooltip_suppressed| are as for ItemTooltip().
  void Render(bool& any_toolbar_hovered, bool tooltip_suppressed);

  // Sets the checked-out branch, or the commit when |head_detached|, and
  // re-queries the remotes, the submodules and the branch's upstream in the
  // background.
  void SetHead(const std::string& head_label, bool head_detached);

 private:
  // The submenu of submodules: updating them all, and each opening it in a
  // new window. |tooltip| shows a tooltip for the last item.
  // |update_disabled|, if set, is why updating is disabled.
  void RenderSubmodulesMenu(const std::function<void(const char*)>& tooltip,
                            const char* update_disabled);

  Delegate& delegate_;
  GitCmdRunner& runner_;
  GitRepo& git_repo_;
  const RefDecorations& ref_decorations_;
  PersistentSettings& settings_;

  std::string head_label_;
  bool head_detached_ = false;
  // Names of the remotes, as listed by "git remote".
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

#endif  // GEL_UI_REPO_MENU_H
