// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#include "base/command_line.h"

#include <algorithm>

CommandLine::CommandLine(int argc,
                         char** argv,
                         const std::vector<char>& value_flags,
                         const std::vector<char>& attached_value_flags,
                         const std::vector<std::string>& long_value_options) {
  if (argc > 0)
    program_ = argv[0];

  auto contains = [](const auto& list, const auto& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
  };

  bool stop_parsing = false;

  for (int i = 1; i < argc; i++) {
    std::string arg = argv[i];

    if (stop_parsing) {
      path_filter_.push_back(arg);
      continue;
    }

    if (arg == "--") {
      stop_parsing = true;
      continue;
    }

    if (arg.starts_with("--")) {
      Item item{Item::Kind::kLongSwitch, 0, arg.substr(2), {}, {arg}};
      auto eq = item.long_name.find('=');
      if (eq != std::string::npos) {
        item.value = item.long_name.substr(eq + 1);
        item.long_name.resize(eq);
      } else if (contains(long_value_options, item.long_name) && i + 1 < argc) {
        // Takes the next argument whatever it is, as git does.
        item.value = argv[++i];
        item.tokens.push_back(item.value);
      }
      items_.push_back(std::move(item));
    } else if (arg.starts_with('-') && arg.size() > 1) {
      if (std::all_of(arg.begin() + 1, arg.end(),
                      [](char c) { return c >= '0' && c <= '9'; })) {
        // A number, e.g. git log's -10.
        items_.push_back({Item::Kind::kOther, 0, {}, {}, {arg}});
        continue;
      }
      char flag = arg[1];
      bool takes_value = contains(value_flags, flag);
      bool takes_attached_value = contains(attached_value_flags, flag);
      if (arg.size() == 2) {
        Item item{Item::Kind::kShortSwitch, flag, {}, {}, {arg}};
        // Flag accepts a value: consume next arg if it doesn't look like a
        // switch.
        if (takes_value && i + 1 < argc && argv[i + 1][0] != '-') {
          item.value = argv[++i];
          item.tokens.push_back(item.value);
        }
        items_.push_back(std::move(item));
      } else if (takes_value || takes_attached_value) {
        // Flag with attached value (e.g. -n1, -U5).
        items_.push_back(
            {Item::Kind::kShortSwitch, flag, {}, arg.substr(2), {arg}});
      } else {
        // Combined boolean flags (e.g. -abc).
        for (size_t j = 1; j < arg.size(); j++) {
          items_.push_back({Item::Kind::kShortSwitch,
                            arg[j],
                            {},
                            {},
                            {std::string("-") + arg[j]}});
        }
      }
    } else {
      items_.push_back({Item::Kind::kArg, 0, {}, {}, {arg}});
      args_.push_back(arg);
    }
  }
}

const CommandLine::Item* CommandLine::FindLast(char short_name) const {
  for (auto it = items_.rbegin(); it != items_.rend(); ++it) {
    if (it->kind == Item::Kind::kShortSwitch && it->short_name == short_name)
      return &*it;
  }
  return nullptr;
}

const CommandLine::Item* CommandLine::FindLast(
    const std::string& long_name) const {
  for (auto it = items_.rbegin(); it != items_.rend(); ++it) {
    if (it->kind == Item::Kind::kLongSwitch && it->long_name == long_name)
      return &*it;
  }
  return nullptr;
}

bool CommandLine::HasSwitch(char short_name) const {
  return FindLast(short_name) != nullptr;
}

bool CommandLine::HasSwitch(const std::string& long_name) const {
  return FindLast(long_name) != nullptr;
}

std::string CommandLine::GetSwitchValue(char short_name) const {
  const Item* item = FindLast(short_name);
  return item ? item->value : std::string();
}

std::string CommandLine::GetSwitchValue(const std::string& long_name) const {
  const Item* item = FindLast(long_name);
  return item ? item->value : std::string();
}

std::vector<std::string> CommandLine::BuildArgList(
    const std::vector<char>& skip_short,
    const std::vector<std::string>& skip_long) const {
  std::vector<std::string> result;
  for (const auto& item : items_) {
    if (item.kind == Item::Kind::kShortSwitch &&
        std::find(skip_short.begin(), skip_short.end(), item.short_name) !=
            skip_short.end())
      continue;
    if (item.kind == Item::Kind::kLongSwitch &&
        std::find(skip_long.begin(), skip_long.end(), item.long_name) !=
            skip_long.end())
      continue;
    result.insert(result.end(), item.tokens.begin(), item.tokens.end());
  }
  return result;
}
