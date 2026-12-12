// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_GIT_REPO_H
#define GEL_GIT_REPO_H

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

class GitRepo {
 public:
  void Init(std::function<void(bool)> callback = nullptr);

  const std::filesystem::path& toplevel() const { return toplevel_; }
  const std::filesystem::path& git_dir() const { return git_dir_; }
  // The top levels of the repositories the repository is a submodule of,
  // innermost first. Empty when it isn't a submodule.
  const std::vector<std::filesystem::path>& superprojects() const {
    return superprojects_;
  }

 private:
  std::filesystem::path toplevel_;
  std::filesystem::path git_dir_;
  std::vector<std::filesystem::path> superprojects_;
  int pending_ = 0;
};

// |path|, relative to the repository, in the working tree at |toplevel|.
// Converted from UTF-8, which a std::string path is not taken as on Windows.
std::filesystem::path WorkTreePath(const std::filesystem::path& toplevel,
                                   const std::string& path);

// |pathspecs|, relative to the current directory, made relative to |toplevel|
// for a git command run with -C <toplevel>. Unchanged if |toplevel| is empty.
std::vector<std::string> TopLevelPathspecs(
    const std::filesystem::path& toplevel,
    const std::vector<std::string>& pathspecs);

#endif  // GEL_GIT_REPO_H
