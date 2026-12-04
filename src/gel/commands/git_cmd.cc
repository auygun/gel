// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/commands/git_cmd.h"

using namespace base;

GitCmd::GitCmd(std::function<void(bool)> busy_callback)
    : Git(std::move(busy_callback)) {}

GitCmd::~GitCmd() {
  TerminateWorkerThread();
}

bool GitCmd::Run(std::vector<std::string> args) {
  // Skip a leading "-C <path>" global option (prepended by GitCmdRunner)
  // so the subcommand name and flags are captured from the actual
  // subcommand.
  size_t offset =
      (!args.empty() && args[0] == "-C" && args.size() >= 2) ? 2 : 0;
  cmd_name_ = args.size() > offset ? args[offset] : "";
  is_abort_ = args.size() > offset + 1 && args[offset + 1] == "--abort";
  is_quit_ = args.size() > offset + 1 && args[offset + 1] == "--quit";
  run_timer_ = {};
  // Set before the worker can see the new process.
  requested_run_id_.store(++last_run_id_, std::memory_order_relaxed);
  if (!RunWithArgs(std::move(args), {}, last_run_id_))
    return false;
  running_ = true;
  awaiting_clear_ = true;
  return true;
}

bool GitCmd::Update() {
  did_clear_ = buffers_.Merge();
  if (did_clear_)
    awaiting_clear_ = false;
  if (!running_ || awaiting_clear_ || buffers_.data<Result>().empty())
    return false;
  // A killed process may take a moment to exit (and release index.lock).
  // The worker stays busy until it has.
  if (GetResult().killed && busy())
    return false;
  running_ = false;
  return true;
}

void GitCmd::OnStarted() {
  started_run_id_ = run_id();
  buffers_.Reset();
}

void GitCmd::OnOutput(std::string line) {
  buffers_.Push<Line>({std::move(line), false});
}

void GitCmd::OnError(std::string line) {
  buffers_.Push<Line>({std::move(line), true});
}

void GitCmd::OnProgress(std::string line) {
  buffers_.Push<Line>({std::move(line), true, true});
}

void GitCmd::OnFinished(Exec::Status status, int exit_code) {
  buffers_.Push<Result>({status == Exec::Status::EXITED && exit_code == 0,
                         false, status, exit_code});
}

void GitCmd::OnKilled() {
  // If the process was killed before the worker started it, OnStarted()
  // wasn't called, and Update() waits for its reset.
  if (started_run_id_ != requested_run_id_.load(std::memory_order_relaxed))
    buffers_.Reset();
  buffers_.Push<Result>({false, true});
}
