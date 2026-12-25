#pragma once

#include <string>
#include <vector>
#include <windows.h>

namespace WindowsProcess {
    struct ChildProcess {
        HANDLE process = nullptr;
        HANDLE output = nullptr;
        DWORD processId = 0;
    };

    struct Result {
        DWORD exitCode = 0;
        std::string output;
    };

    std::string quoteWindowsArgument(const std::string& argument);
    bool start(const std::string& executable, const std::vector<std::string>& arguments,
        const std::string& workingDirectory, ChildProcess& child, std::string& error);
    bool drainOutput(HANDLE output, std::string* captured, std::string& error);
    bool wait(ChildProcess& child, DWORD& exitCode, std::string& error);
    void close(ChildProcess& child);
    bool runCaptured(const std::string& executable, const std::vector<std::string>& arguments,
        const std::string& workingDirectory, Result& result, std::string& error);
}
