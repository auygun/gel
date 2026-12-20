// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_COMMANDS_GIT_H
#define GEL_COMMANDS_GIT_H

#include <atomic>
#include <functional>
#include <list>
#include <mutex>
#include <optional>
#include <semaphore>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "base/exec.h"
#include "third_party/kaliber/base/thread_pool.h"
#include "third_party/kaliber/base/timer.h"

// Base class for running git commands in a background thread. Derived classes
// implement the virtual interface to parse the output.
class Git {
 public:
  explicit Git(std::function<void(bool)> busy_callback);
  virtual ~Git();

  Git(Git const&) = delete;
  Git& operator=(Git const&) = delete;

  // Kills the currently running process.
  void Kill();

  // Detaches the currently running process, allowing it to continue running
  // independently. The process output is no longer tracked.
  void Detach();

  // Returns true while a command is in progress. Note: still false in the
  // window right after RunWithArgs() returns, until the worker thread picks
  // the process up and arms the flag; track your own flag if you need to
  // know a run started right away.
  bool busy() const { return busy_.load(std::memory_order_relaxed); }

  // Returns true after the process has been detached.
  bool detached() const { return detached_.load(std::memory_order_relaxed); }

  // Main thread: process id of the process started by the last successful
  // RunWithArgs() call.
  int last_pid() const { return last_pid_; }

  // Whether the running command is listed by BusyTracker for the toolbar's
  // busy spinner (the default), or only reported through the busy callback,
  // which drives the mouse spinner. Set before the first Run.
  void set_show_in_toolbar(bool show) { show_in_toolbar_ = show; }

  // Main thread: environment variables added for the processes started from
  // here on.
  void set_environment(Exec::Environment env) { env_ = std::move(env); }

  // Main thread: whether the processes started from here on get a stderr that
  // git takes for a terminal, so it shows progress, also unasked, and on
  // Windows doesn't buffer it, so progress shows as it's printed. See
  // Exec::Start().
  void set_terminal_stderr(bool terminal) { terminal_stderr_ = terminal; }

 protected:
  // Starts a new git process with the given arguments. Any currently running
  // process is killed and superseded. If |stdin_data| is non-empty, the
  // process is started with a stdin pipe and the data is written to it, after
  // which the pipe is closed. With |keep_stdin_open|, the pipe is started
  // either way and stays open for WriteStdin() until CloseStdin().
  // |run_id| is handed back through run_id() while the process runs, so a
  // derived class can tag its results with the run that produced them.
  bool RunWithArgs(std::vector<std::string> args,
                   std::string stdin_data = {},
                   int run_id = 0,
                   bool keep_stdin_open = false);

  // Worker thread, from OnFinished(): queues |args| — a git command without
  // the leading "git", as for RunWithArgs() — to run after the current
  // process ends, e.g. to fetch output a companion command produces. It is
  // killed like any other process, and superseded by any RunWithArgs(),
  // Kill() or Detach() call from the main thread. Only the most recent
  // queued follow-up is kept.
  void RunFollowup(std::vector<std::string> args);

  // Main thread: adds |data| to the stdin of the process started last, which
  // must have been started with |keep_stdin_open|.
  void WriteStdin(std::string_view data);

  // Main thread: closes the stdin of the process started last once everything
  // given to it so far is written, so it sees the end of its input.
  void CloseStdin();

  // Worker thread: the |run_id| passed to RunWithArgs() for the current
  // process. Valid from OnStarted() on.
  int run_id() const { return run_id_; }

  // Worker thread: true from OnStarted() on while the current process is a
  // follow-up queued with RunFollowup() from OnFinished(), rather than one
  // started by a RunWithArgs() call.
  bool is_followup() const { return is_followup_; }

 protected:
  void TerminateWorkerThread();

 private:
  std::list<Exec> new_procs_;
  // Args of a follow-up queued by RunFollowup() from OnFinished(), until the
  // worker loop starts it. Worker thread only.
  std::vector<std::string> followup_args_;
  bool is_followup_ = false;        // Worker thread.
  std::string pending_stdin_;       // Guarded by lock_.
  bool pending_has_stdin_ = false;  // Guarded by lock_.
  int pending_run_id_ = 0;          // Guarded by lock_.
  // Input added by WriteStdin(), and whether CloseStdin() was called, for the
  // process started last. Guarded by lock_.
  std::string more_stdin_;
  bool close_stdin_ = false;
  std::string pending_label_;  // Guarded by lock_.
  std::mutex lock_;
  int run_id_ = 0;  // Worker thread.
  int last_pid_ = 0;
  bool show_in_toolbar_ = true;
  Exec::Environment env_;
  bool terminal_stderr_ = false;

  Exec current_proc_;

  struct KilledProc {
    Exec proc;
    base::ElapsedTimer kill_timer;
  };
  std::list<KilledProc> death_row_;

  std::counting_semaphore<> semaphore_{0};
  std::atomic<bool> busy_{false};
  std::atomic<bool> quit_{false};
  bool detach_requested_ = false;  // Guarded by lock_.
  bool kill_requested_ = false;    // Guarded by lock_.
  std::atomic<bool> detached_{false};
  std::function<void(bool)> busy_callback_;
  std::thread worker_;

  // Worker-thread state for writing stdin data to the current process.
  std::string current_stdin_;
  size_t stdin_offset_ = 0;
  bool stdin_open_ = false;
  // Close stdin once |current_stdin_| is written.
  bool stdin_close_ = false;

  // Line splitting state of one output stream, kept between Poll cycles.
  struct LineSplitter {
    // Incomplete line.
    std::string carryover;
    // Last progress line if the previous chunk ended with '\r'. It becomes a
    // regular line if the next chunk starts with '\n'.
    std::optional<std::string> cr_line;
  };
  LineSplitter out_splitter_;
  LineSplitter err_splitter_;

  void WorkerMain();

  bool Poll(Exec& proc);

  // Splits |chunk| into lines, prepending the splitter's carryover and keeping
  // an incomplete last line in it while |more| output is expected. Calls
  // |on_line(line, is_progress)| for each complete line. If |split_on_cr| is
  // set, a lone '\r' terminates a progress line.
  template <typename OnLine>
  static void SplitLines(LineSplitter& splitter,
                         std::string& chunk,
                         bool more,
                         bool split_on_cr,
                         OnLine on_line);

  // Called from the worker thread.
  virtual void OnStarted() = 0;
  virtual void OnOutput(std::string line) = 0;
  virtual void OnError(std::string line) = 0;
  // Called for a stderr line terminated by a lone '\r' (e.g. "Rebasing
  // (1/3)\r"), which the next line is meant to overwrite.
  virtual void OnProgress(std::string line) {}
  virtual void OnFinished(Exec::Status, int result) = 0;
  virtual void OnKilled() = 0;
  // Called from the worker thread when Kill() was requested but no process
  // was running to kill, so OnKilled() didn't fire: whatever is left of the
  // run is deferred work — e.g. GitDiff reading untracked file contents.
  // The derived class can drop that work here. The default has none.
  virtual void OnKillRequested() {}
  // Called from the worker thread on every iteration, after the processes
  // have been polled: does a bounded amount of the derived class's deferred
  // work — e.g. GitDiff reading the contents of untracked files incrementally
  // — and returns whether there is more, which keeps the worker loop alive so
  // it can go on handling kills and superseding runs. The default has none.
  virtual bool OnDeferredWork() { return false; }
};

#endif  // GEL_COMMANDS_GIT_H
