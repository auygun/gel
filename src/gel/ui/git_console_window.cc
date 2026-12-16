// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "gel/ui/git_console_window.h"

#include <algorithm>
#include <cstring>
#include <string_view>

#include "gel/ui/modules/links.h"
#include "gel/ui/style.h"
#include "gel/ui/utils.h"
#include "third_party/imgui/imgui/imgui.h"
#include "third_party/imgui/imgui/imgui_internal.h"

GitConsoleWindow::GitConsoleWindow(GitCmdRunner& runner,
                                   PersistentSettings& settings,
                                   ConfirmCallback confirm)
    : runner_(runner),
      settings_(settings),
      confirm_(std::move(confirm)),
      text_viewer_(*this) {
  text_viewer_.set_keyboard_scroll(true);
}

void GitConsoleWindow::Open() {
  if (!open_)
    show_ = true;
  uncollapse_ = true;
}

void GitConsoleWindow::Toggle() {
  if (open_ && settings_.console_window_collapsed)
    uncollapse_ = true;
  else if (open_) {
    open_ = false;
    settings_.console_window_open = false;
  } else {
    Open();
  }
}

void GitConsoleWindow::RenderLine(int line_index, const std::string& line) {
  ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
  if (line_index >= 0 && line_index < static_cast<int>(line_types_.size())) {
    if (line_types_[line_index] == LineType::kCommand)
      color = ResolveColor(ColorId::kGreen);
    else if (line_types_[line_index] == LineType::kInfo)
      color = ResolveColor(ColorId::kCyan);
  }
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  RenderTextWithLinks(line, FindUrls(line));
  ImGui::PopStyleColor();
}

bool GitConsoleWindow::OnCtrlClick(int line_index, int char_offset) {
  if (line_index < 0 || line_index >= static_cast<int>(lines_.size()))
    return false;
  auto url = FindUrlAt(lines_[line_index], char_offset);
  if (!url)
    return false;
  OpenUrl(*url);
  return true;
}

void GitConsoleWindow::OnRightClick(int line_index, int char_offset) {
  ctx_menu_url_.reset();
  if (line_index >= 0 && line_index < static_cast<int>(lines_.size()))
    ctx_menu_url_ = FindUrlAt(lines_[line_index], char_offset);
}

void GitConsoleWindow::OnContextMenu(int line_index) {
  if (!ctx_menu_url_)
    return;
  ImGui::Separator();
  if (ImGui::MenuItem("Open link in browser"))
    OpenUrl(*ctx_menu_url_);
  if (ImGui::MenuItem("Copy link URL"))
    ImGui::SetClipboardText(ctx_menu_url_->c_str());
}

void GitConsoleWindow::OnSearchInput(char* buf, size_t buf_size) {
  InputTextContextMenu(buf, buf_size);
}

void GitConsoleWindow::AppendLine(std::string text, LineType type) {
  // Output after a progress line overwrites it, like in a terminal. Command
  // and info lines are added below, keeping the last progress of a command.
  if (!lines_.empty() && line_types_.back() == LineType::kProgress &&
      (type == LineType::kOutput || type == LineType::kProgress)) {
    lines_.back() = std::move(text);
    line_types_.back() = type;
    return;
  }
  lines_.push_back(std::move(text));
  line_types_.push_back(type);
}

void GitConsoleWindow::RebuildLines() {
  auto& output = runner_.task_output();

  // Add info lines once when output is initially empty.
  if (output.empty() && lines_.empty()) {
    auto state = runner_.task_state();
    if (state == TaskState::kCmdRunning) {
      AppendLine("Running...", LineType::kInfo);
    } else if (state == TaskState::kWaitingForUser) {
      char msg[128];
      snprintf(msg, sizeof(msg), "A %s is in progress.",
               GetTaskName(runner_.task()));
      AppendLine(msg, LineType::kInfo);
      AppendLine(
          "You can continue, abort, or resolve conflicts and then continue.",
          LineType::kInfo);
      AppendLine("", LineType::kOutput);
    }
    return;
  }

  for (auto& line : output) {
    // Commands are separated from the output before them by an empty line.
    // Added directly, as AppendLine() would overwrite a progress line with it.
    if (line.type == LineType::kCommand && !lines_.empty() &&
        !lines_.back().empty()) {
      lines_.emplace_back();
      line_types_.push_back(LineType::kOutput);
    }
    // A line given with newlines (e.g. a command with a multi-line commit
    // message) is shown as several lines of the same type.
    std::string_view rest(line.text);
    for (;;) {
      size_t eol = rest.find('\n');
      if (eol == std::string_view::npos) {
        AppendLine(std::string(rest), line.type);
        break;
      }
      AppendLine(std::string(rest.substr(0, eol)), line.type);
      rest.remove_prefix(eol + 1);
    }
  }
  output.clear();
}

void GitConsoleWindow::Clear() {
  lines_.clear();
  line_types_.clear();
  runner_.task_output().clear();
  // The search matches and the selection refer to the removed lines.
  text_viewer_.Reset();
}

void GitConsoleWindow::ConfirmKill() {
  std::string message = "Kill the running \"git " + runner_.command_name() +
                        "\"? It may leave the repository with part of the "
                        "command's changes made.";
  if (size_t queued = runner_.queued_count(); queued > 0) {
    message += "\n\nThe " + std::to_string(queued) + " command";
    message += queued == 1 ? " queued after it is" : "s queued after it are";
    message += " discarded.";
  }
  confirm_("Kill command?", message,
           [this, chain_id = runner_.chain_id()]() { runner_.Kill(chain_id); });
}

namespace {

// How a question from git or ssh is answered.
enum class PromptStyle {
  // Text that is hidden while typed, e.g. a passphrase.
  kSecret,
  // Text that is shown, e.g. a user name.
  kText,
  // "yes" or "no" as text, e.g. to accept a host key.
  kYesNoText,
  // Yes or no, given by the exit code of the askpass program.
  kConfirm,
};

PromptStyle GetPromptStyle(const AskpassServer::Request& request) {
  if (request.kind == AskpassServer::Kind::kConfirm)
    return PromptStyle::kConfirm;
  std::string_view prompt = request.prompt;
  // ssh: "Are you sure you want to continue connecting (yes/no/
  // [fingerprint])?"
  if (prompt.find("(yes/no") != std::string_view::npos)
    return PromptStyle::kYesNoText;
  // git: "Username for 'https://example.com': "
  if (prompt.starts_with("Username"))
    return PromptStyle::kText;
  return PromptStyle::kSecret;
}

}  // namespace

void GitConsoleWindow::ClearPromptInput() {
  SecureZero(prompt_input_, sizeof(prompt_input_));
  // ImGui edits a copy of the text, and keeps the text it started with to
  // revert to.
  if (ImGuiInputTextState* state = ImGui::GetInputTextState(prompt_input_id_)) {
    if (state->TextA.Data)
      SecureZero(state->TextA.Data, state->TextA.Size);
    if (state->TextToRevertTo.Data)
      SecureZero(state->TextToRevertTo.Data, state->TextToRevertTo.Size);
    state->TextLen = 0;
    state->WantReloadUserBuf = true;
  }
  // And copies the text when the field loses focus.
  ImGuiContext& g = *ImGui::GetCurrentContext();
  if (g.InputTextDeactivatedState.TextA.Data) {
    SecureZero(g.InputTextDeactivatedState.TextA.Data,
               g.InputTextDeactivatedState.TextA.Size);
  }
}

void GitConsoleWindow::DrawPromptRow() {
  const AskpassServer::Request* request = runner_.prompt();
  if (!request)
    return;
  PromptStyle style = GetPromptStyle(*request);
  bool is_new = request->id != prompt_id_;
  prompt_id_ = request->id;

  ImGui::PushID(request->id);
  if (style == PromptStyle::kConfirm || style == PromptStyle::kYesNoText) {
    if (ImGui::Button("Yes")) {
      runner_.AnswerPrompt(style == PromptStyle::kYesNoText ? "yes" : "");
    } else {
      ImGui::SameLine();
      if (ImGui::Button("No")) {
        if (style == PromptStyle::kYesNoText)
          runner_.AnswerPrompt("no");
        else
          runner_.CancelPrompt();
      }
    }
    ImGui::PopID();
    return;
  }

  const ImGuiStyle& im_style = ImGui::GetStyle();
  float buttons_width =
      ImGui::CalcTextSize("OK").x + ImGui::CalcTextSize("Cancel").x +
      im_style.FramePadding.x * 4 + im_style.ItemSpacing.x * 2;
  ImGui::SetNextItemWidth(
      (std::max)(ImGui::GetContentRegionAvail().x - buttons_width, 100.0f));
  if (is_new)
    ImGui::SetKeyboardFocusHere();
  ImGuiInputTextFlags flags =
      ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_NoUndoRedo;
  if (style == PromptStyle::kSecret)
    flags |= ImGuiInputTextFlags_Password;
  bool entered = ImGui::InputText("##prompt_input", prompt_input_,
                                  sizeof(prompt_input_), flags);
  prompt_input_id_ = ImGui::GetItemID();
  InputTextContextMenu(prompt_input_, sizeof(prompt_input_),
                       style == PromptStyle::kSecret);
  ImGui::SameLine();
  bool ok = ImGui::Button("OK");
  ImGui::SameLine();
  if (ImGui::Button("Cancel")) {
    runner_.CancelPrompt();
  } else if (entered || ok) {
    runner_.AnswerPrompt(
        std::string_view(prompt_input_, std::strlen(prompt_input_)));
  }
  ImGui::PopID();
}

void GitConsoleWindow::Update(bool window_focused) {
  if (restore_pending_) {
    restore_pending_ = false;
    if (settings_.console_window_open) {
      show_ = true;
      // Reopened as it was left, the console shouldn't take the keyboard
      // from the commit list.
      no_focus_on_appearing_ = true;
    }
  }
  bool should_show = runner_.ConsumeShowConsole();
  if (should_show && !open_) {
    show_ = true;
  }
  // Wipe what was typed once the question is answered or gone, e.g. when
  // ssh stopped waiting. A new question needs the window open and expanded.
  const AskpassServer::Request* request = runner_.prompt();
  if (prompt_id_ != 0 && (!request || request->id != prompt_id_)) {
    ClearPromptInput();
    prompt_id_ = 0;
  }
  if (request && request->id != prompt_id_)
    Open();

  char popup_title[64];
  const char* task_name = GetTaskName(runner_.task());
  if (task_name[0] != '\0' && runner_.task_state() != TaskState::kIdle)
    snprintf(popup_title, sizeof(popup_title), "Console - %s###git_console",
             task_name);
  else
    snprintf(popup_title, sizeof(popup_title), "Console###git_console");

  if (show_) {
    if (settings_.console_window_width > 0 &&
        settings_.console_window_height > 0) {
      ImGui::SetNextWindowSize(
          ImVec2(static_cast<float>(settings_.console_window_width),
                 static_cast<float>(settings_.console_window_height)),
          ImGuiCond_FirstUseEver);
    } else {
      ImVec2 display = ImGui::GetIO().DisplaySize;
      ImGui::SetNextWindowSize(ImVec2(display.x * 0.7f, display.y * 0.7f),
                               ImGuiCond_FirstUseEver);
    }
    if (settings_.console_window_x >= 0 && settings_.console_window_y >= 0) {
      ImGui::SetNextWindowPos(
          ImVec2(static_cast<float>(settings_.console_window_x),
                 static_cast<float>(settings_.console_window_y)),
          ImGuiCond_FirstUseEver);
    }
    ImGui::SetNextWindowCollapsed(settings_.console_window_collapsed);
    show_ = false;
    open_ = true;
  }

  // Closing the console cancels the questions waiting for an answer, which
  // nothing would show while it's closed.
  if (!open_ && runner_.prompt())
    runner_.CancelPrompts();

  if (!open_)
    return;
  if (uncollapse_) {
    ImGui::SetNextWindowCollapsed(false);
    uncollapse_ = false;
  }
  if (!window_focused)
    ImGui::PushStyleColor(ImGuiCol_TitleBgActive,
                          ImGui::GetStyleColorVec4(ImGuiCol_TitleBg));
  ImGuiWindowFlags flags = ImGuiWindowFlags_None;
  if (no_focus_on_appearing_) {
    flags |= ImGuiWindowFlags_NoFocusOnAppearing;
    no_focus_on_appearing_ = false;
  }
  if (ImGui::Begin(popup_title, &open_, flags)) {
    bool focused =
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    text_viewer_.set_keyboard_scroll(focused);
    auto state = runner_.task_state();
    auto& output = runner_.task_output();

    // Rebuild the line vectors when the output or state changes.
    bool output_changed = !output.empty() || state != last_state_;
    if (output_changed) {
      RebuildLines();
    }

    // Reserve space for the button row at the bottom, and the row answering
    // a question from git or ssh above it.
    float reserved = ImGui::GetFrameHeightWithSpacing();
    if (runner_.prompt())
      reserved += ImGui::GetFrameHeightWithSpacing();

    ImGui::BeginChild("##tv_container", ImVec2(0, -reserved));
    text_viewer_.Update(0, lines_, &search_options_);
    ImGui::EndChild();

    // Auto-scroll to the last line when new output arrives, unless the user
    // is holding the scrollbar to look at earlier output.
    if (output_changed && !lines_.empty() && !text_viewer_.scrollbar_held())
      text_viewer_.ScrollToLine(static_cast<int>(lines_.size()) - 1);

    last_state_ = state;

    DrawPromptRow();

    if (state == TaskState::kWaitingForUser) {
      if (ImGui::Button("Continue")) {
        runner_.Continue();
      }
      ImGui::SameLine();
      if (runner_.task() != GitTask::kMerge) {
        if (ImGui::Button("Skip")) {
          runner_.Skip();
        }
        ImGui::SameLine();
      }
      if (ImGui::Button("Abort")) {
        runner_.Abort();
      }
      ImGui::SameLine();
      if (ImGui::Button("Quit")) {
        runner_.Quit();
      }
      ImGui::SameLine();
      if (ImGui::Button("Run git-gui")) {
        runner_.Spawn({"gui", "citool"}, true);
      }
      ImGui::SameLine();
    }
    if (runner_.IsCommandBusy()) {
      ImGui::BeginDisabled(runner_.kill_pending());
      if (ImGui::Button("Kill"))
        ConfirmKill();
      ImGui::EndDisabled();
      ImGui::SameLine();
    }
    if (ImGui::Button("Close"))
      open_ = false;
    if (state == TaskState::kIdle) {
      ImGui::SameLine();
      if (ImGui::Button("Clear")) {
        Clear();
      }
    }
  }
  ImGuiWindow* win = ImGui::GetCurrentWindow();
  ImVec2 pos = win->Pos;
  ImVec2 size = win->SizeFull;
  bool collapsed = win->Collapsed;
  ImGui::End();
  settings_.console_window_x = static_cast<int>(pos.x);
  settings_.console_window_y = static_cast<int>(pos.y);
  settings_.console_window_width = static_cast<int>(size.x);
  settings_.console_window_height = static_cast<int>(size.y);
  settings_.console_window_collapsed = collapsed;
  settings_.console_window_open = open_;
  if (!window_focused)
    ImGui::PopStyleColor();
}
