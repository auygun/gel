// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_LOWER_PANEL_DIFF_STAGING_H
#define GEL_UI_LOWER_PANEL_DIFF_STAGING_H

#include <string>

class GitDiff;

// Builds the "git apply --cached" patch the diff context menu's "Stage hunk
// for commit" item runs, the way git-gui does: from the diff as it is shown,
// the whole hunk under |click_line|. An empty patch means there is nothing
// to stage there, which leaves the item out of the menu.
std::string BuildStageHunkPatch(const GitDiff& git_diff, int click_line);

// The same for the lines |first|..|last|, the selection or the clicked line
// alone, each hunk's header recounting only the lines kept. A "-" line left
// out of the range becomes deferred context, so that a "-" line and the "+"
// line replacing it can be staged as one change, as in git-gui. An empty
// patch means the range holds nothing to stage.
std::string BuildStageLinesPatch(const GitDiff& git_diff, int first, int last);

// Builds the "git apply --cached --reverse" patch the diff context menu's
// "Unstage hunk from commit" item runs on the shown staged diff, the way
// git-gui does: the whole hunk under |click_line|, as BuildStageHunkPatch
// builds it, which the caller reverses into the index. Only plain
// modifications are unstaged piece by piece; an added, deleted, renamed or
// copied file is unstaged as a whole through the file list, so an empty patch
// there leaves the item out.
std::string BuildUnstageHunkPatch(const GitDiff& git_diff, int click_line);

// The same for the lines |first|..|last|, the selection or the clicked line
// alone, the mirror of BuildStageLinesPatch: a "+" line left out of the range
// becomes context in place and a "-" line left out is dropped, as in git-gui.
// An empty patch means the range holds nothing to unstage.
std::string BuildUnstageLinesPatch(const GitDiff& git_diff,
                                   int first,
                                   int last);

#endif  // GEL_UI_LOWER_PANEL_DIFF_STAGING_H
