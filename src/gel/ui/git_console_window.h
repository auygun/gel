// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef GEL_UI_GIT_CONSOLE_WINDOW_H
#define GEL_UI_GIT_CONSOLE_WINDOW_H

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "gel/persistent_settings.h"
#include "gel/ui/git_cmd_runner.h"
#include "gel/ui/modules/text_viewer.h"

// Git console window: displays output from in-progress git tasks
// (cherry-pick, revert, rebase) and provides Continue/Abort controls.
class GitConsoleWindow : public TextViewer::Delegate {
 public:
  // Asks the user to confirm an action, calling |on_confirm| if they do.
  using ConfirmCallback = std::function<void(const std::string& title,
                                             const std::string& message,
                                             std::function<void()> on_confirm)>;

  GitConsoleWindow(GitCmdRunner& runner,
                   PersistentSettings& settings,
                   ConfirmCallback confirm);

  void Open();
  void Toggle();
  void Update(bool window_focused);
  bool IsOpen() const { return open_; }

 private:
  using LineType = ConsoleLine::Type;

  // TextViewer::Delegate implementation.
  void RenderLine(int line_index, const std::string& line) override;
  bool OnCtrlClick(int line_index, int char_offset) override;
  void OnRightClick(int line_index, int char_offset) override;
  void OnContextMenu(int line_index) override;
  void OnSearchInput(char* buf, size_t buf_size) override;

  void AppendLine(std::string text, LineType type);
  void RebuildLines();
  void Clear();
  // Asks for confirmation, then kills the running command.
  void ConfirmKill();
  // Draws the row answering the question from git or ssh, if any.
  void DrawPromptRow();
  // Wipes the text typed and the copies ImGui keeps of it.
  void ClearPromptInput();

  GitCmdRunner& runner_;
  PersistentSettings& settings_;
  ConfirmCallback confirm_;

  TextViewer text_viewer_;

  bool open_ = false;
  bool show_ = false;
  bool uncollapse_ = false;
  bool restore_pending_ = true;
  // Keeps the console from taking focus as it reappears on startup.
  bool no_focus_on_appearing_ = false;
  base::MatchOptions search_options_;
  TaskState last_state_ = TaskState::kIdle;

  std::vector<std::string> lines_;
  std::vector<LineType> line_types_;

  // The URL right-clicked, for the context menu to offer.
  std::optional<std::string> ctx_menu_url_;

  // Answer being typed for the question from git or ssh.
  char prompt_input_[1024] = {};
  // Request id of the question last shown, to focus the input for a new one
  // and wipe it once the question is gone.
  int prompt_id_ = 0;
  // ImGui id of the input field.
  unsigned int prompt_input_id_ = 0;
};

#endif  // GEL_UI_GIT_CONSOLE_WINDOW_H
