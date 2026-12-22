// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef BASE_PIPE_H
#define BASE_PIPE_H

#if defined(OS_WIN)
#include <windows.h>
#endif

class Pipe {
 public:
  enum Direction { kRead = 0, kWrite };

  Pipe();
  ~Pipe();

  Pipe(Pipe&& other) noexcept;
  Pipe& operator=(Pipe&& other) noexcept;

  // |buffer_size| is a hint for the size of the pipe's buffer, used on
  // Windows only, where the default is small. 0 picks the default.
  bool Create(unsigned long buffer_size = 0);

#if defined(OS_WIN)
  // Creates the pipe as a named pipe whose name has "msys-" and "-pty" in
  // it, as the pipes of MSYS2 terminals (mintty) do, though not at the start
  // (see the definition). Git for Windows takes a stderr with such a name for
  // a terminal and makes it unbuffered: on a plain pipe, the C runtime holds
  // stderr back in 4 KB blocks, so progress lines, which git doesn't flush,
  // come in bursts.
  bool CreatePtyNamed();
#else
  // Creates a pseudo-terminal instead of a pipe: the read end is its master,
  // the write end its slave, which programs take for a terminal. Git shows
  // progress (e.g. "Enumerating objects") only on a terminal, and for some
  // commands, such as gc, can't be asked to otherwise. The slave doesn't
  // translate "\n" to "\r\n", and isn't made the controlling terminal of
  // the process opening it. Once all the descriptors of the slave are closed,
  // reading the master fails with EIO rather than returning 0.
  bool CreatePty();
#endif

#if defined(OS_WIN)
  HANDLE operator[](int which) const { return handles_[which]; }
  operator bool() const {
    return handles_[kRead] != INVALID_HANDLE_VALUE ||
           handles_[kWrite] != INVALID_HANDLE_VALUE;
  }
#else
  int operator[](int which) const { return fd_[which]; }
  operator bool() const { return fd_[kRead] >= 0 || fd_[kWrite] >= 0; }
#endif

  void CloseAll();
  void Close(int which);

  bool MakeNonBlocking(int which);

 private:
#if defined(OS_WIN)
  HANDLE handles_[2] = {INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE};
#else
  int fd_[2] = {-1, -1};
#endif
};

#endif  // BASE_PIPE_H
