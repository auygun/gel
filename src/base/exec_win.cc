// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "base/exec.h"

#include <tlhelp32.h>

#include <algorithm>
#include <cwchar>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "third_party/kaliber/base/log.h"

namespace {

// The buffer of the child's stdin, and the most written to it at once. The
// default holds a few KB, and Poll() sleeps a timer tick (about 15.6 ms)
// whenever the child printed nothing, as git doesn't while it reads the
// paths of --pathspec-from-file=-: a few KB per tick would feed a large
// selection in at a few hundred KB/s.
constexpr DWORD kStdinBufferSize = 1024 * 1024;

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

// The exit code of processes ended by Kill(), that of a process killed by
// SIGINT.
constexpr UINT kKilledExitCode = 128 + 2;

// How long processes asked to exit by Kill() have before Poll() terminates
// them, as Git for Windows waits for them. The cleanup at exit, run after
// the other threads were ended, could wait for something they held. Git
// itself may wait as long for the processes it started.
constexpr ULONGLONG kGentleKillTimeoutMs = 10000;

// What Kill() needs of the processes it ends. CreateRemoteThread() needs the
// first five.
constexpr DWORD kKillAccess =
    PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
    PROCESS_VM_WRITE | PROCESS_VM_READ | PROCESS_TERMINATE | SYNCHRONIZE;

bool HasExited(HANDLE process) {
  return WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
}

void CloseAll(std::vector<HANDLE>& processes) {
  for (HANDLE process : processes)
    CloseHandle(process);
  processes.clear();
}

ULONGLONG CreationTime(HANDLE process) {
  FILETIME creation, exit, kernel, user;
  if (!GetProcessTimes(process, &creation, &exit, &kernel, &user))
    return 0;
  return (static_cast<ULONGLONG>(creation.dwHighDateTime) << 32) |
         creation.dwLowDateTime;
}

// The pid of the process that started |process|, or 0 when it can't be told.
// Asked of the process itself, unlike a pid in a process snapshot, which may
// have been given to another process since.
DWORD ParentPid(HANDLE process) {
  using QueryFunction = LONG(NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);
  static const auto query = reinterpret_cast<QueryFunction>(GetProcAddress(
      GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
  // PROCESS_BASIC_INFORMATION, with the members winternl.h leaves unnamed.
  struct BasicInformation {
    LONG exit_status;
    void* peb_base_address;
    ULONG_PTR affinity_mask;
    LONG base_priority;
    ULONG_PTR unique_process_id;
    ULONG_PTR inherited_from_unique_process_id;
  } info = {};
  constexpr ULONG kProcessBasicInformation = 0;
  // Fails with a negative NTSTATUS.
  if (!query || query(process, kProcessBasicInformation, &info, sizeof(info),
                      nullptr) < 0) {
    return 0;
  }
  return static_cast<DWORD>(info.inherited_from_unique_process_id);
}

// Whether |process| runs a program named git.exe.
bool IsGit(HANDLE process) {
  std::wstring path(32768, L'\0');
  DWORD size = static_cast<DWORD>(path.size());
  if (!QueryFullProcessImageNameW(process, 0, path.data(), &size))
    return false;
  path.resize(size);
  size_t slash = path.find_last_of(L"\\/");
  size_t name = slash == std::wstring::npos ? 0 : slash + 1;
  return _wcsicmp(path.c_str() + name, L"git.exe") == 0;
}

// Opens the git processes |root| runs, and those these run in turn. With git
// started through Git for Windows' cmd\git.exe, a launcher that waits for
// mingw64\bin\git.exe, the git doing the work is one of them. The others,
// e.g. ssh or hooks, are left to git, which ends those it started as it
// exits, as on POSIX, where SIGINT goes to git alone.
std::vector<HANDLE> OpenGitDescendants(HANDLE root, DWORD root_pid) {
  struct Git {
    DWORD pid;
    DWORD parent_pid;
  };
  std::vector<HANDLE> found;
  // Opened processes that aren't killed, e.g. those that have exited. Their
  // children are still looked for.
  std::vector<HANDLE> not_killed;
  // (pid, creation time) of the processes whose children are looked for.
  // Their handles stay open, so their pids aren't reused meanwhile.
  std::vector<std::pair<DWORD, ULONGLONG>> parents = {
      {root_pid, CreationTime(root)}};
  // Pids already opened. A later pass must not reopen them, and must not take
  // a pid that got reused for a new child as one.
  std::set<DWORD> opened;
  opened.insert(root_pid);

  // The root starts the git.exe that does the work only just after it is
  // created, and a CreateToolhelp32Snapshot() is a single instant: one taken
  // before that child exists misses it, and the child then outlives the kill
  // still holding the index lock. So take snapshots again until a whole pass
  // over the parents finds no new git descendant. The first pass always runs;
  // a child that shows up right after it is caught by the next pass.
  constexpr int kMaxPasses = 4;
  for (int pass = 0; pass < kMaxPasses; ++pass) {
    std::vector<Git> gits;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
      DLOG(0) << "CreateToolhelp32Snapshot failed: " << GetLastError();
      break;
    }
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more;
         more = Process32NextW(snapshot, &entry)) {
      if (_wcsicmp(entry.szExeFile, L"git.exe") == 0)
        gits.push_back({entry.th32ProcessID, entry.th32ParentProcessID});
    }
    CloseHandle(snapshot);

    bool found_new = false;
    for (size_t i = 0; i < parents.size(); ++i) {
      auto [parent_pid, parent_creation] = parents[i];
      std::erase_if(gits, [&](const Git& git) {
        if (git.parent_pid != parent_pid)
          return false;
        if (opened.count(git.pid))
          return false;  // opened in an earlier pass
        HANDLE process = OpenProcess(kKillAccess, FALSE, git.pid);
        if (!process)
          return false;  // a later pass may still catch it
        // Pids are reused. Not a process that got the pid of one in the
        // snapshot that exited since: then its parent is another process. Nor
        // a process started before the parent, whose own parent had the same
        // pid and exited.
        ULONGLONG creation = CreationTime(process);
        if (ParentPid(process) != parent_pid || creation == 0 ||
            creation < parent_creation) {
          CloseHandle(process);
          return true;  // not a child of this parent; drop it
        }
        opened.insert(git.pid);
        parents.emplace_back(git.pid, creation);
        if (!HasExited(process) && IsGit(process)) {
          found.push_back(process);
          found_new = true;
        } else {
          not_killed.push_back(process);
          found_new = true;  // its children are still worth looking for
        }
        return true;
      });
    }
    // A pass that finds nothing new means the tree is as complete as the last
    // snapshot shows, and more passes would only re-check what is already
    // open. But never stop after the first pass: the child is created right
    // after the root, so a first pass that finds nothing may simply be too
    // early. The second pass gives it time to show up.
    if (!found_new && pass >= 1)
      break;
  }
  CloseAll(not_killed);
  return found;
}

// The machine the code of |process| is for, or IMAGE_FILE_MACHINE_UNKNOWN
// when it can't be told.
USHORT ProcessMachine(HANDLE process) {
  // Windows 11 tells it also for x64 code emulated on ARM64.
  PROCESS_MACHINE_INFORMATION info = {};
  if (GetProcessInformation(process, ProcessMachineTypeInfo, &info,
                            sizeof(info))) {
    return info.ProcessMachine;
  }
  // Before it, the only emulation was WOW64.
  USHORT process_machine = IMAGE_FILE_MACHINE_UNKNOWN;
  USHORT native_machine = IMAGE_FILE_MACHINE_UNKNOWN;
  if (!IsWow64Process2(process, &process_machine, &native_machine))
    return IMAGE_FILE_MACHINE_UNKNOWN;
  return process_machine != IMAGE_FILE_MACHINE_UNKNOWN ? process_machine
                                                       : native_machine;
}

// Makes |process| call ExitProcess(), as Git for Windows ends processes
// gently (see compat/win32/exit-process.h in its source). Unlike with
// TerminateProcess(), the process runs its cleanup at exit, where git
// removes its lock files. kernel32.dll is loaded at the same address in all
// processes for the same machine, and so is ExitProcess().
bool ExitGently(HANDLE process) {
  static const auto exit_process = reinterpret_cast<LPTHREAD_START_ROUTINE>(
      GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "ExitProcess"));
  static const USHORT own_machine = ProcessMachine(GetCurrentProcess());
  if (!exit_process || own_machine == IMAGE_FILE_MACHINE_UNKNOWN ||
      ProcessMachine(process) != own_machine) {
    return false;
  }
  HANDLE thread = CreateRemoteThread(
      process, nullptr, 0, exit_process,
      reinterpret_cast<void*>(static_cast<uintptr_t>(kKilledExitCode)), 0,
      nullptr);
  if (!thread) {
    DLOG(0) << "CreateRemoteThread failed: " << GetLastError();
    return false;
  }
  CloseHandle(thread);
  return true;
}

}  // namespace

Exec::~Exec() {
  if (process_handle_ != INVALID_HANDLE_VALUE)
    CloseHandle(process_handle_);
  if (thread_handle_ != INVALID_HANDLE_VALUE)
    CloseHandle(thread_handle_);
  CloseAll(kill_targets_);
}

Exec::Exec(Exec&& other) noexcept
    : status_(other.status_),
      result_(other.result_),
      pid_(other.pid_),
      process_handle_(other.process_handle_),
      thread_handle_(other.thread_handle_),
      killed_(other.killed_),
      kill_targets_(std::move(other.kill_targets_)),
      gentle_kill_time_(other.gentle_kill_time_),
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
  other.kill_targets_.clear();
  other.gentle_kill_time_ = 0;
}

Exec& Exec::operator=(Exec&& other) noexcept {
  if (this != &other) {
    if (process_handle_ != INVALID_HANDLE_VALUE)
      CloseHandle(process_handle_);
    if (thread_handle_ != INVALID_HANDLE_VALUE)
      CloseHandle(thread_handle_);
    CloseAll(kill_targets_);
    status_ = other.status_;
    result_ = other.result_;
    pid_ = other.pid_;
    process_handle_ = other.process_handle_;
    thread_handle_ = other.thread_handle_;
    killed_ = other.killed_;
    kill_targets_ = std::move(other.kill_targets_);
    gentle_kill_time_ = other.gentle_kill_time_;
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
    other.kill_targets_.clear();
    other.gentle_kill_time_ = 0;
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
  if (with_stdin && !in_pipe_.Create(kStdinBufferSize))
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

  // The child inherits only its own ends of the pipes. Without a list, it
  // would inherit every inheritable handle of gel, including the child-side
  // ends of processes other threads are starting at the same time. One
  // holding the write end of another child's stdin keeps that child from
  // ever reading to the end: "git add --pathspec-from-file=-" would wait as
  // long as a long-lived "git cat-file --batch" lives. Each process started
  // here passes its own list, so none of them can take another's handles,
  // and processes still start in parallel. The list must stay valid until
  // CreateProcess() returns.
  HANDLE inherited[3];
  DWORD inherited_count = 0;
  if (with_stdin)
    inherited[inherited_count++] = in_pipe_[Pipe::kRead];
  inherited[inherited_count++] = out_pipe_[Pipe::kWrite];
  inherited[inherited_count++] = err_pipe_[Pipe::kWrite];
  SIZE_T attr_size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
  std::vector<char> attr_buffer(attr_size);
  auto* attrs =
      reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buffer.data());
  if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size))
    return fail("InitializeProcThreadAttributeList");
  if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                 inherited, inherited_count * sizeof(HANDLE),
                                 nullptr, nullptr)) {
    DWORD error = GetLastError();
    DeleteProcThreadAttributeList(attrs);
    SetLastError(error);
    return fail("UpdateProcThreadAttribute");
  }

  STARTUPINFOEXA si = {};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput =
      with_stdin ? in_pipe_[Pipe::kRead] : INVALID_HANDLE_VALUE;
  si.StartupInfo.hStdOutput = out_pipe_[Pipe::kWrite];
  si.StartupInfo.hStdError = err_pipe_[Pipe::kWrite];
  si.lpAttributeList = attrs;

  std::wstring env_block;
  DWORD flags = CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT;
  if (!env.empty()) {
    env_block = BuildEnvironmentBlock(env);
    flags |= CREATE_UNICODE_ENVIRONMENT;
  }

  PROCESS_INFORMATION pi = {};
  BOOL created =
      CreateProcessA(nullptr, cmd_line.data(), nullptr, nullptr, TRUE, flags,
                     env.empty() ? nullptr : env_block.data(),
                     working_dir.empty() ? nullptr : working_dir.c_str(),
                     &si.StartupInfo, &pi);
  DWORD create_error = GetLastError();
  DeleteProcThreadAttributeList(attrs);
  if (!created) {
    SetLastError(create_error);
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

  // Not all callers terminate a killed process that doesn't exit.
  if (status_ == Status::RUNNING && gentle_kill_time_ != 0 &&
      GetTickCount64() - gentle_kill_time_ > kGentleKillTimeoutMs) {
    DLOG(0) << "Exit timed out - pid: " << pid_;
    Kill(true);
  }

  if (status_ == Status::RUNNING) {
    DWORD ret = WaitForSingleObject(process_handle_, 0);
    if (ret == WAIT_OBJECT_0) {
      if (killed_) {
        // Not before the git processes it ran have exited too, having
        // removed their lock files. Callers wait for the killed process to
        // end before running the next git command.
        std::erase_if(kill_targets_, [](HANDLE target) {
          if (!HasExited(target))
            return false;
          CloseHandle(target);
          return true;
        });
        if (kill_targets_.empty())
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

bool Exec::Kill(bool terminate) {
  DCHECK(status_ != Status::UNINITIALIZED);

  // Not without a process, e.g. after Start() failed: INVALID_HANDLE_VALUE
  // is also the pseudo handle of the current process, i.e. Gel.
  if (process_handle_ == INVALID_HANDLE_VALUE)
    return false;

  if (terminate) {
    for (HANDLE target : kill_targets_) {
      if (!HasExited(target) && !TerminateProcess(target, kKilledExitCode))
        DLOG(0) << "TerminateProcess failed: " << GetLastError();
    }
    if (!HasExited(process_handle_) &&
        !TerminateProcess(process_handle_, kKilledExitCode)) {
      DLOG(0) << "TerminateProcess failed: " << GetLastError();
      status_ = Status::SYSTEM_ERROR;
      return false;
    }
    killed_ = true;
    gentle_kill_time_ = 0;
    return true;
  }

  if (killed_)
    return true;
  // Looked for while the process still runs, as the launcher exits at once.
  kill_targets_ = OpenGitDescendants(process_handle_, static_cast<DWORD>(pid_));
  // The parents first: git ends the processes it started as it exits.
  if (!HasExited(process_handle_) && !ExitGently(process_handle_) &&
      !TerminateProcess(process_handle_, kKilledExitCode)) {
    DLOG(0) << "TerminateProcess failed: " << GetLastError();
    CloseAll(kill_targets_);
    status_ = Status::SYSTEM_ERROR;
    return false;
  }
  for (HANDLE target : kill_targets_) {
    if (!HasExited(target) && !ExitGently(target) &&
        !TerminateProcess(target, kKilledExitCode)) {
      DLOG(0) << "TerminateProcess failed: " << GetLastError();
    }
  }
  killed_ = true;
  gentle_kill_time_ = GetTickCount64();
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
  CloseAll(kill_targets_);
  gentle_kill_time_ = 0;
  status_ = Status::UNINITIALIZED;
  pid_ = 0;
  killed_ = false;
}

int64_t Exec::Write(std::span<const char> data) {
  // The pipe is in PIPE_NOWAIT mode (see Start()). A write bigger than the
  // free space in the pipe's buffer then writes nothing at all rather than
  // what fits, so try smaller pieces until one fits or the pipe is full.
  // Writes up to the buffer size go through whole once there is room.
  DWORD size = static_cast<DWORD>(
      (std::min)(data.size(), static_cast<size_t>(kStdinBufferSize)));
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
