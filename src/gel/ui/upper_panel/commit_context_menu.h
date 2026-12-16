// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_UPPER_PANEL_COMMIT_CONTEXT_MENU_H
#define GEL_UI_UPPER_PANEL_COMMIT_CONTEXT_MENU_H

#include <functional>
#include <string>
#include <string_view>
#include <vector>

class GitCmdRunner;
class RefDecorations;
struct ImVec2;

// Asks the user to confirm |message| before running |on_confirm|.
using ConfirmFn = std::function<void(std::string_view title,
                                     std::string message,
                                     std::function<void()> on_confirm)>;

// Runs "git tag -f <name> <commit>", which moves tag |name| to |commit| or
// creates it there. An annotated tag stays annotated and keeps its message.
void ForceTag(GitCmdRunner& runner,
              const RefDecorations& ref_decorations,
              const std::string& name,
              const std::string& commit);

// Renders the standard set of tag context menu items (checkout, reset, push,
// copy, open in new window, create, delete). Used by both single and collapsed
// tag menus.
void RenderTagMenuItems(
    GitCmdRunner& runner,
    const RefDecorations& ref_decorations,
    const std::string& tag_name,
    const std::string& commit,
    char* create_buf,
    size_t create_buf_size,
    const std::function<void(const std::string&)>& open_in_new_window,
    const ConfirmFn& confirm);

// Text input buffers of a branch context menu, and of the submenu of the
// remote-tracking branch it tracks.
struct BranchMenuInputs {
  char rename[128] = {};
  char create[128] = {};
  char upstream_create[128] = {};
};

// Renders the standard set of branch context menu items used by both the
// commit history branch labels and the toolbar branch popup. If |upstream|,
// the remote-tracking branch a local branch tracks, is not empty, it gets a
// submenu with the same items for it.
void RenderBranchMenuItems(
    GitCmdRunner& runner,
    const RefDecorations& ref_decorations,
    const std::string& branch_name,
    bool is_remote,
    bool is_head,
    const std::string& upstream,
    BranchMenuInputs& inputs,
    const std::function<void(const std::string&)>& open_in_new_window,
    const ConfirmFn& confirm);

// Context menus for the commit history table: commit row right-click menu,
// tag label menus, and branch label menus.
class CommitContextMenu {
 public:
  // |reset_to_commit| is called with the mode ("--soft", "--mixed" or
  // "--hard") and the commit when a commit row's reset is chosen.
  CommitContextMenu(
      GitCmdRunner& runner,
      const RefDecorations& ref_decorations,
      std::function<void(const std::string&)> open_in_new_window,
      ConfirmFn confirm,
      std::function<void(const std::string& mode, const std::string& commit)>
          reset_to_commit);

  // Renders the right-click context menu for a commit row. Returns true if the
  // popup is open.
  bool RenderCommitMenu(const std::string& commit,
                        const std::string& subject,
                        const ImVec2& window_padding,
                        const ImVec2& item_spacing);

  // Renders context menu for a single tag label.
  void RenderTagMenu(int index,
                     const std::string& tag_name,
                     const std::string& commit,
                     const ImVec2& window_padding,
                     const ImVec2& item_spacing);

  // Renders context menu for collapsed tags.
  void RenderCollapsedTagMenu(const std::vector<std::string>& tags,
                              const std::string& commit,
                              const ImVec2& window_padding,
                              const ImVec2& item_spacing);

  // Renders context menu for a branch label.
  void RenderBranchMenu(int index,
                        const std::string& branch_name,
                        bool is_remote,
                        const std::string& head_branch,
                        const ImVec2& window_padding,
                        const ImVec2& item_spacing);

 private:
  GitCmdRunner& runner_;
  const RefDecorations& ref_decorations_;
  std::function<void(const std::string&)> open_in_new_window_;
  ConfirmFn confirm_;
  std::function<void(const std::string&, const std::string&)> reset_to_commit_;
  char tag_create_input_[128] = {};
  char branch_create_input_[128] = {};
  BranchMenuInputs branch_inputs_;
};

#endif  // GEL_UI_UPPER_PANEL_COMMIT_CONTEXT_MENU_H
