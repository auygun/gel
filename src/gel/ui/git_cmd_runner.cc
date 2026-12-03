// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/git_cmd_runner.h"

#include <algorithm>
#include <utility>

#include "gel/git_repo.h"

namespace {

// Joins the lines of |output| from stderr (|is_error|) or stdout, skipping
// progress lines.
std::string JoinLines(std::span<const GitCmd::Line> output, bool is_error) {
  std::string text;
  for (auto& line : output) {
    if (line.is_error != is_error || line.is_progress)
      continue;
    if (!text.empty())
      text += '\n';
    text += line.text;
  }
  return text;
}

}  // namespace

void GitCmdRunner::PrependTopLevel(std::vector<std::string>& args) {
  auto& toplevel = git_repo_.toplevel();
  if (!toplevel.empty())
    args.insert(args.begin(), {"-C", toplevel.string()});
}

GitCmdRunner::GitCmdRunner(GitRepo& git_repo,
                           std::function<void(bool)> busy_callback,
                           CmdResultCallback cmd_result_callback,
                           ErrorCallback error_callback)
    : git_repo_(git_repo),
      busy_callback_(busy_callback),
      cmd_result_callback_(std::move(cmd_result_callback)),
      error_callback_(std::move(error_callback)),
      cmd_(std::move(busy_callback)) {}

GitTask GitCmdRunner::ClassifyCommand(const std::string& cmd_name) {
  if (cmd_name == "cherry-pick")
    return GitTask::kCherryPick;
  if (cmd_name == "revert")
    return GitTask::kRevert;
  if (cmd_name == "rebase")
    return GitTask::kRebase;
  if (cmd_name == "merge")
    return GitTask::kMerge;
  return GitTask::kNone;
}

bool GitCmdRunner::Run(std::vector<std::string> args,
                       RefreshScope scope,
                       FailureCallback on_failure) {
  if (cmd_.running())
    return false;

  refresh_scope_ = scope;
  std::string cmd_name = args.empty() ? "" : args[0];
  GitTask task = ClassifyCommand(cmd_name);

  if (task != GitTask::kNone) {
    if (task_ != GitTask::kNone) {
      // A task is already in progress. Only allow
      // --continue/--skip/--abort/--quit for the same task type.
      bool is_followup =
          args.size() >= 2 && (args[1] == "--continue" || args[1] == "--skip" ||
                               args[1] == "--abort" || args[1] == "--quit");
      if (!is_followup || task != task_)
        return false;
    } else {
      task_ = task;
    }
    task_state_ = TaskState::kCmdRunning;
  }

  on_failure_ = std::move(on_failure);
  PrepareArgs(args);
  if (!cmd_.Run(std::move(args)))
    return false;
  ++chain_id_;
  return true;
}

void GitCmdRunner::RunNext(std::vector<std::string> args) {
  if (cmd_.running())
    next_args_.push_back(std::move(args));
}

void GitCmdRunner::Kill(int chain_id) {
  if (!cmd_.running() || kill_pending_ || chain_id != chain_id_)
    return;
  kill_pending_ = true;
  next_args_.clear();
  cmd_.Kill();
}

void GitCmdRunner::PrepareArgs(std::vector<std::string>& args) {
  PrependTopLevel(args);
  // Add command to output for all commands
  task_output_ += '\n';
  task_output_ += "$ git";
  for (auto& arg : args)
    task_output_ += ' ' + arg;
}

void GitCmdRunner::Spawn(std::vector<std::string> args, bool silent) {
  PrependTopLevel(args);
  auto& entry = procs_.emplace_back(
      SpawnedProc{std::make_unique<GitCmd>(busy_callback_), silent});
  // External tools (difftool, git gui) run in their own windows. They show
  // the mouse spinner until they fail or are detached, rather than being
  // listed with the background commands.
  entry.cmd->set_show_in_toolbar(false);
  entry.cmd->Run(std::move(args));
}

void GitCmdRunner::AppendOutput() {
  if (cmd_.DidClear())
    output_lines_appended_ = 0;
  auto output = cmd_.GetOutput();
  for (; output_lines_appended_ < output.size(); ++output_lines_appended_) {
    auto& line = output[output_lines_appended_];
    if (!task_output_.empty())
      task_output_ += '\n';
    if (line.is_progress)
      task_output_ += kProgressLinePrefix;
    task_output_ += line.text;
  }
}

void GitCmdRunner::Update() {
  {
    bool finished = cmd_.Update();
    // Track output for all commands.
    AppendOutput();
    if (finished) {
      const GitCmd::Result& result = cmd_.GetResult();
      bool killed = std::exchange(kill_pending_, false);
      if (killed) {
        // Dropped in Kill(), but RunNext() may have queued more since.
        next_args_.clear();
        if (!task_output_.empty())
          task_output_ += '\n';
        task_output_ += kInfoLinePrefix;
        task_output_ +=
            result.killed ? "Killed." : "Finished before it could be killed.";
      }
      bool resolved_externally = false;
      // Belongs to this command only, not to any follow-up from RunNext().
      FailureCallback on_failure = std::move(on_failure_);
      on_failure_ = nullptr;
      std::string error;
      if (!result.success) {
        error = JoinLines(cmd_.GetOutput(), true);
        if (error.empty())
          error = JoinLines(cmd_.GetOutput(), false);
      }

      if (task_ != GitTask::kNone &&
          ClassifyCommand(cmd_.cmd_name()) != GitTask::kNone) {
        // Fallback: if --continue fails with "nothing to commit", the
        // revert was committed externally and REVERT_HEAD is stale.
        // (Primary detection is the MERGE_MSG check in UpdateTaskState.)
        resolved_externally =
            !result.success && task_ == GitTask::kRevert &&
            std::ranges::any_of(cmd_.GetOutput(), [](const GitCmd::Line& line) {
              return !line.is_error &&
                     line.text.find("nothing to commit") != std::string::npos;
            });
        if (resolved_externally)
          std::filesystem::remove(git_repo_.git_dir() / "REVERT_HEAD");
        // The console shows the task's output and its continue/abort
        // controls, unless |on_failure| handled the failure. A revert
        // resolved externally didn't really fail, so it isn't reported.
        if (!result.success && !result.killed &&
            (resolved_externally || !on_failure || !on_failure(error)))
          show_console_ = true;
        GitTask prev_task = task_;
        UpdateTaskState();
        if (prev_task != GitTask::kNone && task_ == GitTask::kNone) {
          if (!task_output_.empty())
            task_output_ += '\n';
          task_output_ += kInfoLinePrefix;
          if (cmd_.is_abort())
            task_output_ += std::string(GetTaskName(prev_task)) + " aborted.";
          else if (cmd_.is_quit())
            task_output_ += std::string(GetTaskName(prev_task)) + " cancelled.";
          else if (result.killed)
            task_output_ += std::string(GetTaskName(prev_task)) + " killed.";
          else if (resolved_externally)
            task_output_ += std::string(GetTaskName(prev_task)) +
                            " already completed (resolved externally).";
          else if (result.success)
            task_output_ += std::string(GetTaskName(prev_task)) + " completed.";
          else
            task_output_ += std::string(GetTaskName(prev_task)) + " failed.";
        }
      } else if (!result.success && !result.killed) {
        next_args_.clear();
        if (on_failure && on_failure(error)) {
          // Handled by the caller of Run().
        } else if (!error_callback_(error, cmd_.cmd_name(), false)) {
          show_console_ = true;
        }
      }

      if (result.success && !next_args_.empty()) {
        std::vector<std::string> args = std::move(next_args_.front());
        next_args_.pop_front();
        PrepareArgs(args);
        cmd_.Run(std::move(args));
      } else {
        next_args_.clear();
        // A killed command may have done part of its work, so it is refreshed
        // after like a successful one.
        cmd_result_callback_(
            result.success || resolved_externally || result.killed,
            (cmd_.is_abort() || cmd_.is_quit()) && !resolved_externally,
            refresh_scope_);
      }
    }
  }

  for (auto it = procs_.begin(); it != procs_.end();) {
    if (it->cmd->Update()) {
      const GitCmd::Result& result = it->cmd->GetResult();
      if (!result.success && !it->silent)
        error_callback_(JoinLines(it->cmd->GetOutput(), true),
                        it->cmd->cmd_name(), true);
      it = procs_.erase(it);
    } else if (it->cmd->detached()) {
      it = procs_.erase(it);
    } else if (it->cmd->busy() && it->cmd->elapsed() > 3.0) {
      it->cmd->Detach();
      ++it;
    } else {
      ++it;
    }
  }
}

bool GitCmdRunner::IsBusy() const {
  return cmd_.running() || task_ != GitTask::kNone;
}

void GitCmdRunner::Continue() {
  RunFollowUp("--continue");
}

void GitCmdRunner::Skip() {
  RunFollowUp("--skip");
}

void GitCmdRunner::Abort() {
  RunFollowUp("--abort");
}

void GitCmdRunner::Quit() {
  RunFollowUp("--quit");
}

void GitCmdRunner::RunFollowUp(const char* flag) {
  GitTask prev_task = task_;
  UpdateTaskState();
  if (task_ == GitTask::kNone) {
    if (prev_task != GitTask::kNone) {
      if (!task_output_.empty())
        task_output_ += '\n';
      task_output_ += kInfoLinePrefix + std::string(GetTaskName(prev_task)) +
                      " already completed (resolved externally).";
      cmd_result_callback_(true, false, RefreshScope::kFull);
    }
    return;
  }
  if (task_state_ != TaskState::kWaitingForUser)
    return;

  const char* cmd = nullptr;
  switch (task_) {
    case GitTask::kCherryPick:
      cmd = "cherry-pick";
      break;
    case GitTask::kRevert:
      cmd = "revert";
      break;
    case GitTask::kRebase:
      cmd = "rebase";
      break;
    case GitTask::kMerge:
      cmd = "merge";
      break;
    default:
      return;
  }
  Run({cmd, flag});
}

void GitCmdRunner::UpdateTaskState() {
  namespace fs = std::filesystem;
  auto& git_dir = git_repo_.git_dir();
  if (git_dir.empty())
    return;

  bool rebase = fs::exists(git_dir / "rebase-merge") ||
                fs::exists(git_dir / "rebase-apply");
  bool cherry = fs::exists(git_dir / "CHERRY_PICK_HEAD");
  bool revert = fs::exists(git_dir / "REVERT_HEAD");
  bool merge = fs::exists(git_dir / "MERGE_HEAD");
  // git commit removes CHERRY_PICK_HEAD but not REVERT_HEAD.
  // Detect stale REVERT_HEAD: if MERGE_MSG was consumed by an external
  // commit, REVERT_HEAD is leftover and should be cleaned up.
  if (revert && !fs::exists(git_dir / "MERGE_MSG")) {
    fs::remove(git_dir / "REVERT_HEAD");
    revert = false;
  }

  if (cherry)
    task_ = GitTask::kCherryPick;
  else if (revert)
    task_ = GitTask::kRevert;
  else if (rebase)
    task_ = GitTask::kRebase;
  else if (merge)
    task_ = GitTask::kMerge;
  else
    task_ = GitTask::kNone;

  if (task_ != GitTask::kNone && !cmd_.running())
    task_state_ = TaskState::kWaitingForUser;
  else if (task_ == GitTask::kNone)
    task_state_ = TaskState::kIdle;
}

bool GitCmdRunner::ConsumeShowConsole() {
  bool val = show_console_;
  show_console_ = false;
  return val;
}
