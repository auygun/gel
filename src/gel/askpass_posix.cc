// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/askpass.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#if defined(OS_MAC)
#include <mach-o/dyld.h>
#endif

#include "third_party/kaliber/base/log.h"

namespace {

// Self-pipe that wakes ListenerMain() for Stop().
int g_wake_pipe[2] = {-1, -1};

bool FillAddress(const std::string& path, sockaddr_un& address) {
  std::memset(&address, 0, sizeof(address));
  address.sun_family = AF_UNIX;
  if (path.size() >= sizeof(address.sun_path))
    return false;
  std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
  return true;
}

// Keeps writes to a connection the other end has closed from raising SIGPIPE,
// which would terminate the process.
void NoSigPipe([[maybe_unused]] int fd) {
#if defined(SO_NOSIGPIPE)
  int on = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
}

// The descriptors below aren't to be inherited by the processes gel starts.
// A process holding a copy of a connection would keep it open after gel
// closes it. Where they can't be created that way (macOS), they are marked
// right after, and a process started in between gets a copy.

int CloexecSocket() {
#if defined(SOCK_CLOEXEC)
  return socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
#else
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd >= 0)
    fcntl(fd, F_SETFD, FD_CLOEXEC);
  return fd;
#endif
}

int CloexecAccept(int listen_fd) {
#if defined(OS_LINUX)
  return accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
#else
  int fd = accept(listen_fd, nullptr, nullptr);
  if (fd >= 0)
    fcntl(fd, F_SETFD, FD_CLOEXEC);
  return fd;
#endif
}

bool CloexecPipe(int fds[2]) {
#if defined(OS_LINUX)
  return pipe2(fds, O_CLOEXEC) == 0;
#else
  if (pipe(fds) != 0)
    return false;
  fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  return true;
#endif
}

}  // namespace

AskpassServer::Handle AskpassServer::InvalidHandle() {
  return -1;
}

bool AskpassServer::Listen() {
  // A directory only the user can enter keeps other users from connecting.
  // XDG_RUNTIME_DIR is private to the user already, and cleared at logout.
  std::string base;
  for (const char* var : {"XDG_RUNTIME_DIR", "TMPDIR"}) {
    const char* value = std::getenv(var);
    if (value && value[0] == '/') {
      base = value;
      break;
    }
  }
  if (base.empty())
    base = "/tmp";
  if (base.back() != '/')
    base += '/';
  std::string templ = base + "gel-askpass-XXXXXX";
  if (!mkdtemp(templ.data())) {
    DLOG(0) << "mkdtemp failed: " << std::strerror(errno);
    return false;
  }
  dir_ = templ;
  endpoint_ = dir_ + "/socket";

  sockaddr_un address;
  if (!FillAddress(endpoint_, address)) {
    rmdir(dir_.c_str());
    return false;
  }
  listen_fd_ = CloexecSocket();
  if (listen_fd_ < 0) {
    rmdir(dir_.c_str());
    return false;
  }
  if (bind(listen_fd_, reinterpret_cast<sockaddr*>(&address),
           sizeof(address)) != 0 ||
      listen(listen_fd_, 8) != 0 || !CloexecPipe(g_wake_pipe)) {
    DLOG(0) << "Askpass socket failed: " << std::strerror(errno);
    close(listen_fd_);
    listen_fd_ = -1;
    unlink(endpoint_.c_str());
    rmdir(dir_.c_str());
    return false;
  }
  return true;
}

void AskpassServer::ListenerMain() {
  while (!quit_.load(std::memory_order_relaxed)) {
    pollfd fds[2] = {{listen_fd_, POLLIN, 0}, {g_wake_pipe[0], POLLIN, 0}};
    if (poll(fds, 2, -1) < 0) {
      if (errno == EINTR)
        continue;
      DLOG(0) << "Askpass poll failed: " << std::strerror(errno);
      break;
    }
    if (quit_.load(std::memory_order_relaxed) || !(fds[0].revents & POLLIN))
      continue;
    int fd = CloexecAccept(listen_fd_);
    if (fd < 0)
      continue;
    NoSigPipe(fd);
    // The helper sends its request right after connecting. Don't wait for
    // long on one that doesn't.
    timeval timeout = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    HandleConnection(fd);
  }
}

void AskpassServer::WakeListener() {
  char c = 0;
  [[maybe_unused]] auto written = write(g_wake_pipe[1], &c, 1);
}

void AskpassServer::Unlisten() {
  close(listen_fd_);
  listen_fd_ = -1;
  for (int& fd : g_wake_pipe) {
    close(fd);
    fd = -1;
  }
  unlink(endpoint_.c_str());
  rmdir(dir_.c_str());
}

AskpassServer::Handle AskpassServer::Connect(const std::string& endpoint) {
  sockaddr_un address;
  if (!FillAddress(endpoint, address))
    return -1;
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0)
    return -1;
  if (connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) !=
      0) {
    close(fd);
    return -1;
  }
  NoSigPipe(fd);
  return fd;
}

long AskpassServer::ReadSome(Handle handle, char* buffer, size_t size) {
  for (;;) {
    auto bytes = recv(handle, buffer, size, 0);
    if (bytes < 0 && errno == EINTR)
      continue;
    return static_cast<long>(bytes);
  }
}

bool AskpassServer::WriteAll(Handle handle, std::string_view data) {
#if defined(MSG_NOSIGNAL)
  constexpr int kFlags = MSG_NOSIGNAL;
#else
  constexpr int kFlags = 0;  // SO_NOSIGPIPE is set on the socket.
#endif
  while (!data.empty()) {
    auto bytes = send(handle, data.data(), data.size(), kFlags);
    if (bytes < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    data.remove_prefix(static_cast<size_t>(bytes));
  }
  return true;
}

bool AskpassServer::IsPeerGone(Handle handle) {
  // The helper sends nothing after its request, so anything to read is the
  // end of the connection.
  char c;
  auto bytes = recv(handle, &c, 1, MSG_PEEK | MSG_DONTWAIT);
  if (bytes < 0)
    return errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR;
  return true;
}

void AskpassServer::Close(Handle handle) {
  close(handle);
}

bool AskpassServer::WriteStdout(std::string_view data) {
  while (!data.empty()) {
    auto bytes = write(STDOUT_FILENO, data.data(), data.size());
    if (bytes < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    data.remove_prefix(static_cast<size_t>(bytes));
  }
  return true;
}

std::string AskpassServer::ExecutablePath() {
#if defined(OS_MAC)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  if (_NSGetExecutablePath(path.data(), &size) != 0)
    return {};
  path.resize(std::strlen(path.c_str()));
  std::error_code ec;
  auto canonical = std::filesystem::canonical(path, ec);
  return ec ? path : canonical.string();
#else
  // The running executable itself, even after its file was replaced (e.g.
  // rebuilt) or removed, when the path /proc/self/exe links to ends in
  // " (deleted)". The askpass program then always speaks this gel's
  // protocol.
  std::string path = "/proc/" + std::to_string(getpid()) + "/exe";
  if (access(path.c_str(), X_OK) == 0)
    return path;
  std::error_code ec;
  auto target = std::filesystem::read_symlink("/proc/self/exe", ec);
  return ec ? std::string() : target.string();
#endif
}

std::string AskpassServer::PromptArg(int /*argc*/, char** argv) {
  return argv[1];
}
