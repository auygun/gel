// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef BASE_EXEC_H
#define BASE_EXEC_H

#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "base/pipe.h"

class Exec {
 public:
  enum class Status { UNINITIALIZED, RUNNING, EXITED, KILLED, SYSTEM_ERROR };

  // Environment variables (name, value) set for the child on top of the
  // parent's environment, replacing any of the same name.
  using Environment = std::vector<std::pair<std::string, std::string>>;

  Exec() = default;

#if defined(OS_WIN)
  ~Exec();
  Exec(Exec&& other) noexcept;
  Exec& operator=(Exec&& other) noexcept;
#else
  ~Exec() = default;
  Exec(Exec&& other) noexcept = default;
  Exec& operator=(Exec&& other) noexcept = default;
#endif

  // Starts |args|, the program and its arguments. The program is searched in
  // PATH unless it has a directory. It runs in |working_dir|, or in the
  // current directory when empty, with |env| added to the environment.
  // With |terminal_stderr|, stderr is something git takes for a terminal: a
  // pseudo-terminal (see Pipe::CreatePty()), or on Windows a pipe named like
  // those of MSYS2 terminals (see Pipe::CreatePtyNamed()). Falls back to a
  // plain pipe.
  bool Start(const std::vector<std::string>& args,
             bool with_stdin = false,
             const std::string& working_dir = {},
             const Environment& env = {},
             bool terminal_stderr = false);

  bool Poll();

  // Asks the process to exit, giving git the chance to remove its lock files
  // (e.g. index.lock), or with |terminate| ends it at once. On POSIX it sends
  // SIGINT or SIGKILL. On Windows, where there are no signals, the process
  // and the git processes it runs are made to call ExitProcess(), as Git for
  // Windows ends processes gently, which runs git's cleanup at exit.
  // |terminate| uses TerminateProcess() on them.
  bool Kill(bool terminate = false);

  // Detach the child process, allowing it to continue running independently.
  // Closes all pipes and releases process handles without killing or waiting.
  // On POSIX, a thread waits for it in the background, so that it doesn't
  // stay a zombie once it exits.
  void Detach();

  // Write data to the child's stdin. Only valid after Start() with
  // with_stdin=true and before CloseStdin(). Never blocks. Returns the number
  // of bytes written, which may be less than data.size() if the pipe buffer
  // is full. Returns 0 if the pipe would block, -1 on error.
  int64_t Write(std::span<const char> data);

  // Close the stdin pipe, signalling EOF to the child process.
  void CloseStdin();

  Status GetStatus() const { return status_; }

  int GetResult() const { return result_; }

  std::string& GetOut() { return out_; }
  std::string& GetErr() { return err_; }

  int pid() const { return pid_; }

 private:
  Status status_ = Status::UNINITIALIZED;
  int result_ = 0;
  int pid_ = 0;
#if defined(OS_WIN)
  HANDLE process_handle_ = INVALID_HANDLE_VALUE;
  HANDLE thread_handle_ = INVALID_HANDLE_VALUE;
  bool killed_ = false;
  // The git processes the process runs, asked to exit by Kill() too. The
  // process counts as killed once they have exited as well.
  std::vector<HANDLE> kill_targets_;
  // When Kill() asked the processes to exit, in GetTickCount64() time, or 0
  // once they were terminated or weren't killed. Poll() terminates them if
  // they take too long.
  ULONGLONG gentle_kill_time_ = 0;
#endif
  Pipe in_pipe_;
  Pipe out_pipe_;
  Pipe err_pipe_;
  std::string out_;
  std::string err_;
};

#endif  // BASE_EXEC_H
