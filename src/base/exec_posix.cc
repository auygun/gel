// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "base/exec.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <mutex>

#include "third_party/kaliber/base/log.h"

extern char** environ;

namespace {

// The message for |err| from the calls a child makes before exec, without
// strerror(), which isn't async-signal-safe. Null for other errors.
const char* ChildErrnoText(int err) {
  switch (err) {
    case ENOENT:
      return "No such file or directory";
    case EACCES:
      return "Permission denied";
    case ENOTDIR:
      return "Not a directory";
    case E2BIG:
      return "Argument list too long";
    case ENOEXEC:
      return "Exec format error";
    case ENOMEM:
      return "Cannot allocate memory";
    case ENAMETOOLONG:
      return "File name too long";
    case ELOOP:
      return "Too many levels of symbolic links";
    case ETXTBSY:
      return "Text file busy";
    case EBADF:
      return "Bad file descriptor";
    default:
      return nullptr;
  }
}

// The parent's environment with |env| added, as "name=value" strings.
std::vector<std::string> BuildEnvironment(const Exec::Environment& env) {
  std::vector<std::string> result;
  for (char** var = environ; *var; ++var) {
    const char* eq = std::strchr(*var, '=');
    size_t name_length = eq ? static_cast<size_t>(eq - *var) : 0;
    bool replaced = false;
    for (auto& [name, value] : env) {
      if (name.size() == name_length &&
          std::strncmp(*var, name.c_str(), name_length) == 0) {
        replaced = true;
        break;
      }
    }
    if (!replaced)
      result.emplace_back(*var);
  }
  for (auto& [name, value] : env) {
    std::string& var = result.emplace_back(name);
    var += '=';
    var += value;
  }
  return result;
}

void* WaitForChild(void* arg) {
  auto pid = static_cast<pid_t>(reinterpret_cast<intptr_t>(arg));
  while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
  }
  return nullptr;
}

// Waits for a detached child to exit, so that it doesn't stay a zombie, and
// count against the user's process limit, until Gel exits. On a thread of
// its own, with a small stack, blocked in waitpid() for that child alone:
// waiting for any child would take the exit status of the ones polled for.
void ReapInBackground(pid_t pid) {
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr,
                            std::max<size_t>(PTHREAD_STACK_MIN, 256 * 1024));
  pthread_t thread;
  if (pthread_create(&thread, &attr, WaitForChild,
                     reinterpret_cast<void*>(static_cast<intptr_t>(pid))) !=
      0) {
    DLOG(0) << "Can't wait for detached pid " << pid;
  }
  pthread_attr_destroy(&attr);
}

}  // namespace

bool Exec::Start(const std::vector<std::string>& args,
                 bool with_stdin,
                 const std::string& working_dir,
                 const Environment& env,
                 bool terminal_stderr) {
  DCHECK(status_ == Status::UNINITIALIZED);

  // Everything the child needs is allocated before fork(): another thread may
  // hold the allocator's lock at the time, which the child would wait on
  // forever.
  std::vector<const char*> pargs;
  pargs.reserve(args.size() + 1);
  for (auto const& arg : args)
    pargs.push_back(arg.c_str());
  pargs.push_back(nullptr);
  std::vector<std::string> env_strings;
  std::vector<char*> envp;
  if (!env.empty()) {
    env_strings = BuildEnvironment(env);
    envp.reserve(env_strings.size() + 1);
    for (auto& var : env_strings)
      envp.push_back(var.data());
    envp.push_back(nullptr);
  }

  // Pipes and pseudo-terminals that can't be created close-on-exec (see
  // pipe.cc) are marked right after. Keeps another thread from starting a
  // process in between, which would inherit them.
  static std::mutex create_and_fork_lock;
  std::scoped_lock lock(create_and_fork_lock);

  // Nothing is left open on failure: Poll() would wait forever for the end
  // of pipes no process is going to close. Also when fork() fails, e.g. at
  // the user's process limit.
  auto fail = [this](const char* what) {
    DLOG(0) << what << " failed: " << std::strerror(errno);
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
  // Falls back to a plain pipe, which only loses git's progress.
  if (!(terminal_stderr && err_pipe_.CreatePty()) && !err_pipe_.Create())
    return fail("err_pipe");

  pid_ = fork();
  if (pid_ < 0)
    return fail("fork()");
  if (pid_ == 0) {
    // Child
    // The parent only sees the exit code, so the reason is written where
    // the program's own errors would have gone: to its stderr, which is the
    // pipe gel reads. A silent -1 (255) tells the user nothing.
    // Only async-signal-safe calls (write(), strlen()) until exec: fork()
    // copied any lock another thread held at the time, e.g. malloc's or the
    // locale's, which strerror() and snprintf() may take, and nothing in
    // the child would ever release it.
    auto fail_child = [](const char* what) {
      int err = errno;
      auto put = [](const char* s) {
        ssize_t ignored = write(STDERR_FILENO, s, strlen(s));
        (void)ignored;
      };
      put("gel: ");
      put(what);
      put(" failed: ");
      if (const char* text = ChildErrnoText(err)) {
        put(text);
      } else {
        char num[24];
        char* p = num + sizeof(num);
        *--p = '\0';
        unsigned value = err < 0 ? 0u : static_cast<unsigned>(err);
        do {
          *--p = static_cast<char>('0' + value % 10);
          value /= 10;
        } while (value != 0);
        put("errno ");
        put(p);
      }
      put("\n");
      _exit(-1);
    };
    if (with_stdin) {
      if (dup2(in_pipe_[Pipe::kRead], STDIN_FILENO) < 0)
        fail_child("dup2");
      in_pipe_.CloseAll();
    } else {
      close(STDIN_FILENO);
    }
    if (dup2(out_pipe_[Pipe::kWrite], STDOUT_FILENO) < 0 ||
        dup2(err_pipe_[Pipe::kWrite], STDERR_FILENO) < 0)
      fail_child("dup2");
    out_pipe_.CloseAll();
    err_pipe_.CloseAll();

    if (!working_dir.empty() && chdir(working_dir.c_str()) != 0)
      fail_child("chdir");

    // execvp() passes environ on to the program.
    if (!envp.empty())
      environ = envp.data();
    execvp(pargs.front(), const_cast<char* const*>(pargs.data()));
    fail_child("execvp");
  } else {
    status_ = Status::RUNNING;
    if (with_stdin) {
      in_pipe_.Close(Pipe::kRead);
      in_pipe_.MakeNonBlocking(Pipe::kWrite);
#if defined(F_SETNOSIGPIPE)
      // See Write(). macOS can turn SIGPIPE off for the descriptor itself.
      fcntl(in_pipe_[Pipe::kWrite], F_SETNOSIGPIPE, 1);
#endif
    }
    out_pipe_.Close(Pipe::kWrite);
    out_pipe_.MakeNonBlocking(Pipe::kRead);
    err_pipe_.Close(Pipe::kWrite);
    err_pipe_.MakeNonBlocking(Pipe::kRead);
  }
  return true;
}

bool Exec::Poll() {
  DCHECK(status_ != Status::UNINITIALIZED);

  struct pollfd fd[2];
  size_t fds = 0;
  char buffer[32768];

  if (out_pipe_) {
    fd[fds].fd = out_pipe_[Pipe::kRead];
    fd[fds].events = POLLIN;
    ++fds;
  }
  if (err_pipe_) {
    fd[fds].fd = err_pipe_[Pipe::kRead];
    fd[fds].events = POLLIN;
    ++fds;
  }
  if (fds > 0 && poll(fd, fds, 1) < 0) {
    DLOG(0) << "poll failed";
    status_ = Status::SYSTEM_ERROR;
    return false;
  }

  if (out_pipe_) {
    auto bytes_read = read(out_pipe_[Pipe::kRead], buffer, sizeof(buffer));
    if (bytes_read == 0) {
      out_pipe_.Close(Pipe::kRead);
    } else if (bytes_read > 0) {
      out_.append(buffer, bytes_read);
    } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
      DLOG(0) << "read out_pipe failed";
      status_ = Status::SYSTEM_ERROR;
      return false;
    }
  }

  if (err_pipe_) {
    auto bytes_read = read(err_pipe_[Pipe::kRead], buffer, sizeof(buffer));
    // A pseudo-terminal's master fails with EIO, rather than returning 0,
    // once the slave is closed.
    if (bytes_read == 0 || (bytes_read < 0 && errno == EIO)) {
      err_pipe_.Close(Pipe::kRead);
    } else if (bytes_read > 0) {
      err_.append(buffer, bytes_read);
    } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
      DLOG(0) << "read err_pipe failed";
      status_ = Status::SYSTEM_ERROR;
      return false;
    }
  }

  if (status_ == Status::RUNNING) {
    int proc_status = 0;
    pid_t ret = waitpid(pid_, &proc_status, WNOHANG);
    if (ret < 0) {
      DLOG(0) << "waitpid failed";
      status_ = Status::SYSTEM_ERROR;
      return false;
    }
    if (ret != 0) {
      if (WIFEXITED(proc_status)) {
        status_ = Status::EXITED;
        result_ = WEXITSTATUS(proc_status);
      } else if (WIFSIGNALED(proc_status) && WTERMSIG(proc_status) == SIGINT) {
        status_ = Status::KILLED;
      } else {
        DLOG(0) << "exec_status: " << proc_status;
        status_ = Status::SYSTEM_ERROR;
        return false;
      }
    }
  }

  return out_pipe_ || err_pipe_ || status_ == Status::RUNNING;
}

bool Exec::Kill(bool terminate) {
  DCHECK(status_ != Status::UNINITIALIZED);

  // Not without a process, e.g. after Start() failed: kill() takes 0 for the
  // process group and -1 for every process the user may signal.
  if (pid_ <= 0)
    return false;
  if (kill(pid_, terminate ? SIGKILL : SIGINT)) {
    DLOG(0) << "kill failed";
    status_ = Status::SYSTEM_ERROR;
    return false;
  }
  return true;
}

void Exec::Detach() {
  in_pipe_.CloseAll();
  out_pipe_.CloseAll();
  err_pipe_.CloseAll();
  out_.clear();
  err_.clear();
  // Not once Poll() has reaped it, when the pid may belong to another
  // process by now.
  if (status_ == Status::RUNNING && pid_ > 0)
    ReapInBackground(pid_);
  status_ = Status::UNINITIALIZED;
  pid_ = 0;
}

int64_t Exec::Write(std::span<const char> data) {
  // A child that exits before reading all of its input (e.g. git rejecting an
  // invalid argument) makes the write raise SIGPIPE, which terminates the
  // whole process by default.
#if defined(F_SETNOSIGPIPE)
  // Turned off for the descriptor in Start().
  auto written = write(in_pipe_[Pipe::kWrite], data.data(), data.size());
#else
  // Block SIGPIPE on this thread for the write and discard it if it was
  // raised, leaving the process-wide disposition alone.
  sigset_t sigpipe_set, old_set;
  sigemptyset(&sigpipe_set);
  sigaddset(&sigpipe_set, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &sigpipe_set, &old_set);
  auto written = write(in_pipe_[Pipe::kWrite], data.data(), data.size());
  int write_errno = errno;
  if (written < 0 && write_errno == EPIPE) {
    // Consume the SIGPIPE the failed write left pending on this thread.
    timespec zero = {};
    sigtimedwait(&sigpipe_set, nullptr, &zero);
  }
  pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
  errno = write_errno;
#endif
  if (written < 0) {
    if (errno == EAGAIN || errno == EWOULDBLOCK)
      return 0;
    return -1;
  }
  return written;
}
