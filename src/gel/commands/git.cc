// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/commands/git.h"

#include <algorithm>
#include <utility>

#include "gel/commands/busy_tracker.h"
#include "third_party/kaliber/base/log.h"

using namespace base;

namespace {

// A short form of |args| ("git", subcommand, arguments) for the busy
// spinner's tooltip. Format strings and the repository path are noise there,
// object names are abbreviated, and the result is capped in length.
std::string CommandLabel(const std::vector<std::string>& args) {
  constexpr size_t kMaxLength = 80;
  std::string label;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if ((arg == "-C" || arg == "-c") && i + 1 < args.size()) {
      ++i;  // Skip the directory or the config setting too.
      continue;
    }
    if (arg.starts_with("--pretty") || arg.starts_with("--format") ||
        arg.starts_with("--date=")) {
      continue;
    }
    std::string word = arg;
    bool is_hash =
        word.size() == 40 &&
        word.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
    if (is_hash)
      word.resize(7);
    if (!label.empty())
      label += ' ';
    label += word;
    if (label.size() > kMaxLength) {
      label.resize(kMaxLength - 3);
      label += "...";
      break;
    }
  }
  return label;
}

}  // namespace

Git::Git(std::function<void(bool)> busy_callback)
    : busy_callback_(std::move(busy_callback)),
      worker_(std::thread(&Git::WorkerMain, this)) {}

Git::~Git() {
  DCHECK(!worker_.joinable())
      << "Did you forget to call TerminateWorkerThread() from derived class?";
}

void Git::TerminateWorkerThread() {
  if (worker_.joinable()) {
    quit_.store(true, std::memory_order_relaxed);
    semaphore_.release();
    worker_.join();
  }
}

bool Git::RunWithArgs(std::vector<std::string> args,
                      std::string stdin_data,
                      int run_id,
                      bool keep_stdin_open) {
  // Start a new git process and hand it to the worker thread. Paths in the
  // output are parsed: core.quotePath=false keeps git from quoting the ones
  // with non-ASCII characters, which are common, as "caf\303\251.txt".
  args.insert(args.begin(), {"git", "-c", "core.quotePath=false"});
  bool has_stdin = keep_stdin_open || !stdin_data.empty();
  Exec proc;
  if (!proc.Start(args, has_stdin, {}, env_, terminal_stderr_))
    return false;
  last_pid_ = proc.pid();
  {
    std::scoped_lock scoped_lock(lock_);
    new_procs_.push_front(std::move(proc));
    pending_stdin_ = std::move(stdin_data);
    pending_has_stdin_ = has_stdin;
    more_stdin_.clear();
    close_stdin_ = !keep_stdin_open;
    pending_run_id_ = run_id;
    pending_label_ = CommandLabel(args);
    detach_requested_ = false;
  }
  semaphore_.release();
  return true;
}

// No need to wake the worker thread: it polls the running process until it
// ends, picking these up as it goes, and there is nothing to write to once
// the process has ended.
void Git::WriteStdin(std::string_view data) {
  std::scoped_lock scoped_lock(lock_);
  more_stdin_ += data;
}

void Git::CloseStdin() {
  std::scoped_lock scoped_lock(lock_);
  close_stdin_ = true;
}

void Git::RunFollowup(std::vector<std::string> args) {
  DCHECK(std::this_thread::get_id() == worker_.get_id());
  // Like RunWithArgs(), the output is parsed with core.quotePath=false.
  args.insert(args.begin(), {"git", "-c", "core.quotePath=false"});
  followup_args_ = std::move(args);
}

void Git::Kill() {
  // Pass an uninitialized Exec to the worker thread to kill the current
  // process, and record the request so it is also honoured when no process
  // is running (see OnKillRequested()).
  {
    std::scoped_lock scoped_lock(lock_);
    new_procs_.emplace_front();
    more_stdin_.clear();
    detach_requested_ = false;
    kill_requested_ = true;
  }
  semaphore_.release();
}

void Git::Detach() {
  {
    std::scoped_lock scoped_lock(lock_);
    detach_requested_ = true;
    // The latest request wins, as in Kill().
    kill_requested_ = false;
    new_procs_.emplace_front();
  }
  semaphore_.release();
}

void Git::WorkerMain() {
  for (;;) {
    if (quit_.load(std::memory_order_relaxed))
      break;

    semaphore_.acquire();
    busy_.store(true, std::memory_order_relaxed);
    // Toolbar commands are tracked per command below, as processes start and
    // end. The rest report busy for the whole cycle.
    if (!show_in_toolbar_)
      busy_callback_(true);

    bool deferred_work = false;
    do {
      if (quit_.load(std::memory_order_relaxed))
        break;

      // Pick up new processes queued by the main thread.
      std::list<Exec> procs;
      std::string stdin_data;
      bool has_stdin = false;
      std::string label;
      int run_id = 0;
      bool detach = false;
      bool kill_requested = false;
      // Taken together with the new processes, so that input added after
      // starting a process never goes to the one it replaced.
      std::string more_stdin;
      bool close_stdin = false;
      {
        std::scoped_lock scoped_lock(lock_);
        procs.swap(new_procs_);
        stdin_data = std::move(pending_stdin_);
        has_stdin = pending_has_stdin_;
        label = std::move(pending_label_);
        run_id = pending_run_id_;
        detach = detach_requested_;
        detach_requested_ = false;
        kill_requested = kill_requested_;
        kill_requested_ = false;
        more_stdin.swap(more_stdin_);
        close_stdin = close_stdin_;
      }

      if (!procs.empty()) {
        // A main-thread process, or a Kill() or Detach() request, supersedes
        // any follow-up queued from OnFinished().
        followup_args_.clear();
        bool any_killed = false;

        // Kill or detach the current process. One that has exited but whose
        // output isn't drained yet is still detached or killed, so that
        // detached() or OnKilled() reports it in place of OnFinished().
        if (detach &&
            current_proc_.GetStatus() != Exec::Status::UNINITIALIZED) {
          DLOG(0) << "Detached - pid: " << current_proc_.pid();
          current_proc_.Detach();
          current_proc_ = {};
          detached_.store(true, std::memory_order_relaxed);
        } else if (current_proc_.GetStatus() != Exec::Status::UNINITIALIZED) {
          if (current_proc_.GetStatus() == Exec::Status::RUNNING) {
            current_proc_.Kill();
            DLOG(0) << "Killed - pid: " << current_proc_.pid();
          }
          any_killed = true;
          death_row_.push_back({std::move(current_proc_), {}});
        }

        // Take the latest process as the new current process.
        current_proc_ = std::move(*procs.begin());
        procs.pop_front();

        // Kill any older processes and move them to death_row_.
        for (auto& proc : procs) {
          if (proc.GetStatus() == Exec::Status::RUNNING) {
            proc.Kill();
            any_killed = true;
            DLOG(0) << "Killed - pid: " << proc.pid();
          }
        }
        for (auto& proc : procs)
          death_row_.push_back({std::move(proc), {}});

        if (any_killed)
          OnKilled();
        else if (kill_requested)
          // A kill was requested but nothing was running to kill: the run's
          // deferred work is all that's left of it.
          OnKillRequested();
        if (current_proc_.GetStatus() == Exec::Status::RUNNING) {
          current_stdin_ = std::move(stdin_data);
          run_id_ = run_id;
          stdin_offset_ = 0;
          stdin_open_ = has_stdin;
          out_splitter_.carryover.clear();
          out_splitter_.cr_line.reset();
          err_splitter_.carryover.clear();
          err_splitter_.cr_line.reset();
          if (show_in_toolbar_)
            BusyTracker::Get().Set(this, std::move(label));
          is_followup_ = false;
          OnStarted();
          DLOG(0) << "Started - pid: " << current_proc_.pid();
        } else {
          // Killed or detached with nothing new to run. A killed process
          // stays listed until it has exited (see below).
          stdin_open_ = false;
          current_stdin_.clear();
          is_followup_ = false;
          if (show_in_toolbar_ && death_row_.empty())
            BusyTracker::Get().Clear(this);
        }
      } else if (!followup_args_.empty()) {
        // Start the follow-up queued by OnFinished(). The process that ended
        // has been cleared; a main-thread process would have taken the branch
        // above instead, superseding the follow-up.
        Exec proc;
        if (proc.Start(followup_args_, false, {}, env_, terminal_stderr_)) {
          current_proc_ = std::move(proc);
          if (show_in_toolbar_)
            BusyTracker::Get().Set(this, CommandLabel(followup_args_));
          followup_args_.clear();
          run_id_ = 0;
          stdin_open_ = false;
          current_stdin_.clear();
          stdin_offset_ = 0;
          out_splitter_.carryover.clear();
          out_splitter_.cr_line.reset();
          err_splitter_.carryover.clear();
          err_splitter_.cr_line.reset();
          is_followup_ = true;
          OnStarted();
          DLOG(0) << "Started follow-up - pid: " << current_proc_.pid();
        } else {
          DLOG(0) << "Follow-up failed to start";
          followup_args_.clear();
        }
      }

      if (stdin_open_) {
        current_stdin_ += more_stdin;
        stdin_close_ = close_stdin;
      }

      // Poll the current process and clear it when terminated.
      if (current_proc_.GetStatus() != Exec::Status::UNINITIALIZED &&
          !Poll(current_proc_)) {
        DLOG(0) << "Terminated - pid: " << current_proc_.pid();
        current_proc_ = {};
        if (show_in_toolbar_ && death_row_.empty() && followup_args_.empty())
          BusyTracker::Get().Clear(this);
      }

      // Poll killed processes and remove them once terminated.
      // Escalate to SIGKILL after a grace period.
      for (auto it = death_row_.begin(); it != death_row_.end();) {
        if (it->proc.GetStatus() != Exec::Status::UNINITIALIZED &&
            Poll(it->proc)) {
          if (it->kill_timer.Elapsed() > 10.0) {
            // Not once reaped, when the pid may have been reused.
            if (it->proc.GetStatus() == Exec::Status::RUNNING)
              it->proc.Kill(true);
            Poll(it->proc);
            DLOG(0) << "Terminated (SIGKILL) - pid: " << it->proc.pid();
            it = death_row_.erase(it);
          } else {
            ++it;
          }
        } else {
          DLOG(0) << "Terminated (SIGINT) - pid: " << it->proc.pid();
          it = death_row_.erase(it);
        }
      }

      // Let the derived class make progress on its deferred work. Last, so
      // its busy entry is re-asserted after the process handling above may
      // have cleared it.
      deferred_work = OnDeferredWork();
    } while (current_proc_.GetStatus() != Exec::Status::UNINITIALIZED ||
             !death_row_.empty() || !followup_args_.empty() || deferred_work);
    busy_.store(false, std::memory_order_relaxed);
    // Listed until the killed processes have exited too, as the main thread
    // may wait for them (see GitCmd::Update()). Clearing the entry wakes the
    // main loop, so it notices. Also when quitting mid-command.
    if (show_in_toolbar_)
      BusyTracker::Get().Clear(this);
    else
      busy_callback_(false);
  }
}

bool Git::Poll(Exec& proc) {
  DCHECK(std::this_thread::get_id() == worker_.get_id());

  bool more = proc.Poll();

  // Write pending stdin data to the current process.
  if (stdin_open_ && proc.pid() == current_proc_.pid()) {
    if (stdin_offset_ < current_stdin_.size()) {
      // As much as the pipe takes: Poll() may sleep before the next pass
      // (a timer tick on Windows) when the process printed nothing, as git
      // doesn't while it reads a list of paths.
      while (stdin_offset_ < current_stdin_.size()) {
        auto written = proc.Write({current_stdin_.data() + stdin_offset_,
                                   current_stdin_.size() - stdin_offset_});
        if (written <= 0) {
          if (written < 0)
            stdin_open_ = false;
          break;
        }
        stdin_offset_ += static_cast<size_t>(written);
      }
    } else if (stdin_close_) {
      proc.CloseStdin();
      stdin_open_ = false;
      current_stdin_.clear();
    } else if (stdin_offset_ > 0) {
      // Everything so far is written; more may come.
      current_stdin_.clear();
      stdin_offset_ = 0;
    }
  }

  // Extract output and clear the buffers to prevent unbounded memory growth.
  std::string out_chunk;
  out_chunk.swap(proc.GetOut());
  std::string err_chunk;
  err_chunk.swap(proc.GetErr());

  if (proc.pid() == current_proc_.pid()) {
    SplitLines(out_splitter_, out_chunk, more, false,
               [this](std::string line, bool) { OnOutput(std::move(line)); });
    SplitLines(err_splitter_, err_chunk, more, true,
               [this](std::string line, bool is_progress) {
                 if (is_progress)
                   OnProgress(std::move(line));
                 else
                   OnError(std::move(line));
               });
  }

  if (!more && proc.pid() == current_proc_.pid()) {
    DLOG(0) << "Finished -  pid: " << current_proc_.pid()
            << ", status: " << static_cast<int>(current_proc_.GetStatus())
            << ", result: " << current_proc_.GetResult();
    OnFinished(proc.GetStatus(), proc.GetResult());
  }

  return more;
}

template <typename OnLine>
void Git::SplitLines(LineSplitter& splitter,
                     std::string& chunk,
                     bool more,
                     bool split_on_cr,
                     OnLine on_line) {
  if (chunk.empty()) {
    // Flush an incomplete last line once the process has finished.
    if (!more && !splitter.carryover.empty())
      on_line(std::exchange(splitter.carryover, {}), false);
    return;
  }

  size_t start = 0;
  if (splitter.cr_line) {
    // The previous chunk ended with a '\r' that was taken as the end of a
    // progress line. If a '\n' follows, it was a "\r\n" line ending: send
    // the line again as a regular line, which replaces the progress line.
    // Nothing was carried over since the previous chunk ended at the '\r'.
    if (chunk[0] == '\n') {
      on_line(std::move(*splitter.cr_line), false);
      start = 1;
    }
    splitter.cr_line.reset();
  } else if (!splitter.carryover.empty()) {
    chunk.insert(0, splitter.carryover);
    splitter.carryover.clear();
  }

  const char* delimiters = split_on_cr ? "\r\n" : "\n";
  for (;;) {
    auto end = chunk.find_first_of(delimiters, start);
    if (end == std::string::npos) {
      if (start < chunk.size()) {
        if (more)
          splitter.carryover = chunk.substr(start);
        else
          on_line(chunk.substr(start), false);
      }
      break;
    }
    std::string line = chunk.substr(start, end - start);
    start = end + 1;
    if (chunk[end] == '\n') {
      on_line(std::move(line), false);
    } else if (start < chunk.size() && chunk[start] == '\n') {
      on_line(std::move(line), false);  // "\r\n" line ending.
      ++start;
    } else if (!line.empty()) {
      if (start == chunk.size() && more)
        splitter.cr_line = line;
      on_line(std::move(line), true);
    }
  }
}
