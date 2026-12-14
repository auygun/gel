// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "base/exec.h"

#include <algorithm>
#include <cwchar>
#include <string>
#include <utility>
#include <vector>

#include "third_party/kaliber/base/log.h"

namespace {

std::wstring Utf8ToWide(const std::string& text) {
  int size = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                 static_cast<int>(text.size()), nullptr, 0);
  if (size <= 0)
    return {};
  std::wstring wide(static_cast<size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                      wide.data(), size);
  return wide;
}

// The parent's environment with |env| added, as an environment block for
// CREATE_UNICODE_ENVIRONMENT: "name=value" strings, each terminated by a
// NUL, with another NUL after the last.
std::wstring BuildEnvironmentBlock(const Exec::Environment& env) {
  std::vector<std::pair<std::wstring, std::wstring>> added;
  for (auto& [name, value] : env)
    added.emplace_back(Utf8ToWide(name), Utf8ToWide(value));

  std::wstring block;
  if (wchar_t* strings = GetEnvironmentStringsW()) {
    for (const wchar_t* var = strings; *var; var += wcslen(var) + 1) {
      // Names of hidden variables such as "=C:" start with '='.
      const wchar_t* eq = wcschr(var + 1, L'=');
      size_t name_length = eq ? static_cast<size_t>(eq - var) : 0;
      bool replaced = false;
      for (auto& [name, value] : added) {
        if (name.size() == name_length &&
            _wcsnicmp(var, name.c_str(), name_length) == 0) {
          replaced = true;
          break;
        }
      }
      if (!replaced) {
        block += var;
        block += L'\0';
      }
    }
    FreeEnvironmentStringsW(strings);
  }
  for (auto& [name, value] : added) {
    block += name;
    block += L'=';
    block += value;
    block += L'\0';
  }
  block += L'\0';
  return block;
}

}  // namespace

Exec::~Exec() {
  if (process_handle_ != INVALID_HANDLE_VALUE)
    CloseHandle(process_handle_);
  if (thread_handle_ != INVALID_HANDLE_VALUE)
    CloseHandle(thread_handle_);
}

Exec::Exec(Exec&& other) noexcept
    : status_(other.status_),
      result_(other.result_),
      pid_(other.pid_),
      process_handle_(other.process_handle_),
      thread_handle_(other.thread_handle_),
      killed_(other.killed_),
      in_pipe_(std::move(other.in_pipe_)),
      out_pipe_(std::move(other.out_pipe_)),
      err_pipe_(std::move(other.err_pipe_)),
      out_(std::move(other.out_)),
      err_(std::move(other.err_)) {
  other.status_ = Status::UNINITIALIZED;
  other.result_ = 0;
  other.pid_ = 0;
  other.process_handle_ = INVALID_HANDLE_VALUE;
  other.thread_handle_ = INVALID_HANDLE_VALUE;
  other.killed_ = false;
}

Exec& Exec::operator=(Exec&& other) noexcept {
  if (this != &other) {
    if (process_handle_ != INVALID_HANDLE_VALUE)
      CloseHandle(process_handle_);
    if (thread_handle_ != INVALID_HANDLE_VALUE)
      CloseHandle(thread_handle_);
    status_ = other.status_;
    result_ = other.result_;
    pid_ = other.pid_;
    process_handle_ = other.process_handle_;
    thread_handle_ = other.thread_handle_;
    killed_ = other.killed_;
    in_pipe_ = std::move(other.in_pipe_);
    out_pipe_ = std::move(other.out_pipe_);
    err_pipe_ = std::move(other.err_pipe_);
    out_ = std::move(other.out_);
    err_ = std::move(other.err_);
    other.status_ = Status::UNINITIALIZED;
    other.result_ = 0;
    other.pid_ = 0;
    other.process_handle_ = INVALID_HANDLE_VALUE;
    other.thread_handle_ = INVALID_HANDLE_VALUE;
    other.killed_ = false;
  }
  return *this;
}

bool Exec::Start(const std::vector<std::string>& args,
                 bool with_stdin,
                 const std::string& working_dir,
                 const Environment& env,
                 bool terminal_stderr) {
  DCHECK(status_ == Status::UNINITIALIZED);

  // Nothing is left open on failure: Poll() would wait forever for the end
  // of pipes no process is going to close.
  auto fail = [this](const char* what) {
    DLOG(0) << what << " failed: " << GetLastError();
    in_pipe_.CloseAll();
    out_pipe_.CloseAll();
    err_pipe_.CloseAll();
    pid_ = 0;
    status_ = Status::SYSTEM_ERROR;
    return false;
  };
  if (with_stdin && !in_pipe_.Create())
    return fail("in_pipe");
  if (!out_pipe_.Create())
    return fail("out_pipe");
  // Falls back to a plain pipe, which only loses the unbuffered stderr.
  if (!(terminal_stderr && err_pipe_.CreatePtyNamed()) && !err_pipe_.Create())
    return fail("err_pipe");

  // Prevent the parent-side handles from being inherited by the child process.
  if (with_stdin)
    SetHandleInformation(in_pipe_[Pipe::kWrite], HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(out_pipe_[Pipe::kRead], HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(err_pipe_[Pipe::kRead], HANDLE_FLAG_INHERIT, 0);

  // Build the command line string with each argument quoted and escaped, as
  // the C runtime parses it back into arguments: backslashes are literal
  // except before a '"', where 2n of them stand for n backslashes, and 2n+1
  // for n backslashes and a literal '"'.
  std::string cmd_line;
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0)
      cmd_line += ' ';
    cmd_line += '"';
    size_t num_backslashes = 0;
    for (char c : args[i]) {
      if (c == '\\') {
        // Written once it is known whether a '"' follows.
        ++num_backslashes;
        continue;
      }
      if (c == '"')
        cmd_line.append(num_backslashes * 2 + 1, '\\');
      else
        cmd_line.append(num_backslashes, '\\');
      cmd_line += c;
      num_backslashes = 0;
    }
    // Followed by the closing quote, which they must not escape.
    cmd_line.append(num_backslashes * 2, '\\');
    cmd_line += '"';
  }

  STARTUPINFOA si = {};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = with_stdin ? in_pipe_[Pipe::kRead] : INVALID_HANDLE_VALUE;
  si.hStdOutput = out_pipe_[Pipe::kWrite];
  si.hStdError = err_pipe_[Pipe::kWrite];

  std::wstring env_block;
  DWORD flags = CREATE_NO_WINDOW;
  if (!env.empty()) {
    env_block = BuildEnvironmentBlock(env);
    flags |= CREATE_UNICODE_ENVIRONMENT;
  }

  PROCESS_INFORMATION pi = {};
  if (!CreateProcessA(nullptr, cmd_line.data(), nullptr, nullptr, TRUE, flags,
                      env.empty() ? nullptr : env_block.data(),
                      working_dir.empty() ? nullptr : working_dir.c_str(), &si,
                      &pi)) {
    return fail("CreateProcess");
  }

  process_handle_ = pi.hProcess;
  thread_handle_ = pi.hThread;
  pid_ = static_cast<int>(pi.dwProcessId);
  status_ = Status::RUNNING;

  // Close the child-side handles since the child has inherited them.
  if (with_stdin) {
    in_pipe_.Close(Pipe::kRead);
    // Writes to a pipe block until the child reads them, which could leave
    // the caller stuck writing while the child waits for its output to be
    // read. Make them return at once instead, writing what fits, as on POSIX.
    // Anonymous pipes are named pipes, so this applies to them too.
    DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
    if (!SetNamedPipeHandleState(in_pipe_[Pipe::kWrite], &mode, nullptr,
                                 nullptr)) {
      DLOG(0) << "SetNamedPipeHandleState failed: " << GetLastError();
    }
  }
  out_pipe_.Close(Pipe::kWrite);
  err_pipe_.Close(Pipe::kWrite);

  return true;
}

bool Exec::Poll() {
  DCHECK(status_ != Status::UNINITIALIZED);

  char buffer[32768];
  // Whether this pass read anything, so more may be waiting.
  bool read_any = false;

  if (out_pipe_) {
    DWORD available = 0;
    if (PeekNamedPipe(out_pipe_[Pipe::kRead], nullptr, 0, nullptr, &available,
                      nullptr)) {
      if (available > 0) {
        DWORD bytes_read = 0;
        DWORD to_read =
            (std::min)(available, static_cast<DWORD>(sizeof(buffer)));
        if (ReadFile(out_pipe_[Pipe::kRead], buffer, to_read, &bytes_read,
                     nullptr) &&
            bytes_read > 0) {
          out_.append(buffer, bytes_read);
          read_any = true;
        }
      }
    } else {
      // Pipe broken (child closed its end).
      out_pipe_.Close(Pipe::kRead);
    }
  }

  if (err_pipe_) {
    DWORD available = 0;
    if (PeekNamedPipe(err_pipe_[Pipe::kRead], nullptr, 0, nullptr, &available,
                      nullptr)) {
      if (available > 0) {
        DWORD bytes_read = 0;
        DWORD to_read =
            (std::min)(available, static_cast<DWORD>(sizeof(buffer)));
        if (ReadFile(err_pipe_[Pipe::kRead], buffer, to_read, &bytes_read,
                     nullptr) &&
            bytes_read > 0) {
          err_.append(buffer, bytes_read);
          read_any = true;
        }
      }
    } else {
      err_pipe_.Close(Pipe::kRead);
    }
  }

  if (status_ == Status::RUNNING) {
    DWORD ret = WaitForSingleObject(process_handle_, 0);
    if (ret == WAIT_OBJECT_0) {
      if (killed_) {
        status_ = Status::KILLED;
      } else {
        DWORD exit_code = 0;
        GetExitCodeProcess(process_handle_, &exit_code);
        status_ = Status::EXITED;
        result_ = static_cast<int>(exit_code);
      }
    } else if (ret == WAIT_FAILED) {
      DLOG(0) << "WaitForSingleObject failed: " << GetLastError();
      status_ = Status::SYSTEM_ERROR;
      return false;
    }
  }

  bool more = out_pipe_ || err_pipe_ || status_ == Status::RUNNING;
  // The pipes can't be waited on, so the caller polls in a loop. Sleep only
  // when the child had nothing for us, to not spin a core while it works:
  // Sleep(1) usually lasts a whole timer tick (about 15.6 ms), which after
  // every read would hold the output back to a pipe buffer per tick.
  if (more && !read_any)
    Sleep(1);
  return more;
}

bool Exec::Kill(bool /*terminate*/) {
  DCHECK(status_ != Status::UNINITIALIZED);

  // Not without a process, e.g. after Start() failed: INVALID_HANDLE_VALUE
  // is also the pseudo handle of the current process, i.e. Gel.
  if (process_handle_ == INVALID_HANDLE_VALUE)
    return false;
  if (!TerminateProcess(process_handle_, 1)) {
    DLOG(0) << "TerminateProcess failed: " << GetLastError();
    status_ = Status::SYSTEM_ERROR;
    return false;
  }
  killed_ = true;
  return true;
}

void Exec::Detach() {
  in_pipe_.CloseAll();
  out_pipe_.CloseAll();
  err_pipe_.CloseAll();
  out_.clear();
  err_.clear();
  if (process_handle_ != INVALID_HANDLE_VALUE) {
    CloseHandle(process_handle_);
    process_handle_ = INVALID_HANDLE_VALUE;
  }
  if (thread_handle_ != INVALID_HANDLE_VALUE) {
    CloseHandle(thread_handle_);
    thread_handle_ = INVALID_HANDLE_VALUE;
  }
  status_ = Status::UNINITIALIZED;
  pid_ = 0;
  killed_ = false;
}

int64_t Exec::Write(std::span<const char> data) {
  // The pipe is in PIPE_NOWAIT mode (see Start()). A write bigger than the
  // free space in the pipe's buffer then writes nothing at all rather than
  // what fits, so try smaller pieces until one fits or the pipe is full.
  // Writes up to the buffer size go through whole once there is room.
  constexpr DWORD kMaxWrite = 4096;
  DWORD size = static_cast<DWORD>(
      (std::min)(data.size(), static_cast<size_t>(kMaxWrite)));
  while (size > 0) {
    DWORD written = 0;
    if (!WriteFile(in_pipe_[Pipe::kWrite], data.data(), size, &written,
                   nullptr)) {
      return -1;  // e.g. ERROR_NO_DATA: the child closed its end.
    }
    if (written > 0)
      return static_cast<int64_t>(written);
    size /= 2;
  }
  return 0;  // Full: try again later.
}
