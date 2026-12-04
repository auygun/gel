// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_ASKPASS_H
#define GEL_ASKPASS_H

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "base/exec.h"

// Lets git and ssh ask the user for passwords, passphrases and confirmations
// in the console instead of on the terminal gel was started from (or nowhere,
// when started from the desktop).
//
// Git commands get an environment (GetEnvironment()) that makes gel's own
// executable their askpass program (GIT_ASKPASS, SSH_ASKPASS). Started that
// way, gel doesn't open a window: RunHelperIfRequested() sends the prompt to
// the running gel over a local socket (a named pipe on Windows), waits for the
// answer and prints it for git or ssh to read.
class AskpassServer {
 public:
  enum class Kind {
    // Asks for text, e.g. a passphrase, or "yes" to accept a host key.
    kText,
    // Asks for permission, answered with yes or no (SSH_ASKPASS_PROMPT is
    // "confirm").
    kConfirm,
    // Only tells the user something, e.g. to touch their security key. Needs
    // no answer (SSH_ASKPASS_PROMPT is "none").
    kNotify,
  };

  struct Request {
    // Identifies the request in Reply(), Cancel() and IsGone().
    int id = 0;
    Kind kind = Kind::kText;
    std::string prompt;
  };

  static AskpassServer& Get();

  AskpassServer(AskpassServer const&) = delete;
  AskpassServer& operator=(AskpassServer const&) = delete;

  // Main thread: the environment variables that make a git command ask gel
  // for passwords. Starts the server on the first call. Empty if the server
  // couldn't be started, or after Stop().
  Exec::Environment GetEnvironment();

  // Main thread: |callback| is called from the server's thread when a request
  // arrives, to wake the main loop. Set before the first GetEnvironment().
  void SetOnRequest(std::function<void()> callback) {
    on_request_ = std::move(callback);
  }

  // Main thread: the requests received since the last call. Each must be
  // answered with Reply() or Cancel().
  std::vector<Request> TakeRequests();

  // Main thread: answers request |id| with |answer|.
  void Reply(int id, std::string_view answer);

  // Main thread: answers request |id| as cancelled by the user.
  void Cancel(int id);

  // Main thread: true if the program that sent request |id| has gone, e.g.
  // killed by ssh when it no longer needs the answer.
  bool IsGone(int id);

  // Main thread: stops the server and removes its socket. Requests not
  // answered yet are cancelled.
  void Stop();

  // Runs gel as the askpass helper if git or ssh started it as one, and
  // returns its exit code. Returns nothing otherwise, to start gel normally.
  static std::optional<int> RunHelperIfRequested(int argc, char** argv);

 private:
#if defined(OS_WIN)
  using Handle = void*;
#else
  using Handle = int;
#endif

  AskpassServer() = default;
  ~AskpassServer();

  // Starts listening and the server's thread.
  bool Start();
  // Answers request |id| and closes its connection.
  void Respond(int id, bool ok, std::string_view answer);
  // Server's thread: reads the request from connection |handle| and queues it
  // for the main thread.
  void HandleConnection(Handle handle);

  // Reads from |handle| into |out| until |nuls| NUL characters have been
  // read. Fails if the connection ends first or |out| would exceed |max|.
  static bool ReadMessage(Handle handle,
                          int nuls,
                          size_t max,
                          std::string& out);

  // Platform-specific parts.

  static Handle InvalidHandle();
  // Creates the socket and sets |endpoint_|.
  bool Listen();
  // Server's thread: accepts connections until |quit_| is set.
  void ListenerMain();
  // Unblocks ListenerMain() once |quit_| is set.
  void WakeListener();
  // Closes the socket and removes it.
  void Unlisten();
  static Handle Connect(const std::string& endpoint);
  // Returns the number of bytes read, 0 at the end, or -1 on error.
  static long ReadSome(Handle handle, char* buffer, size_t size);
  static bool WriteAll(Handle handle, std::string_view data);
  static bool IsPeerGone(Handle handle);
  static void Close(Handle handle);
  static bool WriteStdout(std::string_view data);
  // Absolute path of gel's executable.
  static std::string ExecutablePath();
  // The prompt, git and ssh's first argument to the askpass program.
  static std::string PromptArg(int argc, char** argv);

  std::mutex lock_;
  // Connections waiting for an answer, by request id. Guarded by lock_.
  std::map<int, Handle> connections_;
  // Requests not taken by the main thread yet. Guarded by lock_.
  std::vector<Request> requests_;
  int next_id_ = 0;  // Server's thread.

  // Set by Start(), before the server's thread runs.
  std::string endpoint_;
  std::string token_;
  std::string exe_path_;

  bool started_ = false;
  // Start() failed, or Stop() was called. Nothing is started again.
  bool disabled_ = false;
  std::atomic<bool> quit_{false};
  std::function<void()> on_request_;
  std::thread listener_;

#if defined(OS_WIN)
  // Pipe instance waiting for the next connection.
  Handle next_pipe_ = InvalidHandle();
#else
  int listen_fd_ = -1;
  // Private directory holding the socket.
  std::string dir_;
#endif
};

// Overwrites |size| bytes at |data| with zeros, without the compiler leaving
// it out for memory that isn't read again. For passwords.
void SecureZero(void* data, size_t size);

#endif  // GEL_ASKPASS_H
