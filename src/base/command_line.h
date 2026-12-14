// Copyright (C) 2026 Opera Norway AS. All rights reserved.
//
// This file is an original work developed by Opera.

#ifndef BASE_COMMAND_LINE_H
#define BASE_COMMAND_LINE_H

#include <string>
#include <vector>

class CommandLine {
 public:
  // Constructs a CommandLine from argv.
  // `value_flags` lists short flag characters that take a value, attached or
  // as the next argument (e.g. -n1, -n 1).
  // `attached_value_flags` lists short flag characters whose value is optional
  // and must be attached (e.g. -U5); on their own they are boolean.
  // Flags in neither set are treated as boolean; characters after them are
  // parsed as additional flags (combined form).
  // `long_value_options` lists long options that take a value, attached or as
  // the next argument (e.g. --grep=x, --grep x). Other long options take a
  // value only attached.
  // A dash followed by digits only (e.g. -10) is kept as one argument.
  CommandLine(int argc,
              char** argv,
              const std::vector<char>& value_flags = {},
              const std::vector<char>& attached_value_flags = {},
              const std::vector<std::string>& long_value_options = {});

  // The program name (argv[0]).
  const std::string& program() const { return program_; }

  // True if -<c> or --<name> was present.
  bool HasSwitch(char short_name) const;
  bool HasSwitch(const std::string& long_name) const;

  // Returns the value for -<c> <val> or --<name>=<val> (or empty string). The
  // last one if given more than once.
  std::string GetSwitchValue(char short_name) const;
  std::string GetSwitchValue(const std::string& long_name) const;

  // All non-switch arguments, in order.
  const std::vector<std::string>& GetArgs() const { return args_; }

  // Arguments after "--", typically used as path filters.
  const std::vector<std::string>& GetPathFilter() const { return path_filter_; }

  // The arguments before "--", as given and in order, excluding the specified
  // switches (with their values). The order and repeated switches matter to
  // some commands, e.g. git log's "--not" and "--grep".
  std::vector<std::string> BuildArgList(
      const std::vector<char>& skip_short,
      const std::vector<std::string>& skip_long) const;

 private:
  struct Item {
    enum class Kind {
      kShortSwitch,
      kLongSwitch,
      kArg,
      // Passed on as is, e.g. -10.
      kOther,
    };

    Kind kind = Kind::kArg;
    // The switch's name: the character of a short switch.
    char short_name = 0;
    std::string long_name;
    std::string value;
    // As given: the argument, followed by the switch's value if separate.
    std::vector<std::string> tokens;
  };

  std::string program_;
  // All arguments before "--", in order.
  std::vector<Item> items_;
  std::vector<std::string> args_;
  std::vector<std::string> path_filter_;

  const Item* FindLast(char short_name) const;
  const Item* FindLast(const std::string& long_name) const;
};

#endif  // BASE_COMMAND_LINE_H
