/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "cli/command.h"

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <utility>

namespace ibmw::cli {

namespace {

bool StartsWith(std::string_view value, std::string_view prefix)
{
    return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
}

std::pair<std::string_view, std::string_view> SplitOption(std::string_view token)
{
    const auto equal = token.find('=');
    if (equal == std::string_view::npos) {
        return {token, {}};
    }
    return {token.substr(0, equal), token.substr(equal + 1)};
}

std::string JoinPath(const std::vector<std::string>& path)
{
    std::string result;
    for (const auto& item : path) {
        if (!result.empty()) {
            result += ' ';
        }
        result += item;
    }
    return result;
}

// Writes " (alias1, alias2)" when there are aliases.
void PrintAliases(std::ostream& output, const std::vector<std::string>& aliases)
{
    if (aliases.empty()) {
        return;
    }
    output << " (";
    for (size_t index = 0; index < aliases.size(); ++index) {
        if (index != 0) {
            output << ", ";
        }
        output << aliases[index];
    }
    output << ')';
}

} // namespace

bool Invocation::HasOption(std::string_view name) const
{
    return options.find(std::string(name)) != options.end();
}

std::string Invocation::OptionValue(std::string_view name, std::string defaultValue) const
{
    const auto finditr = options.find(std::string(name));
    if (finditr == options.end() || finditr->second.empty()) {
        return defaultValue;
    }
    return finditr->second.back().empty() ? defaultValue : finditr->second.back();
}

Command::Command(std::string name, std::string description)
    : name_(std::move(name)), description_(std::move(description))
{}

Command::~Command() = default;

Command& Command::AddSubcommand(std::string name, std::string description)
{
    subcommands_.push_back(std::make_unique<Command>(std::move(name), std::move(description)));
    return *subcommands_.back();
}

Command& Command::AddAlias(std::string alias)
{
    aliases_.push_back(std::move(alias));
    return *this;
}

Command& Command::AddArgument(std::string syntax, std::string description, bool required, bool variadic)
{
    arguments_.push_back(ArgumentSpec{.syntax = std::move(syntax),
                                      .description = std::move(description),
                                      .required = required,
                                      .variadic = variadic});
    return *this;
}

Command& Command::AddOption(std::string longName, std::string shortName, std::string metavar, std::string description,
                            OptionValueMode valueMode)
{
    std::string display = longName;
    if (!shortName.empty()) {
        display = shortName + ", " + display;
    }
    if (valueMode == OptionValueMode::kRequired) {
        display += " <" + metavar + ">";
    } else if (valueMode == OptionValueMode::kOptional) {
        display += "[=<" + metavar + ">]";
    }

    options_.push_back(OptionSpec{.canonical_name = std::move(longName),
                                  .short_name = std::move(shortName),
                                  .display = std::move(display),
                                  .description = std::move(description),
                                  .value_mode = valueMode,
                                  .parser_visible = true});
    return *this;
}

Command& Command::AddHelpOption(std::string display, std::string description)
{
    options_.push_back(OptionSpec{.canonical_name = {},
                                  .short_name = {},
                                  .display = std::move(display),
                                  .description = std::move(description),
                                  .value_mode = OptionValueMode::kNone,
                                  .parser_visible = false});
    return *this;
}

Command& Command::SetHandler(CommandHandler handler)
{
    handler_ = std::move(handler);
    return *this;
}

Command& Command::SetPassthrough(bool passthrough)
{
    passthrough_ = passthrough;
    return *this;
}

Command* Command::FindSubcommand(std::string_view token) const
{
    for (const auto& command : subcommands_) {
        if (command->name_ == token ||
            std::find(command->aliases_.begin(), command->aliases_.end(), token) != command->aliases_.end()) {
            return command.get();
        }
    }
    return nullptr;
}

const Command::OptionSpec* Command::FindOption(std::string_view token) const
{
    const auto [name, value] = SplitOption(token);
    static_cast<void>(value);
    for (const auto& option : options_) {
        if (option.parser_visible && (option.canonical_name == name || option.short_name == name)) {
            return &option;
        }
    }
    return nullptr;
}

bool Command::ContainsHelpRequest(const std::vector<std::string>& rawArgs, size_t argumentIndex) const
{
    for (size_t index = argumentIndex; index < rawArgs.size(); ++index) {
        if (rawArgs[index] == "--") {
            break;
        }
        if (rawArgs[index] == "--help" || rawArgs[index] == "-h") {
            return true;
        }
    }
    return false;
}

int Command::Dispatch(const std::vector<std::string>& rawArgs, size_t argumentIndex,
                      std::vector<std::string> commandPath) const
{
    if (passthrough_ && handler_ && subcommands_.empty()) {
        return Invoke(rawArgs, argumentIndex, std::move(commandPath));
    }
    if (argumentIndex >= rawArgs.size()) {
        if (!subcommands_.empty()) {
            PrintHelp(std::cout, JoinPath(commandPath));
            return 0;
        }
        return Invoke(rawArgs, argumentIndex, std::move(commandPath));
    }

    if (rawArgs[argumentIndex] == "--help" || rawArgs[argumentIndex] == "-h") {
        PrintHelp(std::cout, JoinPath(commandPath));
        return 0;
    }

    if (rawArgs[argumentIndex] == "help" && !subcommands_.empty()) {
        PrintHelp(std::cout, JoinPath(commandPath));
        return 0;
    }

    if (auto* subcommand = FindSubcommand(rawArgs[argumentIndex])) {
        commandPath.push_back(subcommand->name_);
        return subcommand->Dispatch(rawArgs, argumentIndex + 1, std::move(commandPath));
    }

    if (ContainsHelpRequest(rawArgs, argumentIndex) && handler_) {
        PrintHelp(std::cout, JoinPath(commandPath));
        return 0;
    }

    if (!subcommands_.empty() && !handler_) {
        PrintError("unknown subcommand '" + rawArgs[argumentIndex] + "'");
        return 1;
    }

    return Invoke(rawArgs, argumentIndex, std::move(commandPath));
}

int Command::Invoke(const std::vector<std::string>& rawArgs, size_t argumentIndex,
                    std::vector<std::string> commandPath) const
{
    Invocation invocation{.raw_args = rawArgs, .command_path = std::move(commandPath)};

    std::string error;
    if (!passthrough_ && !ParseInvocation(rawArgs, argumentIndex, invocation.command_path, invocation, error)) {
        return 1;
    }

    if (passthrough_) {
        invocation.positional_args.assign(rawArgs.begin() + static_cast<std::ptrdiff_t>(argumentIndex), rawArgs.end());
    }

    if (!handler_) {
        PrintHelp(std::cout, JoinPath(invocation.command_path));
        return 0;
    }
    return handler_(invocation);
}

bool Command::ParseInvocation(const std::vector<std::string>& rawArgs, size_t argumentIndex,
                              const std::vector<std::string>& commandPath, Invocation& invocation,
                              std::string& error) const
{
    static_cast<void>(commandPath);
    size_t cursor = argumentIndex;
    while (cursor < rawArgs.size()) {
        const auto& token = rawArgs[cursor++];
        if (token == "--") {
            invocation.positional_args.insert(invocation.positional_args.end(), rawArgs.begin() + cursor,
                                              rawArgs.end());
            break;
        }

        if (!StartsWith(token, "-")) {
            invocation.positional_args.push_back(token);
            continue;
        }

        const auto* option = FindOption(token);
        if (option == nullptr) {
            error = "unknown option '" + token + "'";
            PrintError(error);
            return false;
        }

        const auto [name, inlineValue] = SplitOption(token);
        if (option->value_mode == OptionValueMode::kNone) {
            if (!inlineValue.empty()) {
                error = "option '" + std::string(name) + "' does not take a value";
                PrintError(error);
                return false;
            }
            invocation.options[option->canonical_name].emplace_back();
            continue;
        }

        std::string value(inlineValue);
        if (value.empty() && option->value_mode == OptionValueMode::kRequired) {
            if (cursor >= rawArgs.size() || StartsWith(rawArgs[cursor], "-")) {
                error = "option '" + std::string(name) + "' requires a value";
                PrintError(error);
                return false;
            }
            value = rawArgs[cursor++];
        }
        invocation.options[option->canonical_name].push_back(std::move(value));
    }

    return CheckPositionalArgs(invocation, error);
}

bool Command::CheckPositionalArgs(const Invocation& invocation, std::string& error) const
{
    for (size_t index = 0; index < arguments_.size(); ++index) {
        if (arguments_[index].required && invocation.positional_args.size() <= index) {
            error = "missing required argument '" + arguments_[index].syntax + "'";
            PrintError(error);
            return false;
        }
    }

    const bool acceptsExtraPositionals = !arguments_.empty() && arguments_.back().variadic;
    if (!acceptsExtraPositionals && invocation.positional_args.size() > arguments_.size()) {
        const auto unexpectedIndex = arguments_.empty() ? 0 : arguments_.size();
        error = "unexpected positional argument '" + invocation.positional_args[unexpectedIndex] + "'";
        PrintError(error);
        return false;
    }
    return true;
}

void Command::PrintError(std::string_view message) const
{
    std::cerr << "ibmw: error: " << message << "\n";
}

void Command::PrintHelp(std::ostream& output, std::string invocationPath) const
{
    output << "Usage: " << invocationPath;
    if (!subcommands_.empty()) {
        output << " <command>";
    }
    for (const auto& argument : arguments_) {
        output << ' ' << argument.syntax;
    }
    if (!options_.empty() || !subcommands_.empty()) {
        output << " [options]";
    }
    output << "\n\n" << description_ << "\n";

    if (!subcommands_.empty()) {
        output << "\nCommands:\n";
        for (const auto& command : subcommands_) {
            output << "  " << command->name_;
            PrintAliases(output, command->aliases_);
            output << "\t" << command->description_ << "\n";
        }
    }

    if (!arguments_.empty()) {
        output << "\nArguments:\n";
        for (const auto& argument : arguments_) {
            output << "  " << argument.syntax << "\t" << argument.description << "\n";
        }
    }

    if (!options_.empty() || !subcommands_.empty()) {
        output << "\nOptions:\n";
        for (const auto& option : options_) {
            output << "  " << option.display << "\t" << option.description << "\n";
        }
        output << "  -h, --help\tShow this help\n";
    }
}

int Command::Run(int argc, char** argv) const
{
    std::vector<std::string> rawArgs;
    rawArgs.reserve(static_cast<size_t>(std::max(argc, 1)));
    for (int index = 0; index < argc; ++index) {
        rawArgs.emplace_back(argv[index] == nullptr ? "" : argv[index]);
    }
    if (rawArgs.empty()) {
        rawArgs.emplace_back(name_);
    }

    std::vector<std::string> commandPath{name_};
    return Dispatch(rawArgs, 1, std::move(commandPath));
}

} // namespace ibmw::cli
