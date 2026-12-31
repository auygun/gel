# Gel Help

Gel is a graphical Git repository browser. It shows the commit history with a
branch graph, the diff, files and sizes of each commit, and runs git commands
such as cherry-pick, revert, rebase, merge, pull and push.

Search this help with **Ctrl+F** (**Enter** / **Shift+Enter** for the next /
previous match). **Tab** / **Shift+Tab** jump between section headings.

## Contents

- [Usage](#usage)
- [Window Layout](#window-layout)
- [Common Tasks](#common-tasks)
- [Keyboard Shortcuts](#keyboard-shortcuts)
- [Toolbar](#toolbar)
  - [Repository Menu](#repository-menu)
- [Commit Search](#commit-search)
- [Commit History](#commit-history)
  - [Commit Menu](#commit-menu)
  - [Unstaged and Staged Changes](#unstaged-and-staged-changes)
  - [Branch and Tag Labels](#branch-and-tag-labels)
- [Console](#console)
- [Diff View](#diff-view)
  - [File List](#file-list)
  - [Diff](#diff)
  - [Diff Overlay](#diff-overlay)
- [Commit Window](#commit-window)
- [File Tree View](#file-tree-view)
- [Size View](#size-view)
- [Directory Browser](#directory-browser)
- [Settings](#settings)

## Usage

```
gel [git-log-options...]
```

Any arguments passed to Gel are forwarded to the underlying `git log` command,
so the history can be limited to a branch, a path, an author, a date range,
etc.

```
gel                          # History of HEAD
gel main                     # History of main
gel --all                    # All branches, tags and the stash
gel --author=alice           # Commits by alice
gel --since="2024-01-01"     # Commits since a date
gel -- src/                  # Commits touching src/ (path filter)
gel feature..main            # Commits in main but not in feature
gel -n 100                   # The last 100 commits
gel --topo-order             # Sort by topology (no interleaving of branches)
gel --date=short             # Use short date format in log and diff
```

A path filter (`-- <paths>`) also limits the diff and the local changes to
those paths. **Ctrl+L**, or the toolbar's clear path filter button, drops it
and shows the whole history.

Given a revision (e.g. `gel main`, `gel feature..main`), Gel shows that
history instead of HEAD's, so the
[Unstaged and Staged Changes](#unstaged-and-staged-changes) rows are hidden,
along with staging, committing and reverting local changes. Options such as
`--all` keep them.

Started outside a Git repository, Gel opens the
[Directory Browser](#directory-browser) to pick one.

## Window Layout

- [Toolbar](#toolbar) -- At the top.
- [Commit history](#commit-history) (upper panel) -- The commits, with the
  graph, labels and columns such as author and date.
- **Lower panel** -- Shows the selected commit in one of three views,
  switched with the toolbar's view buttons or **F6**:
  - [Diff View](#diff-view) -- Changed files and their diff.
  - [File Tree View](#file-tree-view) -- All files and their content.
  - [Size View](#size-view) -- Changed files and their sizes as a chart.

Drag the dividers to resize the panels. Each lower view has a side pane (file
list or tree) and a main pane; the side pane keeps its width across views and
can be moved to the right in Settings. Dialogs (help, settings, console,
commit, image diff) can be moved and resized.

On Wayland desktops that leave decorations to applications (GNOME), Gel draws
its own title bar: drag it to move the window, double-click to maximize, and
right-click for the window menu.

## Common Tasks

- **Commit your changes** -- Open the [commit window](#commit-window) with
  **Ctrl+B**, select the files under **Unstaged changes** and press **Ctrl+T**
  to stage them (the section's menu stages all). Then write the message and
  press **Commit**. Check **Amend** to fix the last commit instead.
- **Undo local changes** -- In the [commit window](#commit-window), select
  files under **Unstaged changes** and press **Ctrl+J**, or use the section's
  menu for **Revert all**. Untracked files are deleted too.
- **Resolve a conflict** -- When a cherry-pick, revert, rebase, merge or pull
  stops on conflicts, the status dot turns yellow and the console opens. Fix
  the files (or use **Run git-gui**), stage them in the
  [commit window](#commit-window), and press **Continue**, or **Abort** to go
  back. See [Console](#console).
- **Stage part of a change** -- In the [commit window](#commit-window), select
  a file under **Unstaged changes** and right-click a hunk in the diff
  preview to choose **Stage hunk for commit**, or select lines and choose
  **Stage line for commit** / **Stage lines for commit**, to stage just those
  changes into the next commit. The preview of a file under **Staged changes**
  offers the mirror **Unstage hunk from commit** / **Unstage line for commit**
  / **Unstage lines from commit** to take changes back out of the index.
- **Find who changed a line** -- Right-click it in the diff or file view and
  choose **Show origin of this line**. See [Diff](#diff).
- **Find when code was added or removed** -- Search in **Adding/removing
  string** mode. See [Commit Search](#commit-search).
- **Follow a file through history** -- Right-click it in the file list and
  choose **Search commits touching path**, then press **Enter** for each
  commit. Or select it in the [File Tree View](#file-tree-view) and move
  through the history.
- **Move a branch or tag** -- Drag its label onto another commit. See
  [Branch and Tag Labels](#branch-and-tag-labels).
- **Get the latest commits** -- **Pull** or **Fetch** in the
  [Repository Menu](#repository-menu).
- **Look at another branch** -- Right-click its label and choose **Open in new
  window**, or start Gel with it (`gel <branch>`).

## Keyboard Shortcuts

General:

- **F1** -- Help
- **F5** -- Refresh history and diff
- **F6** -- Next lower panel view (diff, file tree, size)
- **F7** -- Toggle the console
- **Ctrl+,** -- Settings
- **Ctrl+L** -- Clear the path filter
- **Ctrl+Plus / Ctrl+Minus / Ctrl+0** -- Font scale up / down / reset
- **Tab / Shift+Tab** -- Cycle the toolbar input fields
- **Ctrl+Q** -- Quit

Searching:

- **/** -- Focus the commit search
- **Ctrl+M / Ctrl+Shift+M** -- Next / previous commit search mode
- **Ctrl+F** -- Search the diff, file content, console or help
- **Enter / F3**, **Shift+Enter / Shift+F3** -- Next / previous match
- **Ctrl+F3 / Ctrl+Shift+F3** -- Search for the selected text
- **Ctrl+P** -- Go to a file (file tree view)

Text and files:

- **Ctrl+A / Ctrl+C** -- Select all / copy
- **Alt+Mouse Wheel** -- Scroll five times faster

Commit window:

- **Ctrl+T / Ctrl+U** -- Stage / unstage the selected files
- **Ctrl+J** -- Revert the selected files

On Linux, selected text goes to the primary selection, to paste with a
middle-click.

## Toolbar

From left to right. Hover any button for its name and shortcut.

- **Commit hash** -- The selected commit's hash. Type part of a hash and press
  **Enter** to jump to that commit.
- **Row counter** -- The selected row and the number of rows.
- **Refresh** (F5) -- Reload the history, labels, local changes and diff.
- **Clear path filter** (Ctrl+L) -- Drop the path filter given on the command
  line and show the whole history (see [Usage](#usage)).
- **View buttons** (F6) -- Show the [diff](#diff-view),
  [file tree](#file-tree-view) or [size](#size-view) view in the lower panel.
- **Settings** (Ctrl+,) -- Open the [settings](#settings).
- **Help** (F1) -- Open this help.
- **Commit search** -- Mode button, search field, toggles and match counter.
  See [Commit Search](#commit-search).
- **Busy spinner** -- Turns while git commands run in the background (loading
  the history, a diff, a blame, a search, an operation...) or a working tree
  file is read. Hover it to see which.
- **Status dot** -- Yellow while a cherry-pick, revert, rebase or merge is in
  progress, gray otherwise. Click it to open the [console](#console).
- **Branch name** -- The current branch, or the commit of a detached HEAD.
  Right-click for a menu of all local branches, each with the
  [branch menu](#branch-and-tag-labels).
- **Repository menu** -- The hamburger button at the right end, with commands
  for the whole repository. See [Repository Menu](#repository-menu).

A spinner at the mouse cursor means Gel is busy with something you are
waiting on, such as jumping to a search match or starting an external tool.

### Repository Menu

Commands for the whole repository. Hover a disabled one to see why (e.g. no
upstream, no remotes, or a command still running). Commands marked with
"..." ask for confirmation first.

- **Commit...** -- Opens the [commit window](#commit-window): stage, unstage
  and commit changes, git-gui style.
- **Pull** -- `git pull`, `git pull --rebase` or `git pull --ff-only`. If it
  stops on conflicts, finish or abort it in the console.
- **Push** -- `git push`, or `git push --force-with-lease` after
  confirmation. A branch without an upstream lists the remotes instead: it is
  pushed to a branch of the same name there, which it then tracks.
- **Fetch** -- From the default remote, all remotes, or one of them. Two
  options, remembered across sessions:
  - **Prune** -- Delete remote-tracking branches whose branch is gone from
    the remote (`--prune`).
  - **Skip submodules** -- Don't fetch submodules along with the repository
    (`--no-recurse-submodules`).
- **Stash**:
  - **Stash changes** -- Stash all local changes, untracked files included.
  - **Apply** / **Pop** -- Apply the latest stash, and keep it (Apply) or
    delete it (Pop).
  - **Drop...** / **Clear...** -- Delete the latest stash / all stashes.
- **Submodules** -- **Update all** checks out every submodule at the commit
  the repository records (`git submodule update --init --recursive`). Click a
  submodule to open it in a new window.
- **Garbage collect** -- **Collect** runs `git gc`. **Prune now...** also
  deletes unreachable objects right away (`git gc --prune=now`), so dropped
  stashes and lost commits can no longer be recovered.
- **Purge...** -- Discard all local changes and delete all untracked and
  ignored files, in submodules too (`git reset --hard`, `git clean -dffx`).

## Commit Search

Type in the search field (or press **/**) to find commits. Matching rows are
shown in bold.

- **Enter** / **Shift+Enter**, **Shift+Down** / **Shift+Up** or the arrow
  buttons -- Next / previous match.
- **Up** / **Down** in the field -- Earlier search terms (the last 50 are
  kept).
- The counter shows which match is selected and how many there are, e.g. "3
  of 20", with "+" while the search is still running. **x** clears the
  search.

The mode button in front of the field picks what the term is matched against.
Click it for a menu, or press **Ctrl+M** / **Ctrl+Shift+M**:

- **Containing** -- Author, committer, message, tag and branch names.
- **Touching paths** -- Commits changing any of the given paths. Separate
  paths with spaces; globs such as `*.cc` work. Paths are relative to the
  directory Gel was started in.
- **Adding/removing string** -- Commits that change how many times the string
  occurs (`git log -S`): typically the commits that added and removed it.
- **Changing lines matching** -- Commits that add or remove a line containing
  the string (`git log -G`), including ones that only edit or move such a
  line.

Toggles after the field:

- **Case** -- Case-sensitive matching, in every mode.
- **Whole word** -- Match whole words only (Containing mode). Letters, digits
  and `_` are part of a word, so `fix` matches `fix-typo` but not `fixup`.
- **Regex** -- Treat the term as a regular expression (last two modes).

The history is searched starting with the rows on screen. Containing is
instant; the other modes ask git about each commit in the background, so rows
not checked yet show "pending". Merge commits are skipped in those modes, as
in `git log`.

## Commit History

Click a row to show the commit in the lower panel. The columns can be resized
by dragging their borders and chosen in [Settings](#settings).

The graph shows branches as colored lanes, up to 2 side by side (up to 5 in
Settings). A branch that doesn't fit, or waits long for its next commit, is
cut with an arrow and resumes with an arrow above that commit.

- **Up / Down**, **Page Up / Page Down**, **Home / End** -- Move the selection
- **Ctrl** + the above -- Scroll without moving the selection
- **Left / Right** -- Back / forward through previously selected commits,
  with the diff scrolled back to where it was

### Commit Menu

Right-click a commit:

- **Revert** -- Create a commit that undoes it (`git revert`).
- **Cherry-pick** -- Apply it onto the current branch, as a commit or
  without committing (`--no-commit`).
- **Interactive rebase** -- Rebase the commits after it interactively
  (`git rebase -i`), with or without `--autosquash`. Git opens its editor for
  the list of commits (see [Console](#console) for which editor works).
- **Reset** -- Move the current branch to it: **Soft** keeps the index and
  working tree, **Mixed** keeps the working tree, **Hard** discards both.
- **Copy commit subject**.
- **Create tag** / **Create branch** -- Type a name and press **Enter**. If
  the name exists, Gel shows git's error and offers to force it. An annotated
  tag moved this way, or by dragging its label, keeps its message.

A cherry-pick, revert or rebase that stops on conflicts continues in the
[console](#console).

### Unstaged and Staged Changes

When the working tree has changes to tracked files, the corresponding rows
appear at the top of the history (unless a revision is given, see
[Usage](#usage)):

- **Unstaged changes** -- Changes not yet staged, untracked files excluded.
- **Staged changes** -- Changes staged for the next commit.

Selecting a row shows its files in the file list and its diff below. The
unstaged diff is what `git diff` returns, so it covers the tracked changes
only. Staging, unstaging, reverting and committing them all happen in the
[commit window](#commit-window), which **Ctrl+B** opens; it lists untracked
files from the local changes.

### Branch and Tag Labels

Branches and tags are shown as colored labels before the commit message, tags
first. The current branch is bold. Several tags that don't fit collapse into
an "N tags" label; right-click it to reach each tag. Annotated tags have a dot
in the arrow; hover one to see its tagger, date and message. Hovering "N tags"
lists its tags, with the annotated ones' messages. The latest stash gets a
**stash** label when it is in the history (e.g. `gel --all`).

Drag a tag or local branch label onto another commit to move it there. The
checked-out branch is moved with `git reset --keep`, which keeps local changes
and refuses if they would be overwritten. Drag it back to undo. Hold the label
near the top or bottom edge to scroll while dragging.

Right-click a tag:

- **Checkout (detached)** -- Check out the tag's commit, without a branch.
- **Reset** -- Move the current branch to it (soft, mixed or hard).
- **Push** -- Push the tag to a remote. If it fails, e.g. as the remote has
  the tag on another commit, Gel shows git's error and offers to force it.
- **Copy tag name**.
- **Open in new window** -- A new Gel showing the tag's history.
- **Create tag** -- Another tag at the same commit.
- **Delete tag**.

Right-click a branch:

- **Checkout** -- Switch to it.
- **Rebase** -- Rebase the current branch onto it.
- **Merge** -- Merge it into the current branch: normal, `--no-ff` or
  `--ff-only`.
- **Reset** -- Move the current branch to it (soft, mixed or hard).
- A submenu named after its upstream branch (e.g. `origin/main`), with the
  same commands for that branch.
- **Copy branch name**.
- **Open in new window** -- A new Gel showing the branch's history.
- **Rename** -- Type the new name and press **Enter**.
- **Create branch** -- A new branch at the same commit.
- **Delete branch**.

Deleting a tag or branch doesn't ask for confirmation, and a branch is deleted
even if it isn't merged (`git branch -D`). If renaming or creating fails, Gel
shows git's error and offers to force it.

## Console

The console shows the output of the git commands Gel runs, as they run. It
stays open beside the rest of the window, which can still be used.

It opens with **F7** or the status dot, and on its own when a command fails or
git needs an answer. It also stays open across restarts. **Ctrl+F** searches
it, and **Ctrl+Click** opens a URL, such as a pull request link from a hook.

When a cherry-pick, revert, rebase or merge stops, e.g. on conflicts, its
name is in the console's title and these buttons appear:

- **Continue** -- Go on after resolving the conflicts.
- **Skip** -- Skip the current commit (not for merge).
- **Abort** -- Cancel and go back to where it started.
- **Quit** -- Stop, but keep the changes made so far (`--quit`).
- **Run git-gui** -- Resolve the conflicts in `git gui citool`.

Resolved files have to be staged before **Continue**. Continue and interactive
rebase open git's editor (`core.editor`) for the commit message or the list of
commits. Gel runs git without a terminal, so it has to be an editor with a
window of its own, e.g. `git config --global core.editor "code --wait"`; vim
or nano can't run there.

When git or ssh asks for a passphrase, a password or whether to trust a host
key, the question appears in the console. Type the answer below the output
(passwords are hidden) or use the **Yes** / **No** buttons. It is only asked
when nothing else, such as ssh-agent or a credential helper, answers it.

**Kill** stops the running command after confirmation, and drops the commands
queued after it. **Clear** empties the output.

## Diff View

Shows the changes of the selected commit: the file list in the side pane, and
the commit header, message and diff in the main pane.

In the header, **Ctrl+Click** a parent hash, a commit hash in the message, or a
URL to follow it. Right-click a URL to open or copy it.

### File List

Each file has a status letter: **M** modified, **A** added, **D** deleted,
**R** renamed, **C** copied, **S** submodule. The **Commit** entry at the top
is the commit message. Click a file to scroll the diff to it; scrolling the
diff selects the file you are in.

The list is flat or a directory tree (**File view** in the overlay). In the
tree, a directory with a single subdirectory shares its row (e.g.
`src/gel/ui`), and the directories of the files at the top stay pinned while
scrolling.

For unstaged and staged changes, select several files with **Ctrl+Click**,
**Shift+Click** or by dragging; **Escape** clears the selection.

Right-click a file:

- **External diff** -- Open it in your diff tool (`git difftool`, set in
  Settings).
- **Visual diff** -- Old and new image side by side, in a window of its own.
  For a merge commit, this and External diff ask which parent to compare
  against.
- **Search commits touching path** -- Find all commits that changed it, with
  the [commit search](#commit-search).
- **Copy path**.
- **Open in new window** -- For a submodule: open its repository in a new Gel.

### Diff

Additions are green and deletions red, with line numbers and syntax
highlighting (see [Settings](#settings)). Conflict markers in local changes
are highlighted. Renames, copies, submodule changes and textconv are shown as
git shows them.

A merge commit is shown as a combined diff, with a line number column per
parent, or against its first parent (see [Diff Overlay](#diff-overlay)).

Select text by dragging, double-click for a word, and **Shift+Click** to
extend. **Ctrl+F** opens the search bar, with case and whole-word toggles and
its own search history.

Right-click a line:

- **Show origin of this line** -- Find the commit that last changed the line
  (`git blame`) and select it, with the line highlighted.
- **Run git gui blame on this line** -- Open `git gui blame` at the line.

Both work only on lines that exist in a commit, not on lines added by local
changes.


### Diff Overlay

The buttons at the top right of the diff:

- **File view** -- Flat list or directory tree, with **Expand all** /
  **Collapse all** for the tree.
- **Refresh** -- Reload only the diff.
- **Merge diff mode** (merge commits only) -- **Combined** shows only where
  the merge differs from every parent, i.e. how conflicts were resolved, so a
  merge without conflicts shows no files. **First parent** shows everything
  the merge brought in.
- **Clear filter** -- Clear the diff's path filter, but not the history's.
- **Context lines** -- Lines of context around each change. The diff reloads,
  but stays on the same code.

## Commit Window

A floating window for staging, unstaging and committing, git-gui style. Open
it with **Ctrl+B** or **Commit...** in the [Repository
Menu](#repository-menu); it comes back where it was left when Gel starts
again.

On the left, the **Unstaged changes** and **Staged changes** file lists,
one above the other, with the sections' split draggable. Each list has the
same status letters and tree or flat view as the diff view's file list, and
selects several files with **Ctrl+Click** or **Shift+Click**. Its title bar's
menu holds the section's commands: **Stage all** and **Revert all** for the
unstaged, **Unstage all** for the staged. **Revert all** is left out with a
path filter. Right-click a file for **Stage to Commit** (Ctrl+T), **Revert
Change** (Ctrl+J) or **Unstage from Commit** (Ctrl+U), on the selected files
when several are selected, plus the usual external diff, visual diff, commit
search and path commands.

On the right, the diff preview of the file selected in either list. Its
overlay has the file view toggle and **Refresh** for both lists and the
preview, and the preview's lines of context. Right-click a hunk or lines to
stage or unstage them piece by piece:

- Under **Unstaged changes**: **Stage hunk for commit**, and **Stage line for
  commit** / **Stage lines for commit** for the selected lines, or the line
  under the cursor when nothing is selected.
- Under **Staged changes**: the mirror **Unstage hunk from commit** and
  **Unstage line for commit** / **Unstage lines from commit**.

Staged lines land in the index as git-gui stages them: a deletion staged on
its own stays as context, so a replacement's two halves can be staged in
turn, and unstaged, an addition left out of the selection stays staged. Only
modified files are staged or unstaged piece by piece; an added, deleted,
renamed or copied file moves as a whole.

At the bottom, the commit message, with a guide at 80 characters, and
**Amend** and **Allow empty** beside the **Commit** button. **Amend** starts
from the last commit's message and re-commits it; **Allow empty** commits
without any staged changes. The message is prefilled from a merge or squash
left in progress, and kept while the window is open.

## File Tree View

Browses every file of the selected commit, not only the changed ones. For
**Unstaged changes** it shows the working tree, and for **Staged changes** the
index.

- The side pane is a collapsed directory tree; click a file to show it.
  Submodules are magenta; right-click one to open it in a new window.
- The content has line numbers, syntax highlighting and search (**Ctrl+F**).
  Images (PNG, JPEG, GIF, BMP, TGA, PSD) are stretched to fit; the **1:1**
  overlay button shows them at full size.
- Click the path above the content, or press **Ctrl+P**, to go to another
  file: type words of its path, then pick from the list with **Up** / **Down**
  and **Enter**. **Tab** fills in the highlighted path.
- The file stays selected while you move through the history, so you can
  follow it from commit to commit.
- Right-click a line for **Show origin of this line** and **Run git gui blame
  on this line**.

## Size View

Shows how big the files changed by the selected commit are, as a tree in the
side pane and a chart of the selected directory in the main pane. For a merge
commit, these are the files it brought in from its first parent.

- Click a directory in the tree, a part of the chart, or a part of the path
  above it to go there. Right-click the donut chart to go up.
- The overlay picks the chart (**donut**, **bar** or **treemap**), sorts the
  tree by size or name, and expands or collapses it.

## Directory Browser

Opens when Gel is started outside a Git repository, to pick one. Repositories
are marked with an orange diamond.

- Type a path in the bar at the top, or move with the arrow keys; **Enter**
  opens a folder.
- Select a repository and press **Open**, **Enter**, or double-click it.
- **New Folder**, **Delete** (empty folders only) and **Create Repository**
  (`git init` in the selected folder).

## Settings

Style, layout and font changes preview live; **Save** keeps them, **Cancel**
reverts them.

- **Style** -- Color theme: System (follows the OS), Dark, Light, four
  Catppuccin flavors, or Red Light District.
- **Layout** -- Spacing and rounding: Default, Compact, Comfortable, Rounded
  or Flat.
- **Font** and **Font scale** -- Any system font, or the bundled DejaVu Sans
  Mono. Characters the font lacks, such as CJK or emoji, come from other
  system fonts.
- **Display** (Linux) -- Auto, Wayland or X11; takes effect after a restart.
- **Renderer** and **GPU** -- Vulkan or OpenGL (only Vulkan on macOS), and,
  with several GPUs, the one Vulkan uses.
- **Graph lanes** -- How many lanes the commit graph shows side by side.
- **Commit list columns** -- Up to 6 columns: author, committer, their dates,
  and commit hash.
- **Diff tool** -- The tool `git difftool` runs (`--tool=`); empty uses git's
  default.
- **Side pane** -- The lower panel's side pane on the left or right.
- **Diff colors** -- Gel's syntax highlighting, or git's own ANSI colors.
- **File extensions** -- Map an extension to a highlighting language, or to
  None to turn highlighting off for it.
- **Show line numbers** -- In the diff and file views.
- **Desktop icon** (Linux) -- **(Re)Install** adds Gel to the desktop's
  application launcher. On Wayland it is also what gives Gel's windows their
  icon in the taskbar or dock. It writes `applications/gel.desktop` and
  `icons/hicolor/256x256/apps/gel.png` to `~/.local/share` (or
  `$XDG_DATA_HOME`). The entry starts the `gel` binary it was installed from,
  so install it again after moving that binary. **Uninstall** removes both
  files. A check mark shows that it is installed.
- **Bash completion** (Linux) -- **(Re)Install** lets **Tab** complete a `gel`
  command in bash: branch and tag names, common `git log` options, and paths
  after `--`. It writes the script to `bash-completion/completions/gel` in
  `~/.local/share` (or `$XDG_DATA_HOME`), where your distribution's
  `bash-completion` package loads it from. Without that package, source it
  from `~/.bashrc`, e.g.
  `source ~/.local/share/bash-completion/completions/gel`. **Uninstall**
  removes the script. A check mark shows that it is installed.

Settings, window size and panel sizes are saved in:

- **Linux** -- `~/.config/gel/settings.json` (or `$XDG_CONFIG_HOME/gel`)
- **Windows** -- `%APPDATA%\gel\settings.json`
- **macOS** -- `~/Library/Application Support/gel/settings.json`
