// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_GIT_VERSION_H
#define GEL_GIT_VERSION_H

#include <string>

// The version of the git found in PATH, which every git command gel runs
// uses. Detected once, in the background. All three are for the main thread.

// Starts the detection on the thread pool. Call once at startup.
void DetectGitVersion();

// The version as "git --version" prints it, e.g. "2.43.0" or
// "2.45.1.windows.1". Empty while it is being detected, and if git couldn't
// be run.
const std::string& GitVersion();

// Whether the version is known and at least |major|.|minor|. False while it
// is being detected: callers fall back to what every version supports.
bool GitVersionAtLeast(int major, int minor);

#endif  // GEL_GIT_VERSION_H
