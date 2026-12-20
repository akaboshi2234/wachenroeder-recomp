// main.cpp - process entry point; all logic lives in wach::app::run.
//
// On Windows the CRT passes argv in the active ANSI code page, which breaks
// non-ASCII paths (e.g. "Wachenröder"). The Windows branch re-reads the
// UTF-16 command line and converts it to UTF-8, and switches the console
// code page so UTF-8 output displays correctly.
#include "app/app.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <string>
#include <vector>

namespace {

#ifdef _WIN32
std::string utf8_from_wide(const wchar_t* text) {
    if (text == nullptr) {
        return {};
    }
    const int size = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(size - 1), '\0');
    if (size > 1) {
        ::WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
    }
    return out;
}
#endif

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    ::SetConsoleOutputCP(CP_UTF8);
    ::SetConsoleCP(CP_UTF8);
    int wide_argc = 0;
    LPWSTR* wide_argv = ::CommandLineToArgvW(::GetCommandLineW(), &wide_argc);
    if (wide_argv != nullptr) {
        std::vector<std::string> args;
        args.reserve(static_cast<std::size_t>(wide_argc));
        for (int i = 0; i < wide_argc; ++i) {
            args.push_back(utf8_from_wide(wide_argv[i]));
        }
        ::LocalFree(wide_argv);
        std::vector<char*> pointers;
        pointers.reserve(args.size() + 1);
        for (std::string& arg : args) {
            pointers.push_back(arg.data());
        }
        pointers.push_back(nullptr);
        return wach::app::run(static_cast<int>(args.size()), pointers.data());
    }
#endif
    return wach::app::run(argc, argv);
}
