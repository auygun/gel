// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/repo_menu.h"

#include <algorithm>
#include <cctype>
#include <optional>

#include "base/exec.h"
#include "gel/git_repo.h"
#include "gel/persistent_settings.h"
#include "gel/ref_decorations.h"
#include "gel/ui/git_cmd_runner.h"
#include "gel/ui/icons.h"
#include "gel/ui/utils.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"
#include "third_party/kaliber/base/thread_pool.h"

namespace {

// Runs git with |args| in |toplevel| (the current directory when empty), and
// returns its output, or nothing if it fails. Blocks: for background threads.
std::optional<std::string> RunGit(const std::filesystem::path& toplevel,
                                  const std::vector<std::string>& args) {
  std::vector<std::string> cmd = {"git"};
  if (!toplevel.empty())
    cmd.insert(cmd.end(), {"-C", toplevel.string()});
  cmd.insert(cmd.end(), args.begin(), args.end());
  Exec exec;
  if (!exec.Start(cmd))
    return std::nullopt;
  while (exec.Poll()) {
  }
  if (exec.GetStatus() != Exec::Status::EXITED || exec.GetResult() != 0)
    return std::nullopt;
  return std::move(exec.GetOut());
}

}  // namespace

RepoMenu::RepoMenu(Delegate& delegate,
                   GitCmdRunner& runner,
                   GitRepo& git_repo,
                   const RefDecorations& ref_decorations,
                   PersistentSettings& settings)
    : delegate_(delegate),
      runner_(runner),
      git_repo_(git_repo),
      ref_decorations_(ref_decorations),
      settings_(settings) {}

void RepoMenu::SetHead(const std::string& head_label, bool head_detached) {
  // Until known, a newly checked-out branch is assumed to have an upstream.
  if (head_label != head_label_)
    head_has_upstream_ = true;
  head_label_ = head_label;
  head_detached_ = head_detached;

  std::filesystem::path toplevel = git_repo_.toplevel();
  std::weak_ptr<bool> alive = alive_;
  // Whether the checked-out branch has an upstream to pull from. "git pull"
  // needs branch.<name>.merge, which may name a local branch as well as a
  // remote one, so the remote-tracking branches don't tell.
  if (!head_detached_ && !head_label_.empty()) {
    std::string branch = head_label_;
    base::ThreadPool::Get().PostTaskAndReplyWithResult<bool>(
        HERE,
        [toplevel, branch]() -> bool {
          return RunGit(toplevel,
                        {"config", "--get-all", "branch." + branch + ".merge"})
              .has_value();
        },
        [this, alive, branch](bool has_upstream) {
          // Dropped if another branch has been checked out since.
          if (!alive.expired() && branch == head_label_)
            head_has_upstream_ = has_upstream;
        });
  }
  // List the submodules.
  base::ThreadPool::Get().PostTaskAndReplyWithResult<std::vector<std::string>>(
      HERE,
      [toplevel]() -> std::vector<std::string> {
        // With -z, each entry is the key, a newline, then the value (the
        // path, which may contain spaces) and a NUL. There's no .gitmodules,
        // and the command fails, in a repository without submodules.
        std::optional<std::string> out =
            RunGit(toplevel, {"config", "-z", "-f", ".gitmodules",
                              "--get-regexp", "^submodule\\..*\\.path$"});
        if (!out)
          return {};
        std::vector<std::string> paths;
        size_t pos = 0;
        while (pos < out->size()) {
          size_t end = out->find('\0', pos);
          if (end == std::string::npos)
            end = out->size();
          size_t nl = out->find('\n', pos);
          if (nl < end && nl + 1 < end)
            paths.push_back(out->substr(nl + 1, end - nl - 1));
          pos = end + 1;
        }
        std::sort(paths.begin(), paths.end());
        return paths;
      },
      [this, alive](std::vector<std::string> paths) {
        if (!alive.expired())
          submodules_ = std::move(paths);
      });
}

void RepoMenu::Render(bool& any_toolbar_hovered, bool tooltip_suppressed) {
  float frame_h = ImGui::GetFrameHeight();
  if (ImGui::Button("##repo_menu", ImVec2(frame_h, frame_h)))
    ImGui::OpenPopup("##repo_menu_popup");
  DrawHamburgerIcon();
  ItemTooltip("Repository commands", any_toolbar_hovered, tooltip_suppressed);

  // Right-aligned under the button, which is at the right edge of the window.
  ImGui::SetNextWindowPos(
      ImVec2(ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y),
      ImGuiCond_Always, ImVec2(1.0f, 0.0f));
  if (!ImGui::BeginPopup("##repo_menu_popup"))
    return;
  if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##repo_menu_esc"),
                       ImGuiInputFlags_LockThisFrame);
    ImGui::CloseCurrentPopup();
  }

  auto tooltip = [](const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal |
                             ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip("%s", text);
  };

  // Commands changing the working tree are disabled during a cherry-pick,
  // rebase, etc., which they would get in the way of.
  bool busy = runner_.IsBusy();
  bool cmd_busy = runner_.IsCommandBusy();
  // Why the commands disabled while |cmd_busy| or |busy| are, for their
  // tooltips.
  constexpr const char* kCmdBusyReason = "A git command is running";
  std::string busy_reason;
  if (cmd_busy) {
    busy_reason = kCmdBusyReason;
  } else if (busy) {
    std::string task = GetTaskName(runner_.task());
    for (char& c : task)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    busy_reason = "A " + task +
                  " is in progress: continue or abort it in the console (F7)";
  }

  if (ImGui::MenuItem("Commit...", "Ctrl+B"))
    delegate_.OnCommitWindowRequested();
  tooltip("Stage, unstage and commit changes, git-gui style");
  ImGui::Separator();

  const std::vector<std::string>& remotes = ref_decorations_.remotes();
  // Known once "git remote" has listed them, so nothing is disabled before.
  bool no_remotes = ref_decorations_.remotes_known() && remotes.empty();
  constexpr const char* kNoRemotesReason = "No remotes";

  // Lasting reasons come before the command or task, which will end.
  const char* pull_disabled =
      head_detached_ ? "HEAD is detached: check out a branch to pull into"
      : !head_has_upstream_
          ? (no_remotes ? "The branch has no upstream to pull from"
                        : "The branch has no upstream to pull from: Push > "
                          "To <remote> sets one")
      : busy ? busy_reason.c_str()
             : nullptr;
  bool pull_open = ImGui::BeginMenu("Pull", !pull_disabled);
  if (pull_disabled)
    tooltip(pull_disabled);
  if (pull_open) {
    struct PullMode {
      const char* label;
      std::vector<std::string> args;
      const char* tooltip;
    };
    const PullMode kPullModes[] = {
        {"Pull", {"pull"}, "git pull"},
        {"Rebase", {"pull", "--rebase"}, "git pull --rebase"},
        {"FF-only", {"pull", "--ff-only"}, "git pull --ff-only"},
    };
    for (const auto& mode : kPullModes) {
      if (ImGui::MenuItem(mode.label)) {
        // A pull stopped by conflicts leaves a merge or rebase in progress,
        // for the console to continue or abort.
        runner_.Run(mode.args, RefreshScope::kFull, [this](const std::string&) {
          runner_.UpdateTaskState();
          return false;
        });
      }
      tooltip(mode.tooltip);
    }
    ImGui::EndMenu();
  }

  const char* push_disabled =
      head_detached_ ? "HEAD is detached: check out a branch to push"
      : no_remotes   ? kNoRemotesReason
      : cmd_busy     ? kCmdBusyReason
                     : nullptr;
  bool push_open = ImGui::BeginMenu("Push", !push_disabled);
  if (push_disabled)
    tooltip(push_disabled);
  if (push_open) {
    const std::string& upstream = ref_decorations_.GetUpstream(head_label_);
    if (!upstream.empty()) {
      if (ImGui::MenuItem("Push"))
        runner_.Run({"push"}, RefreshScope::kRefs);
      // Not naming where: that's for the push config to say (see below).
      tooltip("git push");
      if (ImGui::MenuItem("Force with lease...")) {
        // Not naming what is overwritten: like any "git push", it pushes
        // what the push config selects, which may be another branch than the
        // upstream, or several branches.
        delegate_.OnConfirmationRequested(
            "Force Push?",
            "Run git push --force-with-lease?\n\nCommits on the remote that "
            "are not in your branches will be lost. The push is refused if "
            "the remote has changed since it was last fetched.",
            [this]() {
              runner_.Run({"push", "--force-with-lease"}, RefreshScope::kRefs);
            });
      }
      tooltip("git push --force-with-lease");
    } else {
      // Without an upstream, a plain push fails. Push to a branch of the same
      // name on the chosen remote, and make that the upstream.
      if (remotes.empty())
        ImGui::TextDisabled("No remotes");
      for (const auto& remote : remotes) {
        std::string label = "To " + remote;
        if (ImGui::MenuItem(label.c_str()))
          runner_.Run({"push", "--set-upstream", remote, "HEAD"},
                      RefreshScope::kRefs);
        std::string push_tooltip = "git push --set-upstream ";
        push_tooltip += remote;
        push_tooltip += " HEAD\nPushes to ";
        push_tooltip += remote;
        push_tooltip += '/';
        push_tooltip += head_label_;
        push_tooltip += " and tracks it";
        tooltip(push_tooltip.c_str());
      }
    }
    ImGui::EndMenu();
  }

  const char* fetch_disabled = no_remotes ? kNoRemotesReason
                               : cmd_busy ? kCmdBusyReason
                                          : nullptr;
  bool has_submodules = !submodules_.empty();
  bool fetch_open = ImGui::BeginMenu("Fetch", !fetch_disabled);
  if (fetch_disabled)
    tooltip(fetch_disabled);
  if (fetch_open) {
    // Skipping submodules is offered only in a repository with any. The
    // setting, shared by all repositories, is ignored where it isn't shown.
    bool skip_submodules = has_submodules && settings_.fetch_skip_submodules;
    auto fetch_item = [&](const char* label,
                          std::initializer_list<std::string> rest) {
      std::vector<std::string> args = {"fetch"};
      if (settings_.fetch_prune)
        args.emplace_back("--prune");
      if (skip_submodules)
        args.emplace_back("--no-recurse-submodules");
      args.insert(args.end(), rest);
      if (ImGui::MenuItem(label))
        runner_.Run(args, RefreshScope::kRefs);
      std::string cmd = "git";
      for (const auto& arg : args)
        cmd += " " + arg;
      tooltip(cmd.c_str());
    };
    if (remotes.size() > 1) {
      fetch_item("All remotes", {"--all"});
      ImGui::Separator();
      for (const auto& remote : remotes)
        fetch_item(remote.c_str(), {remote});
    } else {
      fetch_item("Fetch", {});
    }

    // Options for the fetches above, saved right away. Unchecked, they leave
    // it to git and its config (fetch.prune, fetch.recurseSubmodules).
    // Toggling one keeps the menu open, to fetch right after.
    ImGui::Separator();
    ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
    if (ImGui::MenuItem("Prune", nullptr, &settings_.fetch_prune))
      settings_.Save();
    tooltip(
        "--prune\n"
        "Delete the remote-tracking branches whose branch is gone from the "
        "remote");
    if (has_submodules) {
      if (ImGui::MenuItem("Skip submodules", nullptr,
                          &settings_.fetch_skip_submodules))
        settings_.Save();
      tooltip(
          "--no-recurse-submodules\n"
          "Don't fetch submodules, even when the fetched commits change "
          "them");
    }
    ImGui::PopItemFlag();
    ImGui::EndMenu();
  }

  ImGui::Separator();
  bool stash_open = ImGui::BeginMenu("Stash", !busy);
  if (busy)
    tooltip(busy_reason.c_str());
  if (stash_open) {
    // Stashing and popping change the working tree and refs/stash, so
    // refresh fully.
    if (ImGui::MenuItem("Stash changes"))
      runner_.Run({"stash", "push", "-u"});
    tooltip("git stash push -u");
    bool has_stash = ref_decorations_.has_stash();
    // Applying changes only the working tree and index.
    if (ImGui::MenuItem("Apply", nullptr, false, has_stash))
      runner_.Run({"stash", "apply"}, RefreshScope::kLocal);
    tooltip(has_stash
                ? "git stash apply\nApplies the most recent stash and keeps it"
                : "No stash to apply");
    if (ImGui::MenuItem("Pop", nullptr, false, has_stash))
      runner_.Run({"stash", "pop"});
    tooltip(has_stash ? "git stash pop\nApplies the most recent stash and "
                        "deletes it, unless applying it conflicts"
                      : "No stash to pop");
    ImGui::Separator();
    // Dropping and clearing change only refs/stash.
    if (ImGui::MenuItem("Drop...", nullptr, false, has_stash)) {
      delegate_.OnConfirmationRequested(
          "Drop Stash?",
          "Delete the most recent stash?\n\nThis cannot be undone.",
          [this]() { runner_.Run({"stash", "drop"}, RefreshScope::kRefs); });
    }
    tooltip(has_stash ? "git stash drop\nDeletes the most recent stash"
                      : "No stash to drop");
    if (ImGui::MenuItem("Clear...", nullptr, false, has_stash)) {
      delegate_.OnConfirmationRequested(
          "Clear Stash?",
          "Delete all stashed changes?\n\nThis cannot be undone.",
          [this]() { runner_.Run({"stash", "clear"}, RefreshScope::kRefs); });
    }
    tooltip(has_stash ? "git stash clear\nDeletes all stashes"
                      : "No stash to clear");
    ImGui::EndMenu();
  }

  if (has_submodules) {
    ImGui::Separator();
    if (ImGui::BeginMenu("Submodules")) {
      RenderSubmodulesMenu(tooltip, busy ? busy_reason.c_str() : nullptr);
      ImGui::EndMenu();
    }
  }

  // Housekeeping changes no commit, ref or file, only how the objects and
  // refs are stored, so it can run during a cherry-pick, rebase, etc.
  ImGui::Separator();
  bool gc_open = ImGui::BeginMenu("Garbage collect", !cmd_busy);
  if (cmd_busy)
    tooltip(kCmdBusyReason);
  if (gc_open) {
    if (ImGui::MenuItem("Collect"))
      runner_.Run({"gc"}, RefreshScope::kRefs);
    tooltip(
        "git gc\n"
        "Packs the objects and refs, and deletes the unreachable objects "
        "older than two weeks");
    if (ImGui::MenuItem("Prune now...")) {
      delegate_.OnConfirmationRequested(
          "Prune Now?",
          "Collect garbage and delete all unreachable objects right away?\n\n"
          "Commits no branch, tag or reflog reaches, e.g. of a dropped "
          "stash, can no longer be recovered. Don't run it while other git "
          "commands are running in this repository.",
          [this]() {
            runner_.Run({"gc", "--prune=now"}, RefreshScope::kRefs);
          });
    }
    tooltip(
        "git gc --prune=now\n"
        "Packs the objects and refs, and deletes all unreachable objects");
    ImGui::EndMenu();
  }

  // The most destructive command, last and apart from the others.
  ImGui::Separator();
  if (ImGui::MenuItem("Purge...", nullptr, false, !busy)) {
    delegate_.OnConfirmationRequested(
        "Purge?",
        "Discard all uncommitted changes and delete all untracked and ignored "
        "files, in the repository and all its submodules?\n\nThis cannot be "
        "undone.",
        [this]() {
          if (!runner_.Run({"reset", "--hard"}, RefreshScope::kLocal))
            return;
          runner_.RunNext({"clean", "-dffx"});
          runner_.RunNext({"submodule", "foreach", "--recursive", "git",
                           "reset", "--hard"});
          runner_.RunNext(
              {"submodule", "foreach", "--recursive", "git", "clean", "-dffx"});
        });
  }
  tooltip(busy ? busy_reason.c_str()
               : "git reset --hard\n"
                 "git clean -dffx\n"
                 "git submodule foreach --recursive git reset --hard\n"
                 "git submodule foreach --recursive git clean -dffx");

  ImGui::EndPopup();
}

void RepoMenu::RenderSubmodulesMenu(
    const std::function<void(const char*)>& tooltip,
    const char* update_disabled) {
  if (ImGui::MenuItem("Update all", nullptr, false, !update_disabled))
    runner_.Run({"submodule", "update", "--init", "--recursive"},
                RefreshScope::kLocal);
  tooltip(update_disabled ? update_disabled
                          : "git submodule update --init --recursive");
  ImGui::Separator();
  for (const auto& path : submodules_) {
    // Checked here, rather than when listed, to follow "Update all".
    bool checked_out = delegate_.IsSubmoduleCheckedOut(path);
    if (ImGui::MenuItem(path.c_str(), nullptr, false, checked_out))
      delegate_.OnOpenSubmoduleRequested(path);
    tooltip(checked_out ? "Open in new window"
                        : "Not checked out: use Update all");
  }
}
