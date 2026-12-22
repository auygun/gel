// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "base/pipe.h"

#if defined(OS_WIN)
#include <atomic>
#include <string>
#else
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#if defined(OS_APPLE)
#include <util.h>
#else
#include <pty.h>
#endif
#endif

#if !defined(OS_WIN)
namespace {

// Pipes aren't inherited by the processes started, but for the ends dup2()ed
// to a child's stdin, stdout and stderr, which dup2() makes inheritable. A
// process holding a copy of another one's pipe keeps it open, e.g. the write
// end of a git command's stdin, so that git never sees the end of its input.
// Where a descriptor can't be created that way, it is marked right after, and
// Exec keeps processes from being started in between.
void SetCloseOnExec(int fd) {
  fcntl(fd, F_SETFD, FD_CLOEXEC);
}

}  // namespace
#endif

Pipe::Pipe() = default;

Pipe::~Pipe() {
  CloseAll();
}

Pipe::Pipe(Pipe&& other) noexcept {
#if defined(OS_WIN)
  handles_[0] = other.handles_[0];
  handles_[1] = other.handles_[1];
  other.handles_[0] = other.handles_[1] = INVALID_HANDLE_VALUE;
#else
  fd_[0] = other.fd_[0];
  fd_[1] = other.fd_[1];
  other.fd_[0] = other.fd_[1] = -1;
#endif
}

Pipe& Pipe::operator=(Pipe&& other) noexcept {
  CloseAll();
#if defined(OS_WIN)
  handles_[0] = other.handles_[0];
  handles_[1] = other.handles_[1];
  other.handles_[0] = other.handles_[1] = INVALID_HANDLE_VALUE;
#else
  fd_[0] = other.fd_[0];
  fd_[1] = other.fd_[1];
  other.fd_[0] = other.fd_[1] = -1;
#endif
  return *this;
}

bool Pipe::Create(unsigned long buffer_size) {
#if defined(OS_WIN)
  SECURITY_ATTRIBUTES sa = {};
  sa.nLength = sizeof(SECURITY_ATTRIBUTES);
  sa.bInheritHandle = TRUE;
  return CreatePipe(&handles_[kRead], &handles_[kWrite], &sa, buffer_size) != 0;
#elif defined(OS_LINUX)
  return pipe2(fd_, O_CLOEXEC) == 0;
#else
  if (pipe(fd_))
    return false;
  SetCloseOnExec(fd_[kRead]);
  SetCloseOnExec(fd_[kWrite]);
  return true;
#endif
}

#if defined(OS_WIN)
bool Pipe::CreatePtyNamed() {
  // Unique to this pipe. Git checks only that the name contains "msys-" (or
  // "cygwin-") and "-pty". The programs git runs (hooks, helpers) inherit
  // the pipe and may look at its name too, and wrongly taking it for a
  // terminal could make them write escape sequences or wait for input. Not
  // starting with "msys-" keeps the stricter checks from matching: Rust's
  // standard library wants the name to start with it, the MSYS2 runtime (as
  // in sh.exe running hooks) wants its installation's key after it, and Go's
  // go-isatty wants the whole MSYS2 format.
  static std::atomic<unsigned long> counter{0};
  std::wstring name = L"\\\\.\\pipe\\gel-msys-" +
                      std::to_wstring(GetCurrentProcessId()) + L"-" +
                      std::to_wstring(counter.fetch_add(1)) + L"-pty-stderr";

  // Inheritable, like the ends Create() makes. The caller turns inheritance
  // off for its own end.
  SECURITY_ATTRIBUTES sa = {};
  sa.nLength = sizeof(SECURITY_ATTRIBUTES);
  sa.bInheritHandle = TRUE;
  // A single instance, opened by us right away, so no other process can
  // connect to it. Writes wait on a full buffer, so give it room.
  constexpr DWORD kBufferSize = 65536;
  handles_[kRead] = CreateNamedPipeW(
      name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
          PIPE_REJECT_REMOTE_CLIENTS,
      1, kBufferSize, kBufferSize, 0, &sa);
  if (handles_[kRead] == INVALID_HANDLE_VALUE)
    return false;
  handles_[kWrite] = CreateFileW(name.c_str(), GENERIC_WRITE, 0, &sa,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handles_[kWrite] == INVALID_HANDLE_VALUE) {
    Close(kRead);
    return false;
  }
  return true;
}
#else
bool Pipe::CreatePty() {
  // openpty() opens the slave with O_NOCTTY.
  if (openpty(&fd_[kRead], &fd_[kWrite], nullptr, nullptr, nullptr) != 0)
    return false;
  SetCloseOnExec(fd_[kRead]);
  SetCloseOnExec(fd_[kWrite]);
  // Pass "\n" through as it is, rather than as "\r\n".
  termios attrs;
  if (tcgetattr(fd_[kWrite], &attrs) == 0) {
    attrs.c_oflag &= ~OPOST;
    tcsetattr(fd_[kWrite], TCSANOW, &attrs);
  }
  return true;
}
#endif

void Pipe::CloseAll() {
  Close(kRead);
  Close(kWrite);
}

void Pipe::Close(int which) {
#if defined(OS_WIN)
  if (handles_[which] != INVALID_HANDLE_VALUE) {
    CloseHandle(handles_[which]);
    handles_[which] = INVALID_HANDLE_VALUE;
  }
#else
  if (fd_[which] >= 0) {
    close(fd_[which]);
    fd_[which] = -1;
  }
#endif
}

bool Pipe::MakeNonBlocking(int which) {
#if defined(OS_WIN)
  // Windows anonymous pipes don't support non-blocking mode directly.
  // Exec::Poll uses PeekNamedPipe for non-blocking reads instead.
  return handles_[which] != INVALID_HANDLE_VALUE;
#else
  if (fd_[which] < 0)
    return false;
  auto flags = fcntl(fd_[which], F_GETFL, 0);
  if (flags < 0)
    return false;
  if (flags & O_NONBLOCK)
    return true;
  return fcntl(fd_[which], F_SETFL, flags | O_NONBLOCK) != 0;
#endif
}
