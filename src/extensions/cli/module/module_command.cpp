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

#include "module_command.h"

#include <exception>
#include <iostream>
#include <string>
#include <vector>

#include "cli/command.h"
#include "info_command.h"
#include "list_command.h"

int RunModuleCommand(int argc, const char* const* argv)
{
    try {
        ibmw::cli::Command module("ibmw module", "Inspect registered local modules");
        ibmw::cli::module::AddListCommand(module);
        ibmw::cli::module::AddInfoCommand(module);
        std::vector<std::string> arguments;
        for (int index = 0; index < argc; ++index) {
            arguments.emplace_back(argv[index]);
        }
        std::vector<char*> mutable_argv;
        for (auto& argument : arguments) {
            mutable_argv.push_back(argument.data());
        }
        return module.Run(static_cast<int>(mutable_argv.size()), mutable_argv.data());
    } catch (const std::exception& error) {
        std::cerr << "ibmw module: error: " << error.what() << '\n';
    } catch (...) {
        std::cerr << "ibmw module: error: Unknown failure.\n";
    }
    return 1;
}
