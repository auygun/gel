// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/upper_panel/commit_context_menu.h"

#include "gel/ref_decorations.h"
#include "gel/ui/git_cmd_runner.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"

namespace {

// Runs "git <kind> <name> <start>", where |kind| is "tag" or "branch" and
// <name> is the text in |buf|. If it fails (e.g. the ref already exists),
// git's error is shown with an offer to force create the ref with "-f",
// which keeps an existing annotated tag annotated (see ForceTag()). Once the
// command has started, the input is cleared and the popup closes.
void CreateRef(GitCmdRunner& runner,
               const RefDecorations& ref_decorations,
               const ConfirmFn& confirm,
               const std::string& kind,
               char* buf,
               const std::string& start) {
  if (buf[0] == '\0')
    return;
  std::string name = buf;
  auto on_failure = [&runner, &ref_decorations, confirm, kind, name,
                     start](const std::string& error) {
    std::string msg = error.empty() ? "Command failed." : error;
    msg += "\n\nForce create " + kind + " '" + name + "' (git " + kind + " -f";
    if (kind == "tag" && ref_decorations.IsAnnotatedTag(name))
      msg += " -a, keeping its message";
    msg += ")?";
    confirm(kind + " failed", std::move(msg),
            [&runner, &ref_decorations, kind, name, start] {
              if (kind == "tag")
                ForceTag(runner, ref_decorations, name, start);
              else
                runner.Run({kind, "-f", name, start}, RefreshScope::kRefs);
            });
    return true;
  };
  if (!runner.Run({kind, name, start}, RefreshScope::kRefs,
                  std::move(on_failure)))
    return;
  buf[0] = '\0';
  ImGui::CloseCurrentPopup();
}

// Runs "git push <remote> refs/tags/<tag>". If it fails (e.g. the remote has
// another tag of that name, as after moving the tag), git's error is shown
// with an offer to force push the tag, replacing the remote's. Offered on any
// failure, as git's messages can be translated; git's error tells whether
// forcing helps.
void PushTag(GitCmdRunner& runner,
             const ConfirmFn& confirm,
             const std::string& remote,
             const std::string& tag) {
  // The full ref name keeps a branch of the same name from being pushed
  // instead.
  std::string ref = "refs/tags/" + tag;
  auto on_failure = [&runner, confirm, remote, tag,
                     ref](const std::string& error) {
    std::string msg = error.empty() ? "Command failed." : error;
    msg += "\n\nForce push tag '" + tag + "' to " + remote +
           ", replacing the remote's tag (git push " + remote + " +" + ref +
           ")? Clones that fetched the old tag keep it unless they fetch with "
           "--force.";
    // "+" forces this ref only.
    confirm("push failed", std::move(msg), [&runner, remote, ref] {
      runner.Run({"push", remote, "+" + ref}, RefreshScope::kRefs);
    });
    return true;
  };
  runner.Run({"push", remote, ref}, RefreshScope::kRefs, std::move(on_failure));
}

// Runs "git branch -m <branch> <new name>", where <new name> is the text in
// |buf|. If it fails (e.g. a branch with the new name exists), git's error is
// shown with an offer to force the rename with "-M". Once the command has
// started, the input is cleared and the popup closes.
void RenameBranch(GitCmdRunner& runner,
                  const ConfirmFn& confirm,
                  const std::string& branch,
                  char* buf) {
  if (buf[0] == '\0')
    return;
  std::string new_name = buf;
  auto on_failure = [&runner, confirm, branch,
                     new_name](const std::string& error) {
    std::string msg = error.empty() ? "Command failed." : error;
    msg += "\n\nForce rename branch '" + branch + "' to '" + new_name +
           "' (git branch -M)?";
    confirm("branch failed", std::move(msg), [&runner, branch, new_name] {
      runner.Run({"branch", "-M", branch, new_name}, RefreshScope::kRefs);
    });
    return true;
  };
  if (!runner.Run({"branch", "-m", branch, new_name}, RefreshScope::kRefs,
                  std::move(on_failure)))
    return;
  buf[0] = '\0';
  ImGui::CloseCurrentPopup();
}

}  // namespace

CommitContextMenu::CommitContextMenu(
    GitCmdRunner& runner,
    const RefDecorations& ref_decorations,
    std::function<void(const std::string&)> open_in_new_window,
    ConfirmFn confirm,
    std::function<void(const std::string& mode, const std::string& commit)>
        reset_to_commit)
    : runner_(runner),
      ref_decorations_(ref_decorations),
      open_in_new_window_(std::move(open_in_new_window)),
      confirm_(std::move(confirm)),
      reset_to_commit_(std::move(reset_to_commit)) {}

bool CommitContextMenu::RenderCommitMenu(const std::string& commit,
                                         const std::string& subject,
                                         const ImVec2& window_padding,
                                         const ImVec2& item_spacing) {
  bool open = false;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, window_padding);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, item_spacing);
  if (ImGui::BeginPopupContextItem()) {
    open = true;
    bool busy = runner_.IsBusy();
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    ImGuiID tag_id = win->GetID("##create_tag");
    ImGuiID branch_id = win->GetID("##create_branch");
    // Save input focus state before submenus that might steal it.
    ImGuiID saved_active = g.ActiveId;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##ctx_menu_esc"),
                         ImGuiInputFlags_LockThisFrame);
      ImGui::CloseCurrentPopup();
    }
    if (ImGui::MenuItem("Revert", nullptr, false, !busy))
      runner_.Run({"revert", "--no-edit", commit});
    if (ImGui::BeginMenu("Cherry-pick", !busy)) {
      if (ImGui::MenuItem("Commit"))
        runner_.Run({"cherry-pick", commit});
      if (ImGui::MenuItem("No-commit"))
        runner_.Run({"cherry-pick", "--no-commit", commit});
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Interactive rebase", !busy)) {
      if (ImGui::MenuItem("Autosquash"))
        runner_.Run({"rebase", "-i", "--autosquash", commit});
      if (ImGui::MenuItem("No-autosquash"))
        runner_.Run({"rebase", "-i", "--no-autosquash", commit});
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Reset", !runner_.IsCommandBusy())) {
      if (ImGui::MenuItem("Soft"))
        reset_to_commit_("--soft", commit);
      if (ImGui::MenuItem("Mixed"))
        reset_to_commit_("--mixed", commit);
      if (ImGui::MenuItem("Hard"))
        reset_to_commit_("--hard", commit);
      ImGui::EndMenu();
    }
    // Restore input focus if a submenu stole it.
    if (saved_active != 0 && g.ActiveId != saved_active &&
        (saved_active == tag_id || saved_active == branch_id)) {
      g.ActiveId = saved_active;
      g.ActiveIdIsAlive = saved_active;
      g.ActiveIdWindow = win;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Copy commit subject"))
      ImGui::SetClipboardText(subject.c_str());
    ImGui::Separator();
    float input_area_top = ImGui::GetCursorScreenPos().y;
    ImGui::BeginDisabled(busy);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    if (ImGui::InputTextWithHint("##create_tag", "New tag name",
                                 tag_create_input_, sizeof(tag_create_input_),
                                 ImGuiInputTextFlags_EnterReturnsTrue)) {
      CreateRef(runner_, ref_decorations_, confirm_, "tag", tag_create_input_,
                commit);
    }
    ImGui::SameLine();
    if (ImGui::Button("Create tag"))
      CreateRef(runner_, ref_decorations_, confirm_, "tag", tag_create_input_,
                commit);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    if (ImGui::InputTextWithHint("##create_branch", "New branch name",
                                 branch_create_input_,
                                 sizeof(branch_create_input_),
                                 ImGuiInputTextFlags_EnterReturnsTrue)) {
      CreateRef(runner_, ref_decorations_, confirm_, "branch",
                branch_create_input_, commit);
    }
    ImGui::SameLine();
    if (ImGui::Button("Create branch"))
      CreateRef(runner_, ref_decorations_, confirm_, "branch",
                branch_create_input_, commit);
    ImGui::EndDisabled();
    // Close child submenus when the mouse is in the input/button area
    // so they don't block hover and click on the controls.
    {
      int level = g.BeginPopupStack.Size;
      if ((int)g.OpenPopupStack.Size > level && g.IO.MousePos.x >= win->Pos.x &&
          g.IO.MousePos.x < win->Pos.x + win->Size.x &&
          g.IO.MousePos.y >= input_area_top &&
          g.IO.MousePos.y < ImGui::GetCursorScreenPos().y)
        ImGui::ClosePopupToLevel(level, true);
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(2);
  return open;
}

void ForceTag(GitCmdRunner& runner,
              const RefDecorations& ref_decorations,
              const std::string& name,
              const std::string& commit) {
  if (ref_decorations.IsAnnotatedTag(name)) {
    // Replacing an annotated tag, git fills in the editor with the old tag's
    // message (without its signature, which signed the old commit), and the
    // ":" editor takes it as is. So the tag keeps its message, rather than
    // becoming a lightweight tag. "verbatim" keeps lines starting with "#".
    // The tagger and date become the current ones.
    runner.Run({"tag", "-f", "-a", "--cleanup=verbatim", name, commit},
               RefreshScope::kRefs, {}, {{"GIT_EDITOR", ":"}});
  } else {
    runner.Run({"tag", "-f", name, commit}, RefreshScope::kRefs);
  }
}

void RenderTagMenuItems(
    GitCmdRunner& runner,
    const RefDecorations& ref_decorations,
    const std::string& tag_name,
    const std::string& commit,
    char* create_buf,
    size_t create_buf_size,
    const std::function<void(const std::string&)>& open_in_new_window,
    const ConfirmFn& confirm) {
  ImGuiContext& g = *ImGui::GetCurrentContext();
  ImGuiWindow* win = ImGui::GetCurrentWindow();
  ImGuiID create_id = win->GetID("##create_tag");
  ImGuiID saved_active = g.ActiveId;

  // Not "v1" if a branch is named so too, which checkout would take.
  std::string rev =
      ref_decorations.RevisionName(GitRefs::Ref::Kind::kTag, tag_name);
  bool busy = runner.IsBusy();
  if (ImGui::MenuItem("Checkout (detached)", nullptr, false, !busy))
    runner.Run({"checkout", "--detach", rev});
  if (ImGui::BeginMenu("Reset", !runner.IsCommandBusy())) {
    if (ImGui::MenuItem("Soft"))
      runner.Run({"reset", "--soft", rev});
    if (ImGui::MenuItem("Mixed"))
      runner.Run({"reset", "--mixed", rev});
    if (ImGui::MenuItem("Hard"))
      runner.Run({"reset", "--hard", rev});
    ImGui::EndMenu();
  }
  // Known once "git remote" has listed them, so nothing is disabled before.
  bool no_remotes =
      ref_decorations.remotes_known() && ref_decorations.remotes().empty();
  if (ImGui::BeginMenu("Push", !no_remotes && !runner.IsCommandBusy())) {
    for (const auto& remote : ref_decorations.remotes()) {
      if (ImGui::MenuItem(("To " + remote).c_str()))
        PushTag(runner, confirm, remote, tag_name);
    }
    ImGui::EndMenu();
  }
  if (saved_active != 0 && g.ActiveId != saved_active &&
      saved_active == create_id) {
    g.ActiveId = saved_active;
    g.ActiveIdIsAlive = saved_active;
    g.ActiveIdWindow = win;
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Copy tag name"))
    ImGui::SetClipboardText(tag_name.c_str());
  if (ImGui::MenuItem("Open in new window"))
    open_in_new_window(rev);
  ImGui::Separator();
  float input_area_top = ImGui::GetCursorScreenPos().y;
  ImGui::BeginDisabled(busy);
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
  if (ImGui::InputTextWithHint("##create_tag", "New tag name", create_buf,
                               create_buf_size,
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    CreateRef(runner, ref_decorations, confirm, "tag", create_buf, commit);
  }
  ImGui::SameLine();
  if (ImGui::Button("Create tag"))
    CreateRef(runner, ref_decorations, confirm, "tag", create_buf, commit);
  ImGui::EndDisabled();
  {
    int level = g.BeginPopupStack.Size;
    if ((int)g.OpenPopupStack.Size > level && g.IO.MousePos.x >= win->Pos.x &&
        g.IO.MousePos.x < win->Pos.x + win->Size.x &&
        g.IO.MousePos.y >= input_area_top &&
        g.IO.MousePos.y < ImGui::GetCursorScreenPos().y)
      ImGui::ClosePopupToLevel(level, true);
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Delete tag", nullptr, false, !busy))
    runner.Run({"tag", "-d", tag_name}, RefreshScope::kRefs);
}

void CommitContextMenu::RenderTagMenu(int index,
                                      const std::string& tag_name,
                                      const std::string& commit,
                                      const ImVec2& window_padding,
                                      const ImVec2& item_spacing) {
  char popup_id[32];
  snprintf(popup_id, sizeof(popup_id), "##tag_ctx_%d", index);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, window_padding);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, item_spacing);
  if (ImGui::BeginPopupContextItem(popup_id)) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##tag_esc"),
                         ImGuiInputFlags_LockThisFrame);
      ImGui::CloseCurrentPopup();
    }
    RenderTagMenuItems(runner_, ref_decorations_, tag_name, commit,
                       tag_create_input_, sizeof(tag_create_input_),
                       open_in_new_window_, confirm_);
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(2);
}

void CommitContextMenu::RenderCollapsedTagMenu(
    const std::vector<std::string>& tags,
    const std::string& commit,
    const ImVec2& window_padding,
    const ImVec2& item_spacing) {
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, window_padding);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, item_spacing);
  if (ImGui::BeginPopupContextItem("##collapsed_tag_ctx")) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##tag_esc"),
                         ImGuiInputFlags_LockThisFrame);
      ImGui::CloseCurrentPopup();
    }
    for (const auto& tag_name : tags) {
      if (ImGui::BeginMenu(tag_name.c_str())) {
        RenderTagMenuItems(runner_, ref_decorations_, tag_name, commit,
                           tag_create_input_, sizeof(tag_create_input_),
                           open_in_new_window_, confirm_);
        ImGui::EndMenu();
      }
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(2);
}

namespace {

// Renders the items of RenderBranchMenuItems(). |upstream_create_buf| is the
// "create branch" input of the |upstream| submenu, unused if it is empty.
void RenderBranchMenuItemsImpl(
    GitCmdRunner& runner,
    const RefDecorations& ref_decorations,
    const std::string& branch_name,
    bool is_remote,
    bool is_head,
    const std::string& upstream,
    char* rename_buf,
    size_t rename_buf_size,
    char* create_buf,
    size_t create_buf_size,
    char* upstream_create_buf,
    size_t upstream_create_buf_size,
    const std::function<void(const std::string&)>& open_in_new_window,
    const ConfirmFn& confirm) {
  ImGuiContext& g = *ImGui::GetCurrentContext();
  ImGuiWindow* win = ImGui::GetCurrentWindow();
  ImGuiID rename_id = win->GetID("##rename_branch");
  ImGuiID create_id = win->GetID("##create_branch");
  // Save input focus state before submenus that might steal it.
  ImGuiID saved_active = g.ActiveId;

  // Not "v1" if a tag is named so too, which git would take. Checkout takes
  // the branch, and checking out a full name would detach HEAD.
  std::string rev =
      ref_decorations.RevisionName(is_remote ? GitRefs::Ref::Kind::kRemoteBranch
                                             : GitRefs::Ref::Kind::kBranch,
                                   branch_name);
  bool busy = runner.IsBusy();
  if (ImGui::MenuItem("Checkout", nullptr, false,
                      !busy && !is_head && !is_remote))
    runner.Run({"checkout", branch_name});
  if (ImGui::MenuItem("Rebase", nullptr, false, !busy && !is_head))
    runner.Run({"rebase", rev});
  if (ImGui::BeginMenu("Merge", !busy && !is_head)) {
    if (ImGui::MenuItem("Merge"))
      runner.Run({"merge", rev});
    if (ImGui::MenuItem("No-ff"))
      runner.Run({"merge", "--no-ff", rev});
    if (ImGui::MenuItem("FF-only"))
      runner.Run({"merge", "--ff-only", rev});
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Reset", !runner.IsCommandBusy())) {
    if (ImGui::MenuItem("Soft"))
      runner.Run({"reset", "--soft", rev});
    if (ImGui::MenuItem("Mixed"))
      runner.Run({"reset", "--mixed", rev});
    if (ImGui::MenuItem("Hard"))
      runner.Run({"reset", "--hard", rev});
    ImGui::EndMenu();
  }
  if (!upstream.empty()) {
    ImGui::Separator();
    if (ImGui::BeginMenu(upstream.c_str())) {
      // Renaming remote-tracking branches is disabled, so their rename input
      // stays empty.
      char no_rename[1] = {};
      RenderBranchMenuItemsImpl(runner, ref_decorations, upstream, true, false,
                                {}, no_rename, sizeof(no_rename),
                                upstream_create_buf, upstream_create_buf_size,
                                nullptr, 0, open_in_new_window, confirm);
      ImGui::EndMenu();
    }
  }
  // Restore input focus if a submenu stole it.
  if (saved_active != 0 && g.ActiveId != saved_active &&
      (saved_active == rename_id || saved_active == create_id)) {
    g.ActiveId = saved_active;
    g.ActiveIdIsAlive = saved_active;
    g.ActiveIdWindow = win;
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Copy branch name"))
    ImGui::SetClipboardText(branch_name.c_str());
  if (ImGui::MenuItem("Open in new window"))
    open_in_new_window(rev);
  ImGui::Separator();
  float input_area_top = ImGui::GetCursorScreenPos().y;
  ImGui::BeginDisabled(is_remote || busy);
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
  if (ImGui::InputTextWithHint("##rename_branch", "New name", rename_buf,
                               rename_buf_size,
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    RenameBranch(runner, confirm, branch_name, rename_buf);
  }
  ImGui::SameLine();
  if (ImGui::Button("Rename"))
    RenameBranch(runner, confirm, branch_name, rename_buf);
  ImGui::EndDisabled();
  ImGui::BeginDisabled(busy);
  ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
  if (ImGui::InputTextWithHint("##create_branch", "New branch name", create_buf,
                               create_buf_size,
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    CreateRef(runner, ref_decorations, confirm, "branch", create_buf, rev);
  }
  ImGui::SameLine();
  if (ImGui::Button("Create branch"))
    CreateRef(runner, ref_decorations, confirm, "branch", create_buf, rev);
  ImGui::EndDisabled();
  // Close child submenus when the mouse is in the input/button area
  // so they don't block hover and click on the controls.
  {
    int level = g.BeginPopupStack.Size;
    if ((int)g.OpenPopupStack.Size > level && g.IO.MousePos.x >= win->Pos.x &&
        g.IO.MousePos.x < win->Pos.x + win->Size.x &&
        g.IO.MousePos.y >= input_area_top &&
        g.IO.MousePos.y < ImGui::GetCursorScreenPos().y)
      ImGui::ClosePopupToLevel(level, true);
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Delete branch", nullptr, false,
                      !busy && !is_head && !is_remote))
    runner.Run({"branch", "-D", branch_name}, RefreshScope::kRefs);
}

}  // namespace

void RenderBranchMenuItems(
    GitCmdRunner& runner,
    const RefDecorations& ref_decorations,
    const std::string& branch_name,
    bool is_remote,
    bool is_head,
    const std::string& upstream,
    BranchMenuInputs& inputs,
    const std::function<void(const std::string&)>& open_in_new_window,
    const ConfirmFn& confirm) {
  RenderBranchMenuItemsImpl(
      runner, ref_decorations, branch_name, is_remote, is_head, upstream,
      inputs.rename, sizeof(inputs.rename), inputs.create,
      sizeof(inputs.create), inputs.upstream_create,
      sizeof(inputs.upstream_create), open_in_new_window, confirm);
}

void CommitContextMenu::RenderBranchMenu(int index,
                                         const std::string& branch_name,
                                         bool is_remote,
                                         const std::string& head_branch,
                                         const ImVec2& window_padding,
                                         const ImVec2& item_spacing) {
  char popup_id[32];
  snprintf(popup_id, sizeof(popup_id), "##branch_ctx_%d", index);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, window_padding);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, item_spacing);
  if (ImGui::BeginPopupContextItem(popup_id)) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##branch_esc"),
                         ImGuiInputFlags_LockThisFrame);
      ImGui::CloseCurrentPopup();
    }
    // Remote-tracking branches are on their own label.
    const std::string& upstream =
        is_remote ? std::string() : ref_decorations_.GetUpstream(branch_name);
    RenderBranchMenuItems(runner_, ref_decorations_, branch_name, is_remote,
                          branch_name == head_branch, upstream, branch_inputs_,
                          open_in_new_window_, confirm_);
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(2);
}
