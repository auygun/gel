// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/git_repo.h"

#include <string>
#include <string_view>

#include "base/exec.h"
#include "third_party/kaliber/base/thread_pool.h"

namespace {

std::filesystem::path RunRevParse(const char* arg,
                                  const std::filesystem::path& dir = {}) {
  Exec proc;
  if (!proc.Start({"git", "rev-parse", arg}, false, dir.string()))
    return {};
  while (proc.Poll()) {
  }
  if (proc.GetStatus() != Exec::Status::EXITED || proc.GetResult() != 0)
    return {};
  auto& out = proc.GetOut();
  while (!out.empty() && out.back() == '\n')
    out.pop_back();
  return out;
}

std::vector<std::filesystem::path> FindSuperprojects() {
  // Bounded, in case a broken setup makes a repository its own superproject.
  constexpr int kMaxDepth = 16;
  std::vector<std::filesystem::path> result;
  std::filesystem::path dir;
  for (int i = 0; i < kMaxDepth; ++i) {
    dir = RunRevParse("--show-superproject-working-tree", dir);
    if (dir.empty())
      break;
    result.push_back(dir);
  }
  return result;
}

}  // namespace

void GitRepo::Init(std::function<void(bool)> callback) {
  toplevel_.clear();
  git_dir_.clear();
  superprojects_.clear();
  pending_ = 3;
  auto& pool = base::ThreadPool::Get();
  pool.PostTaskAndReplyWithResult<std::filesystem::path>(
      HERE, []() { return RunRevParse("--show-toplevel"); },
      [this, cb = callback](std::filesystem::path result) {
        toplevel_ = std::move(result);
        --pending_;
        if (pending_ == 0 && cb)
          cb(!toplevel_.empty());
      });
  pool.PostTaskAndReplyWithResult<std::filesystem::path>(
      HERE, []() { return RunRevParse("--git-dir"); },
      [this, cb = callback](std::filesystem::path result) {
        git_dir_ = std::move(result);
        --pending_;
        if (pending_ == 0 && cb)
          cb(!toplevel_.empty());
      });
  pool.PostTaskAndReplyWithResult<std::vector<std::filesystem::path>>(
      HERE, []() { return FindSuperprojects(); },
      [this, cb = callback](std::vector<std::filesystem::path> result) {
        superprojects_ = std::move(result);
        --pending_;
        if (pending_ == 0 && cb)
          cb(!toplevel_.empty());
      });
}

std::filesystem::path WorkTreePath(const std::filesystem::path& toplevel,
                                   const std::string& path) {
  return toplevel /
         std::filesystem::path(std::u8string_view(
             reinterpret_cast<const char8_t*>(path.data()), path.size()));
}

std::vector<std::string> TopLevelPathspecs(
    const std::filesystem::path& toplevel,
    const std::vector<std::string>& pathspecs) {
  if (toplevel.empty())
    return pathspecs;
  auto prefix =
      std::filesystem::relative(std::filesystem::current_path(), toplevel);
  std::vector<std::string> result;
  result.reserve(pathspecs.size());
  for (auto& p : pathspecs)
    result.push_back((prefix / p).string());
  return result;
}
