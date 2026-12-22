// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/git_cmd_runner.h"

#include <algorithm>
#include <system_error>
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
      cmd_(std::move(busy_callback)) {
  // Shows git's progress (e.g. "Rebasing (1/3)", "Enumerating objects") as
  // it's printed.
  cmd_.set_terminal_stderr(true);
}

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

bool GitCmdRunner::MayFailPartway(const std::string& cmd_name) {
  // A pull fetches before it merges or rebases. A fetch or push may update
  // some refs and fail on others, or on one of several remotes. A submodule
  // update may update some submodules before failing on another.
  return cmd_name == "pull" || cmd_name == "fetch" || cmd_name == "push" ||
         cmd_name == "submodule";
}

bool GitCmdRunner::Run(std::vector<std::string> args,
                       RefreshScope scope,
                       FailureCallback on_failure,
                       Exec::Environment env,
                       std::string stdin_data) {
  if (cmd_.running())
    return false;

  refresh_scope_ = scope;
  std::string cmd_name = args.empty() ? "" : args[0];
  GitTask task = ClassifyCommand(cmd_name);
  GitTask prev_task = task_;
  TaskState prev_task_state = task_state_;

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
  chain_advanced_ = false;
  PrepareArgs(args, env);
  if (!StartCmd(std::move(args), std::move(env), std::move(stdin_data))) {
    // Nothing runs, so the task is left as it was.
    task_ = prev_task;
    task_state_ = prev_task_state;
    show_console_ = true;
    return false;
  }
  ++chain_id_;
  return true;
}

void GitCmdRunner::RunNext(std::vector<std::string> args,
                           std::string stdin_data) {
  if (cmd_.running())
    next_args_.push_back({std::move(args), std::move(stdin_data)});
}

void GitCmdRunner::Kill(int chain_id) {
  if (!cmd_.running() || kill_pending_ || chain_id != chain_id_)
    return;
  kill_pending_ = true;
  next_args_.clear();
  // ssh, started by git, keeps git's output open, so the command doesn't end
  // while ssh waits for an answer.
  CancelPrompts();
  cmd_.Kill();
}

void GitCmdRunner::PrepareArgs(std::vector<std::string>& args,
                               const Exec::Environment& env) {
  PrependTopLevel(args);
  // Add command to output for all commands
  std::string echo = "$ ";
  for (auto& [name, value] : env) {
    echo += name;
    echo += '=';
    echo += value;
    echo += ' ';
  }
  echo += "git";
  for (auto& arg : args)
    echo += ' ' + arg;
  task_output_.push_back({ConsoleLine::Type::kCommand, std::move(echo)});
}

bool GitCmdRunner::StartCmd(std::vector<std::string> args,
                            Exec::Environment extra_env,
                            std::string stdin_data) {
  // Lets git and ssh ask for passwords and passphrases in the console.
  Exec::Environment env = AskpassServer::Get().GetEnvironment();
  // Git takes stderr for a terminal (see the constructor). Keep it from
  // writing escape sequences to it, such as for clearing a progress line.
  env.emplace_back("TERM", "dumb");
  env.insert(env.end(), extra_env.begin(), extra_env.end());
  cmd_.set_environment(std::move(env));
  if (!cmd_.Run(std::move(args), std::move(stdin_data))) {
    AppendInfoLine("Failed to start the process.");
    return false;
  }
  AppendInfoLine("Process " + std::to_string(cmd_.pid()) + " started.");
  return true;
}

void GitCmdRunner::AppendEndLine(const GitCmd::Result& result) {
  std::string line = "Process " + std::to_string(cmd_.pid());
  if (result.killed) {
    line += " was killed.";
  } else if (result.status == Exec::Status::EXITED) {
    line += " exited with code " + std::to_string(result.exit_code) + ".";
  } else if (result.status == Exec::Status::KILLED) {
    line += " was interrupted.";
  } else {
    line += " ended abnormally.";
  }
  AppendInfoLine(std::move(line));
}

void GitCmdRunner::AppendInfoLine(std::string text) {
  task_output_.push_back({ConsoleLine::Type::kInfo, std::move(text)});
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
    task_output_.push_back({line.is_progress ? ConsoleLine::Type::kProgress
                                             : ConsoleLine::Type::kOutput,
                            line.text});
  }
}

void GitCmdRunner::UpdatePrompts() {
  auto& server = AskpassServer::Get();
  for (auto& request : server.TakeRequests()) {
    // Only commands in the serialized slot can ask. A question that comes in
    // after the command ended or was killed is from a leftover process.
    if (!cmd_.running() || kill_pending_) {
      server.Cancel(request.id);
      continue;
    }
    // Shown like on a terminal. A question spanning several lines (e.g. to
    // accept a host key) is split by the console.
    task_output_.push_back({ConsoleLine::Type::kOutput, request.prompt});
    if (request.kind == AskpassServer::Kind::kNotify) {
      // Only tells something (e.g. to touch a security key).
      server.Reply(request.id, {});
      continue;
    }
    show_console_ = true;
    prompts_.push_back(std::move(request));
  }
  // ssh, for one, may stop waiting for an answer.
  std::erase_if(prompts_, [&server](const AskpassServer::Request& request) {
    if (!server.IsGone(request.id))
      return false;
    server.Cancel(request.id);
    return true;
  });
}

void GitCmdRunner::AnswerPrompt(std::string_view answer) {
  if (prompts_.empty())
    return;
  AskpassServer::Get().Reply(prompts_.front().id, answer);
  prompts_.pop_front();
}

void GitCmdRunner::CancelPrompt() {
  if (prompts_.empty())
    return;
  AskpassServer::Get().Cancel(prompts_.front().id);
  prompts_.pop_front();
}

void GitCmdRunner::CancelPrompts() {
  while (!prompts_.empty())
    CancelPrompt();
}

void GitCmdRunner::Update() {
  {
    bool finished = cmd_.Update();
    // Track output for all commands.
    AppendOutput();
    UpdatePrompts();
    if (finished) {
      // Nothing is left to answer them.
      CancelPrompts();
      const GitCmd::Result& result = cmd_.GetResult();
      AppendEndLine(result);
      if (std::exchange(kill_pending_, false)) {
        // Dropped in Kill(), but RunNext() may have queued more since.
        next_args_.clear();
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
        if (resolved_externally) {
          // Best-effort cleanup; a failed removal is harmless (the file is
          // stale) and would otherwise crash the UI thread.
          std::error_code ec;
          std::filesystem::remove(git_repo_.git_dir() / "REVERT_HEAD", ec);
        }
        // The console shows the task's output and its continue/abort
        // controls, unless |on_failure| handled the failure. A revert
        // resolved externally didn't really fail, so it isn't reported.
        if (!result.success && !result.killed &&
            (resolved_externally || !on_failure || !on_failure(error)))
          show_console_ = true;
        UpdateTaskState();
      } else if (!result.success && !result.killed) {
        next_args_.clear();
        if (on_failure && on_failure(error)) {
          // Handled by the caller of Run().
        } else if (!error_callback_(error, cmd_.cmd_name(), false)) {
          show_console_ = true;
        }
      }

      // A killed command, or a failed one that may have done part of its
      // work, is refreshed after like a successful one. So is one failing
      // after earlier commands of its chain succeeded, e.g. the second batch
      // of a large selection to stage after the first was staged.
      bool refresh_as_success = result.success || resolved_externally ||
                                result.killed || chain_advanced_ ||
                                MayFailPartway(cmd_.cmd_name());
      bool started_next = false;
      if (result.success && !next_args_.empty()) {
        auto next = std::move(next_args_.front());
        next_args_.pop_front();
        PrepareArgs(next.first);
        started_next =
            StartCmd(std::move(next.first), {}, std::move(next.second));
        chain_advanced_ = true;
        // The commands before it in the chain did their work, so the chain
        // ends as after success.
        if (!started_next)
          show_console_ = true;
      }
      if (!started_next) {
        next_args_.clear();
        // A killed reset may not have moved HEAD, so the commits it would
        // leave aren't known: reload everything.
        RefreshScope scope = refresh_scope_;
        if (result.killed && scope == RefreshScope::kReset)
          scope = RefreshScope::kFull;
        cmd_result_callback_(refresh_as_success, scope);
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
      AppendInfoLine(std::string(GetTaskName(prev_task)) +
                     " already completed (resolved externally).");
      cmd_result_callback_(true, RefreshScope::kFull);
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

  // The error_code overloads report errors instead of throwing: a locked
  // or unreachable .git directory would otherwise crash the UI thread.
  std::error_code ec;
  bool rebase = fs::exists(git_dir / "rebase-merge", ec) ||
                fs::exists(git_dir / "rebase-apply", ec);
  bool cherry = fs::exists(git_dir / "CHERRY_PICK_HEAD", ec);
  bool revert = fs::exists(git_dir / "REVERT_HEAD", ec);
  bool merge = fs::exists(git_dir / "MERGE_HEAD", ec);
  // git commit removes CHERRY_PICK_HEAD but not REVERT_HEAD.
  // Detect stale REVERT_HEAD: if MERGE_MSG was consumed by an external
  // commit, REVERT_HEAD is leftover and should be cleaned up.
  if (revert && !fs::exists(git_dir / "MERGE_MSG", ec)) {
    fs::remove(git_dir / "REVERT_HEAD", ec);
    if (!ec)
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
