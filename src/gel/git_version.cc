// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/git_version.h"

#include <charconv>
#include <string_view>

#include "base/exec.h"
#include "third_party/kaliber/base/task_runner.h"
#include "third_party/kaliber/base/thread_pool.h"

namespace {

std::string& Version() {
  static std::string version;
  return version;
}

}  // namespace

void DetectGitVersion() {
  base::ThreadPool::Get().PostTaskAndReplyWithResult<std::string>(
      HERE,
      []() -> std::string {
        Exec exec;
        if (!exec.Start({"git", "--version"}))
          return {};
        while (exec.Poll())
          ;
        std::string& line = exec.GetOut();
        if (auto nl = line.find('\n'); nl != std::string::npos)
          line.resize(nl);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
          line.pop_back();
        constexpr std::string_view prefix = "git version ";
        if (line.starts_with(prefix))
          line = line.substr(prefix.size());
        return std::move(line);
      },
      [](std::string version) { Version() = std::move(version); });
}

const std::string& GitVersion() {
  return Version();
}

bool GitVersionAtLeast(int major, int minor) {
  const std::string& v = Version();
  const char* end = v.data() + v.size();
  int got_major = 0;
  int got_minor = 0;
  auto r = std::from_chars(v.data(), end, got_major);
  if (r.ec != std::errc() || r.ptr == end || *r.ptr != '.')
    return false;
  r = std::from_chars(r.ptr + 1, end, got_minor);
  if (r.ec != std::errc())
    return false;
  return got_major > major || (got_major == major && got_minor >= minor);
}
