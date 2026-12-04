// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/askpass.h"

#include <cstdlib>
#include <cstring>
#include <random>
#include <utility>

#include "third_party/kaliber/base/log.h"

// Protocol. The helper connects and sends three NUL-terminated fields: the
// token from the environment, the kind of request ('t', 'c' or 'n') and the
// prompt. The server answers with '1' and the answer, or with '0' if the user
// cancelled, followed by a NUL. The helper reads up to the NUL rather than the
// end of the connection: a process gel starts may hold a copy of the
// connection, which would keep it open after gel closes it.

namespace {

constexpr char kEndpointVar[] = "GEL_ASKPASS_ENDPOINT";
constexpr char kTokenVar[] = "GEL_ASKPASS_TOKEN";
constexpr size_t kMaxRequestSize = size_t{64} * 1024;
// Ends the server's reply.
constexpr std::string_view kEnd("\0", 1);

std::string RandomHex(size_t bytes) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::random_device random;
  std::string hex;
  hex.reserve(bytes * 2);
  for (size_t i = 0; i < bytes; ++i) {
    unsigned value = random() & 0xff;
    hex += kDigits[value >> 4];
    hex += kDigits[value & 0xf];
  }
  return hex;
}

bool TokensEqual(std::string_view a, std::string_view b) {
  if (a.size() != b.size())
    return false;
  unsigned char diff = 0;
  for (size_t i = 0; i < a.size(); ++i)
    diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  return diff == 0;
}

char KindChar(AskpassServer::Kind kind) {
  switch (kind) {
    case AskpassServer::Kind::kConfirm:
      return 'c';
    case AskpassServer::Kind::kNotify:
      return 'n';
    case AskpassServer::Kind::kText:
      break;
  }
  return 't';
}

}  // namespace

void SecureZero(void* data, size_t size) {
  volatile unsigned char* p = static_cast<volatile unsigned char*>(data);
  while (size--)
    *p++ = 0;
}

AskpassServer& AskpassServer::Get() {
  static AskpassServer* server = new AskpassServer();
  return *server;
}

AskpassServer::~AskpassServer() = default;

Exec::Environment AskpassServer::GetEnvironment() {
  if (!started_ && !disabled_) {
    started_ = Start();
    disabled_ = !started_;
  }
  if (!started_)
    return {};
  return {
      {"GIT_ASKPASS", exe_path_},
      {"SSH_ASKPASS", exe_path_},
      // Use SSH_ASKPASS even with a terminal or without DISPLAY. ssh doesn't
      // fall back to the terminal when the user cancels.
      {"SSH_ASKPASS_REQUIRE", "force"},
      // git does, unless told not to. It would wait there for an answer the
      // user doesn't know is asked for.
      {"GIT_TERMINAL_PROMPT", "0"},
      {kEndpointVar, endpoint_},
      {kTokenVar, token_},
  };
}

bool AskpassServer::Start() {
  exe_path_ = ExecutablePath();
  if (exe_path_.empty()) {
    LOG(0) << "Askpass: can't find the executable's path.";
    return false;
  }
  token_ = RandomHex(16);
  if (!Listen()) {
    LOG(0) << "Askpass: can't listen for requests.";
    return false;
  }
  listener_ = std::thread(&AskpassServer::ListenerMain, this);
  return true;
}

void AskpassServer::Stop() {
  disabled_ = true;
  if (!started_)
    return;
  started_ = false;
  quit_.store(true, std::memory_order_relaxed);
  WakeListener();
  listener_.join();
  Unlisten();

  std::map<int, Handle> connections;
  {
    std::scoped_lock scoped_lock(lock_);
    connections.swap(connections_);
    requests_.clear();
  }
  for (auto& [id, handle] : connections) {
    if (WriteAll(handle, "0"))
      WriteAll(handle, kEnd);
    Close(handle);
  }
}

std::vector<AskpassServer::Request> AskpassServer::TakeRequests() {
  std::scoped_lock scoped_lock(lock_);
  return std::exchange(requests_, {});
}

void AskpassServer::Reply(int id, std::string_view answer) {
  Respond(id, true, answer);
}

void AskpassServer::Cancel(int id) {
  Respond(id, false, {});
}

void AskpassServer::Respond(int id, bool ok, std::string_view answer) {
  Handle handle = InvalidHandle();
  {
    std::scoped_lock scoped_lock(lock_);
    auto it = connections_.find(id);
    if (it == connections_.end())
      return;
    handle = it->second;
    connections_.erase(it);
  }
  // Written apart, so that the answer isn't copied. The answer, typed in a
  // text field, has no NUL.
  if (WriteAll(handle, ok ? "1" : "0") && (!ok || WriteAll(handle, answer)))
    WriteAll(handle, kEnd);
  Close(handle);
}

bool AskpassServer::IsGone(int id) {
  std::scoped_lock scoped_lock(lock_);
  auto it = connections_.find(id);
  return it == connections_.end() || IsPeerGone(it->second);
}

void AskpassServer::HandleConnection(Handle handle) {
  std::string message;
  if (!ReadMessage(handle, 3, kMaxRequestSize, message)) {
    Close(handle);
    return;
  }
  std::string_view rest(message);
  auto field = [&rest] {
    size_t end = rest.find('\0');
    std::string_view value = rest.substr(0, end);
    rest.remove_prefix(end + 1);
    return value;
  };
  std::string_view token = field();
  std::string_view kind = field();
  std::string_view prompt = field();
  if (!TokensEqual(token, token_)) {
    LOG(0) << "Askpass: request with a wrong token.";
    Close(handle);
    return;
  }

  Request request;
  request.id = ++next_id_;
  request.kind = kind == "c"   ? Kind::kConfirm
                 : kind == "n" ? Kind::kNotify
                               : Kind::kText;
  request.prompt = prompt;
  {
    std::scoped_lock scoped_lock(lock_);
    connections_[request.id] = handle;
    requests_.push_back(std::move(request));
  }
  if (on_request_)
    on_request_();
}

bool AskpassServer::ReadMessage(Handle handle,
                                int nuls,
                                size_t max,
                                std::string& out) {
  char buffer[4096];
  int found = 0;
  bool ok = true;
  while (found < nuls) {
    long bytes = ReadSome(handle, buffer, sizeof(buffer));
    if (bytes <= 0 || out.size() + bytes > max) {
      ok = false;
      break;
    }
    for (long i = 0; i < bytes; ++i)
      found += buffer[i] == '\0';
    out.append(buffer, bytes);
  }
  // May hold an answer.
  SecureZero(buffer, sizeof(buffer));
  return ok;
}

std::optional<int> AskpassServer::RunHelperIfRequested(int argc, char** argv) {
  const char* endpoint = std::getenv(kEndpointVar);
  const char* token = std::getenv(kTokenVar);
  // git and ssh pass the prompt as the only argument.
  if (!endpoint || !token || argc != 2)
    return std::nullopt;

  std::string prompt = PromptArg(argc, argv);
  Kind kind = Kind::kText;
  if (const char* hint = std::getenv("SSH_ASKPASS_PROMPT")) {
    if (std::strcmp(hint, "confirm") == 0)
      kind = Kind::kConfirm;
    else if (std::strcmp(hint, "none") == 0)
      kind = Kind::kNotify;
  }

  Handle handle = Connect(endpoint);
  if (handle == InvalidHandle()) {
    std::fprintf(stderr, "gel: can't reach gel to ask: %s\n", prompt.c_str());
    return 1;
  }
  std::string request = token;
  request += '\0';
  request += KindChar(kind);
  request += '\0';
  request += prompt;
  request += '\0';
  if (!WriteAll(handle, request)) {
    Close(handle);
    return 1;
  }

  // Reserved, so that growing it leaves no copies of the answer behind.
  std::string reply;
  reply.reserve(kMaxRequestSize + 1);
  bool read = ReadMessage(handle, 1, kMaxRequestSize, reply);
  Close(handle);

  int result = 1;
  if (read && reply[0] == '1') {
    result = 0;
    // Both git and ssh read up to the end of the line.
    reply[reply.find('\0')] = '\n';
    std::string_view answer(reply);
    answer = answer.substr(1, answer.find('\n'));
    if (!WriteStdout(answer))
      result = 1;
  }
  SecureZero(reply.data(), reply.size());
  return result;
}
