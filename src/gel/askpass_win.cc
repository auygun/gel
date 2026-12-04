// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/askpass.h"

#include <windows.h>

#include <shellapi.h>

#include <string>

#include "third_party/kaliber/base/log.h"

namespace {

std::string WideToUtf8(const wchar_t* text, int length) {
  int size = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr,
                                 nullptr);
  if (size <= 0)
    return {};
  std::string utf8(static_cast<size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, length, utf8.data(), size, nullptr,
                      nullptr);
  return utf8;
}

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

HANDLE CreatePipeInstance(const std::wstring& name, bool first) {
  DWORD open_mode = PIPE_ACCESS_DUPLEX;
  if (first)
    open_mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
  return CreateNamedPipeW(name.c_str(), open_mode,
                          PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
                              PIPE_REJECT_REMOTE_CLIENTS,
                          PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, nullptr);
}

}  // namespace

AskpassServer::Handle AskpassServer::InvalidHandle() {
  return INVALID_HANDLE_VALUE;
}

bool AskpassServer::Listen() {
  // Other users can't connect for writing with the default security of the
  // pipe, and FILE_FLAG_FIRST_PIPE_INSTANCE fails if someone else created
  // the name first. The token guards against the rest.
  endpoint_ = "\\\\.\\pipe\\gel-askpass-" +
              std::to_string(GetCurrentProcessId()) + "-" + token_.substr(0, 8);
  next_pipe_ = CreatePipeInstance(Utf8ToWide(endpoint_), true);
  if (next_pipe_ == INVALID_HANDLE_VALUE) {
    DLOG(0) << "CreateNamedPipe failed: " << GetLastError();
    return false;
  }
  return true;
}

void AskpassServer::ListenerMain() {
  std::wstring name = Utf8ToWide(endpoint_);
  while (!quit_.load(std::memory_order_relaxed)) {
    if (next_pipe_ == INVALID_HANDLE_VALUE) {
      next_pipe_ = CreatePipeInstance(name, false);
      if (next_pipe_ == INVALID_HANDLE_VALUE) {
        DLOG(0) << "CreateNamedPipe failed: " << GetLastError();
        break;
      }
    }
    BOOL connected = ConnectNamedPipe(next_pipe_, nullptr)
                         ? TRUE
                         : GetLastError() == ERROR_PIPE_CONNECTED;
    if (quit_.load(std::memory_order_relaxed))
      break;
    if (!connected) {
      CloseHandle(next_pipe_);
      next_pipe_ = INVALID_HANDLE_VALUE;
      continue;
    }
    HANDLE handle = next_pipe_;
    next_pipe_ = INVALID_HANDLE_VALUE;
    HandleConnection(handle);
  }
}

void AskpassServer::WakeListener() {
  // Cancelling the thread's I/O ends a read of a request, and connecting a
  // wait in ConnectNamedPipe() it hadn't started yet. No retries: if every
  // pipe instance is busy, the thread is reading and was cancelled.
  CancelSynchronousIo(listener_.native_handle());
  HANDLE handle =
      CreateFileW(Utf8ToWide(endpoint_).c_str(), GENERIC_READ | GENERIC_WRITE,
                  0, nullptr, OPEN_EXISTING, 0, nullptr);
  if (handle != INVALID_HANDLE_VALUE)
    CloseHandle(handle);
}

void AskpassServer::Unlisten() {
  if (next_pipe_ != INVALID_HANDLE_VALUE) {
    CloseHandle(next_pipe_);
    next_pipe_ = INVALID_HANDLE_VALUE;
  }
}

AskpassServer::Handle AskpassServer::Connect(const std::string& endpoint) {
  std::wstring name = Utf8ToWide(endpoint);
  for (int attempt = 0; attempt < 50; ++attempt) {
    HANDLE handle = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle != INVALID_HANDLE_VALUE)
      return handle;
    // All instances are busy until the server creates the next one.
    if (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeW(name.c_str(), 100))
      Sleep(10);
  }
  return INVALID_HANDLE_VALUE;
}

long AskpassServer::ReadSome(Handle handle, char* buffer, size_t size) {
  DWORD bytes = 0;
  if (!ReadFile(handle, buffer, static_cast<DWORD>(size), &bytes, nullptr)) {
    DWORD error = GetLastError();
    return error == ERROR_BROKEN_PIPE ? 0 : -1;
  }
  return static_cast<long>(bytes);
}

bool AskpassServer::WriteAll(Handle handle, std::string_view data) {
  while (!data.empty()) {
    DWORD bytes = 0;
    if (!WriteFile(handle, data.data(), static_cast<DWORD>(data.size()), &bytes,
                   nullptr)) {
      return false;
    }
    data.remove_prefix(bytes);
  }
  return true;
}

bool AskpassServer::IsPeerGone(Handle handle) {
  DWORD available = 0;
  if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr))
    return true;
  // The helper sends nothing after its request.
  return available > 0;
}

void AskpassServer::Close(Handle handle) {
  FlushFileBuffers(handle);
  CloseHandle(handle);
}

bool AskpassServer::WriteStdout(std::string_view data) {
  HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  if (out == nullptr || out == INVALID_HANDLE_VALUE)
    return false;
  return WriteAll(out, data);
}

std::string AskpassServer::ExecutablePath() {
  std::wstring path(MAX_PATH, L'\0');
  for (;;) {
    DWORD length = GetModuleFileNameW(nullptr, path.data(),
                                      static_cast<DWORD>(path.size()));
    if (length == 0)
      return {};
    if (length < path.size())
      return WideToUtf8(path.data(), static_cast<int>(length));
    path.resize(path.size() * 2);
  }
}

std::string AskpassServer::PromptArg(int argc, char** argv) {
  // argv is in the ANSI code page, which may not hold all of the prompt.
  int wargc = 0;
  LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
  std::string prompt;
  if (wargv && wargc == argc)
    prompt = WideToUtf8(wargv[1], -1);
  else
    prompt = argv[1];
  if (wargv)
    LocalFree(wargv);
  // WideToUtf8() with -1 includes the terminating NUL.
  if (!prompt.empty() && prompt.back() == '\0')
    prompt.pop_back();
  return prompt;
}
