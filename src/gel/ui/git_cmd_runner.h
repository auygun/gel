// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_GIT_CMD_RUNNER_H
#define GEL_UI_GIT_CMD_RUNNER_H

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "gel/askpass.h"
#include "gel/commands/git_cmd.h"

class GitRepo;

enum class GitTask { kNone, kCherryPick, kRevert, kRebase, kMerge };
enum class TaskState { kIdle, kCmdRunning, kWaitingForUser };

// A line of output for the console.
struct ConsoleLine {
  enum class Type {
    // Output of a git command.
    kOutput,
    // Echo of a git command ("$ git ..."). May span several lines, e.g. with
    // a commit message.
    kCommand,
    // Informational/status line (e.g. "Process 1234 started.").
    kInfo,
    // Progress line of a git command (e.g. "Rebasing (1/3)"), which git
    // terminates with '\r' to overwrite it with the next line.
    kProgress,
  };
  Type type = Type::kOutput;
  std::string text;
};

// What a command changes, and so what needs refreshing after it succeeds.
enum class RefreshScope {
  // Anything, e.g. HEAD or history: reload everything.
  kFull,
  // Only the working tree or index (add, restore, clean).
  kLocal,
  // Only refs, without changing the commit HEAD points to, e.g. creating,
  // deleting or renaming a tag or branch, or moving one that isn't checked
  // out.
  kRefs,
  // HEAD, with the index and working tree, moved to a listed commit by a
  // reset. The listed history stays: the commits HEAD no longer reaches are
  // drawn disabled until the next reload. A killed reset is reported as
  // kFull, as it may not have moved HEAD.
  kReset,
};

// Returns a human-readable name for the given task.
inline const char* GetTaskName(GitTask task) {
  switch (task) {
    case GitTask::kCherryPick:
      return "Cherry-pick";
    case GitTask::kRevert:
      return "Revert";
    case GitTask::kRebase:
      return "Rebase";
    case GitTask::kMerge:
      return "Merge";
    default:
      return "";
  }
}

// Centralized runner for one-shot git commands. Owns a single serialized
// command slot (cherry-pick, checkout, branch, tag, etc.) and a pool of
// long-lived processes (diff tools, blame, merge tool) that auto-detach after
// a timeout. Tracks in-progress git tasks (cherry-pick, revert, rebase)
// and provides Continue/Abort API.
class GitCmdRunner {
 public:
  // Called when the serialized command slot completes. Aborting or quitting a
  // task comes as a success: it may move HEAD (e.g. back to where a rebase
  // started), and the history may have been reloaded since the task started.
  // So does a killed command, or a failed one that may have done part of its
  // work, such as a pull whose merge failed after its fetch.
  using CmdResultCallback =
      std::function<void(bool success, RefreshScope scope)>;
  // Called when a git command finishes with an error. Return true if the
  // error was handled by the caller (e.g. a follow-up dialog was shown) and
  // the console window should not be opened.
  using ErrorCallback = std::function<bool(const std::string& error,
                                           const std::string& cmd_name,
                                           bool show_popup)>;
  // Called with git's error when a command started with Run() fails. Return
  // true if the failure was handled, so ErrorCallback is skipped (or, for a
  // task command such as cherry-pick, the console isn't opened).
  using FailureCallback = std::function<bool(const std::string& error)>;

  GitCmdRunner(GitRepo& git_repo,
               std::function<void(bool)> busy_callback,
               CmdResultCallback cmd_result_callback,
               ErrorCallback error_callback);

  // Runs "git <args...>" in the serialized slot. Returns false if the
  // command slot is occupied. |scope| is passed to the result callback so it
  // can skip a full refresh for commands with limited effect. |on_failure|,
  // if set, is called if this command fails, before the error callback. It
  // isn't called for a command queued with RunNext(). |env| is added to the
  // environment of this command only. |stdin_data| is written to the
  // command's standard input, for commands taking their arguments from
  // there (see BuildGitPathCommands()).
  bool Run(std::vector<std::string> args,
           RefreshScope scope = RefreshScope::kFull,
           FailureCallback on_failure = {},
           Exec::Environment env = {},
           std::string stdin_data = {});

  // Queues a command to run after the current one, and any queued before it,
  // finish successfully. Ignored if no command is running. The result
  // callback fires only after the last command in the chain. A failure drops
  // the rest of the chain. |stdin_data| is written to the command's standard
  // input, as for Run().
  void RunNext(std::vector<std::string> args, std::string stdin_data = {});

  // Kills the command running in the serialized slot and drops the commands
  // queued after it with RunNext(), if it's still the chain of commands
  // |chain_id| identifies (see chain_id()). The result callback fires once
  // the process has exited, refreshing as after success, since the command
  // may have done part of its work.
  void Kill(int chain_id);

  // Identifies the command started by the last Run() together with the
  // commands queued after it with RunNext().
  int chain_id() const { return chain_id_; }

  // True from Kill() until the killed command has finished.
  bool kill_pending() const { return kill_pending_; }

  // Number of commands queued with RunNext() that haven't started yet.
  size_t queued_count() const { return next_args_.size(); }

  // Launches a long-lived git process (diff tool, blame GUI, merge tool).
  // Auto-detaches after 3 seconds. Multiple can run concurrently.
  // When |silent| is true, errors are not reported via the error callback.
  void Spawn(std::vector<std::string> args, bool silent = false);

  // Polls all running commands. Call once per frame.
  void Update();

  // True if a git command is running or a task is in progress.
  bool IsBusy() const;

  // True if the serialized command slot is currently running.
  bool IsCommandBusy() const { return cmd_.running(); }

  // Subcommand name of the command in the serialized slot, e.g. "rebase".
  const std::string& command_name() const { return cmd_.cmd_name(); }

  // In-progress task queries.
  GitTask task() const { return task_; }
  TaskState task_state() const { return task_state_; }
  // Lines for the console, consumed by it.
  std::vector<ConsoleLine>& task_output() { return task_output_; }

  // Continue, skip, abort, or quit the current in-progress task.
  void Continue();
  void Skip();
  void Abort();
  void Quit();

  // Check .git directory for in-progress task markers.
  void UpdateTaskState();

  // Returns true (once) when the console window should be shown.
  bool ConsumeShowConsole();

  // The oldest question from git or ssh (e.g. for a passphrase) for the
  // command in the serialized slot that waits for an answer, or null.
  const AskpassServer::Request* prompt() const {
    return prompts_.empty() ? nullptr : &prompts_.front();
  }

  // Answers prompt() with |answer|.
  void AnswerPrompt(std::string_view answer);

  // Answers prompt() as cancelled by the user.
  void CancelPrompt();

  // Cancels all questions waiting for an answer.
  void CancelPrompts();

 private:
  GitRepo& git_repo_;
  std::function<void(bool)> busy_callback_;
  CmdResultCallback cmd_result_callback_;
  ErrorCallback error_callback_;

  GitCmd cmd_;

  struct SpawnedProc {
    std::unique_ptr<GitCmd> cmd;
    bool silent = false;
  };
  std::vector<SpawnedProc> procs_;

  GitTask task_ = GitTask::kNone;
  TaskState task_state_ = TaskState::kIdle;
  std::vector<ConsoleLine> task_output_;
  bool show_console_ = false;
  bool kill_pending_ = false;
  int chain_id_ = 0;
  RefreshScope refresh_scope_ = RefreshScope::kFull;
  // |on_failure| of the running command, see Run().
  FailureCallback on_failure_;
  // Commands queued with RunNext(), in order.
  std::deque<std::pair<std::vector<std::string>, std::string>> next_args_;
  // Whether a command of the running chain has already succeeded, so its
  // work is done even if a later one fails.
  bool chain_advanced_ = false;
  // Number of output lines of the running command appended to task_output_.
  size_t output_lines_appended_ = 0;
  // Questions from git or ssh waiting for an answer, oldest first.
  std::deque<AskpassServer::Request> prompts_;

  void PrependTopLevel(std::vector<std::string>& args);
  // Prepends the top level and echoes the command, with |env|, to
  // task_output_.
  void PrepareArgs(std::vector<std::string>& args,
                   const Exec::Environment& env = {});
  // Runs |args| in the serialized slot, with |extra_env| added to its
  // environment, and logs that its process started, or failed to start.
  bool StartCmd(std::vector<std::string> args,
                Exec::Environment extra_env = {},
                std::string stdin_data = {});
  // Logs that the process in the serialized slot ended, and how.
  void AppendEndLine(const GitCmd::Result& result);
  // Appends |text| to task_output_ as an info line.
  void AppendInfoLine(std::string text);
  void AppendOutput();
  // Takes new questions from git or ssh, and drops those whose asker has
  // gone.
  void UpdatePrompts();
  void RunFollowUp(const char* flag);
  static GitTask ClassifyCommand(const std::string& cmd_name);
  // True if the git subcommand |cmd_name| may change things before failing,
  // e.g. a pull whose fetch moved remote-tracking branches before its merge
  // failed.
  static bool MayFailPartway(const std::string& cmd_name);
};

#endif  // GEL_UI_GIT_CMD_RUNNER_H
