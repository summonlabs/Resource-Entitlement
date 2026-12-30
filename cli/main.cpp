// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Summon Software Labs.

#include <exception>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "commands.hpp"
#include "kv.hpp"
#include "resource_entitlement/error.hpp"

namespace {

int run(const std::vector<std::string>& arguments) {
  try {
    if (arguments.empty()) {
      entl::cli::print_usage();
      return entl::cli::kExitUsage;
    }
    const std::string& command = arguments.front();
    if (command == "--help" || command == "-h" || command == "help") {
      entl::cli::print_usage();
      return entl::cli::kExitOk;
    }
    if (command == "--version" || command == "-V") {
      std::cout << "entl " << "1.0.0" << " (" << (sizeof(void*) == 8u ? "x64" : "x86") << ")\n";
      return entl::cli::kExitOk;
    }
    if (!entl::cli::is_known_command(command)) {
      return entl::cli::report_error(
          entl::Error(entl::ErrorCode::kMalformedInput, "unknown command", command));
    }
    auto args = entl::cli::Args::parse(std::vector<std::string>(arguments.begin() + 1, arguments.end()));
    if (!args.has_value()) {
      return entl::cli::report_error(args.error());
    }
    return entl::cli::dispatch(command, args.value());
  } catch (const std::exception& error) {
    return entl::cli::report_error(
        entl::Error(entl::ErrorCode::kInternalError, "unhandled exception", error.what()));
  } catch (...) {
    return entl::cli::report_error(
        entl::Error(entl::ErrorCode::kInternalError, "unhandled non-standard exception"));
  }
}

/// Ends the tool. An answer that did not reach its reader is an error.
int finish(int code) {
  std::cout.flush();
  if (!std::cout) {
    std::cerr << "entl: the answer could not be written\n";
    return entl::cli::kExitDurability;
  }
  return code;
}

}  // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
  std::vector<std::string> arguments;
  for (int index = 1; index < argc; ++index) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, argv[index], -1, nullptr, 0, nullptr, nullptr);
    std::string argument(size > 0 ? static_cast<std::size_t>(size) : 1u, '\0');
    (void)WideCharToMultiByte(CP_UTF8, 0, argv[index], -1, argument.data(), size, nullptr, nullptr);
    argument.pop_back();
    arguments.push_back(std::move(argument));
  }
  return finish(run(arguments));
}
#else
int main(int argc, char** argv) {
  return finish(run(std::vector<std::string>(argv + (argc > 0 ? 1 : 0), argv + argc)));
}
#endif
