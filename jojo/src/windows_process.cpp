#include "windows_process.h"

#include <filesystem>
#include <iostream>
#include <sstream>

namespace WindowsProcess {
    namespace {
        std::string windowsError(DWORD error) {
            return "Windows error " + std::to_string(error);
        }
    }

    std::string quoteWindowsArgument(const std::string& argument) {
        std::string quoted = "\"";
        size_t backslashes = 0;
        for (char character : argument) {
            if (character == '\\') {
                ++backslashes;
            } else if (character == '"') {
                quoted.append(backslashes * 2 + 1, '\\');
                quoted += '"';
                backslashes = 0;
            } else {
                quoted.append(backslashes, '\\');
                backslashes = 0;
                quoted += character;
            }
        }
        quoted.append(backslashes * 2, '\\');
        quoted += '"';
        return quoted;
    }

    bool start(const std::string& executable, const std::vector<std::string>& arguments,
        const std::string& workingDirectory, ChildProcess& child, std::string& error) {
        if (executable.empty()) {
            error = "Executable name is empty.";
            return false;
        }

        SECURITY_ATTRIBUTES securityAttributes{};
        securityAttributes.nLength = sizeof(securityAttributes);
        securityAttributes.bInheritHandle = TRUE;
        HANDLE outputRead = nullptr;
        HANDLE outputWrite = nullptr;
        if (!CreatePipe(&outputRead, &outputWrite, &securityAttributes, 0)) {
            error = "Could not create process output pipe: " + windowsError(GetLastError());
            return false;
        }
        if (!SetHandleInformation(outputRead, HANDLE_FLAG_INHERIT, 0)) {
            const DWORD errorCode = GetLastError();
            CloseHandle(outputRead);
            CloseHandle(outputWrite);
            error = "Could not configure process output pipe: " + windowsError(errorCode);
            return false;
        }

        STARTUPINFOA startupInfo{};
        startupInfo.cb = sizeof(startupInfo);
        startupInfo.dwFlags = STARTF_USESTDHANDLES;
        startupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startupInfo.hStdOutput = outputWrite;
        startupInfo.hStdError = outputWrite;

        std::string commandLine = quoteWindowsArgument(executable);
        for (const auto& argument : arguments) {
            commandLine += " ";
            commandLine += quoteWindowsArgument(argument);
        }
        std::vector<char> mutableCommandLine(commandLine.begin(), commandLine.end());
        mutableCommandLine.push_back('\0');

        const std::filesystem::path executablePath(executable);
        const char* applicationName =
            executablePath.has_parent_path() || executablePath.is_absolute() ? executable.c_str() : nullptr;
        PROCESS_INFORMATION processInfo{};
        std::string workingDirectoryCopy = workingDirectory;
        const BOOL created = CreateProcessA(
            applicationName,
            mutableCommandLine.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_NO_WINDOW,
            nullptr,
            workingDirectoryCopy.empty() ? nullptr : workingDirectoryCopy.c_str(),
            &startupInfo,
            &processInfo);
        const DWORD createError = created ? ERROR_SUCCESS : GetLastError();
        CloseHandle(outputWrite);
        if (!created) {
            CloseHandle(outputRead);
            error = "Could not start '" + executable + "': " + windowsError(createError);
            return false;
        }

        CloseHandle(processInfo.hThread);
        child.process = processInfo.hProcess;
        child.output = outputRead;
        child.processId = processInfo.dwProcessId;
        error.clear();
        return true;
    }

    bool drainOutput(HANDLE output, std::string* captured, std::string& error) {
        char buffer[4096];
        while (true) {
            DWORD bytesRead = 0;
            if (ReadFile(output, buffer, sizeof(buffer), &bytesRead, nullptr)) {
                if (bytesRead == 0) break;
                if (captured) {
                    captured->append(buffer, bytesRead);
                } else {
                    std::cout.write(buffer, static_cast<std::streamsize>(bytesRead));
                    std::cout.flush();
                }
                continue;
            }
            const DWORD readError = GetLastError();
            if (readError == ERROR_BROKEN_PIPE || readError == ERROR_HANDLE_EOF) break;
            error = "Could not read process output: " + windowsError(readError);
            return false;
        }
        error.clear();
        return true;
    }

    bool wait(ChildProcess& child, DWORD& exitCode, std::string& error) {
        const DWORD waitResult = WaitForSingleObject(child.process, INFINITE);
        if (waitResult != WAIT_OBJECT_0) {
            error = "Could not wait for process completion: " + windowsError(GetLastError());
            return false;
        }
        if (!GetExitCodeProcess(child.process, &exitCode)) {
            error = "Could not read process exit code: " + windowsError(GetLastError());
            return false;
        }
        error.clear();
        return true;
    }

    void close(ChildProcess& child) {
        if (child.output) CloseHandle(child.output);
        if (child.process) CloseHandle(child.process);
        child = {};
    }

    bool runCaptured(const std::string& executable, const std::vector<std::string>& arguments,
        const std::string& workingDirectory, Result& result, std::string& error) {
        result = {};
        ChildProcess child;
        if (!start(executable, arguments, workingDirectory, child, error)) return false;

        std::string outputError;
        const bool readSucceeded = drainOutput(child.output, &result.output, outputError);
        const bool waitSucceeded = wait(child, result.exitCode, error);
        close(child);
        if (!readSucceeded) {
            error = outputError;
            return false;
        }
        return waitSucceeded;
    }
}
