#define UNICODE
#define _UNICODE
#include "kernel.h"
#include "console.h"
#include "filesystem.h"
#include "sysctl.h"
#include "instalator_tool.h"
#include "nano.h"
#include "script.h"
#include "network_monitor.h"
#include "jojo_paths.h"
#include "windows_process.h"
#include <fstream>
#include <functional>
#include <algorithm>
#include <cctype>
#include <ctime>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <conio.h>
#include <io.h>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>
#include <windows.h>
#include <tlhelp32.h>

namespace {
    class CoutRedirect {
    public:
        CoutRedirect() : old(std::cout.rdbuf(buffer.rdbuf())) {}
        ~CoutRedirect() {
            std::cout.flush();
            std::cout.rdbuf(old);
        }
        std::string str() const { return buffer.str(); }
    private:
        std::ostringstream buffer;
        std::streambuf* old;
    };

    class CinRedirect {
    public:
        explicit CinRedirect(std::istream& input)
            : old(std::cin.rdbuf()), oldState(std::cin.rdstate()) {
            std::cin.rdbuf(input.rdbuf());
            std::cin.clear();
        }
        ~CinRedirect() {
            std::cin.rdbuf(old);
            std::cin.clear(oldState);
        }
    private:
        std::streambuf* old;
        std::ios::iostate oldState;
    };

    std::string trim(const std::string& value) {
        const auto start = value.find_first_not_of(" \t\r\n");
        if (start == std::string::npos) return "";
        const auto end = value.find_last_not_of(" \t\r\n");
        return value.substr(start, end - start + 1);
    }

    std::string findExecutable(const std::string& name) {
        std::vector<char> buffer(32768);
        const DWORD length = SearchPathA(nullptr, name.c_str(), ".exe",
            static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
        if (length == 0 || length >= buffer.size()) return "";
        return std::string(buffer.data(), length);
    }

    std::string findPythonExecutable(const std::string& requested, bool& useLauncher,
        std::string& error) {
        useLauncher = false;
        char configuredPath[32768] = {};
        const DWORD configuredLength = GetEnvironmentVariableA(
            "JOJO_PYTHON", configuredPath, static_cast<DWORD>(sizeof(configuredPath)));
        if (configuredLength > 0 && configuredLength < sizeof(configuredPath)) {
            const std::filesystem::path configured(configuredPath);
            std::error_code pathError;
            if (configured.has_parent_path() || configured.is_absolute()) {
                if (std::filesystem::is_regular_file(configured, pathError) && !pathError) {
                    return configured.string();
                }
            } else {
                const std::string resolved = findExecutable(configured.string());
                if (!resolved.empty()) return resolved;
            }
            error = "JOJO_PYTHON does not point to a usable Python executable: " +
                std::string(configuredPath);
            return "";
        }

        std::string resolved = findExecutable(requested);
        if (!resolved.empty()) return resolved;

        char localAppData[32768] = {};
        const DWORD localAppDataLength = GetEnvironmentVariableA(
            "LOCALAPPDATA", localAppData, static_cast<DWORD>(sizeof(localAppData)));
        if (localAppDataLength > 0 && localAppDataLength < sizeof(localAppData)) {
            const auto alias = std::filesystem::path(localAppData) /
                "Microsoft" / "WindowsApps" / "python.exe";
            std::error_code pathError;
            if (std::filesystem::is_regular_file(alias, pathError) && !pathError) {
                return alias.string();
            }
        }

        resolved = findExecutable("py");
        if (!resolved.empty()) {
            useLauncher = true;
            return resolved;
        }

        error = "Python was not found. Install Python, add it to PATH, or set "
            "JOJO_PYTHON to the full path of python.exe.";
        return "";
    }

    std::string formatClock(long long seconds) {
        long long h = seconds / 3600;
        long long m = (seconds % 3600) / 60;
        long long s = seconds % 60;

        std::ostringstream out;
        out << std::setw(2) << std::setfill('0') << h << ":"
            << std::setw(2) << std::setfill('0') << m << ":"
            << std::setw(2) << std::setfill('0') << s;
        return out.str();
    }

    class SystemUptime {
    private:
        time_t programStart;
        time_t loginTime;
        bool loggedIn;

    public:
        SystemUptime()
            : programStart(time(nullptr)), loginTime(0), loggedIn(false) {}

        void onLogin() {
            loginTime = time(nullptr);
            loggedIn = true;
        }

        void onLogout() {
            loginTime = 0;
            loggedIn = false;
        }

        std::string systemUptime() const {
            long long s = static_cast<long long>(difftime(time(nullptr), programStart));
            return formatClock(s);
        }

        std::string sessionUptime() const {
            if (!loggedIn) return "00:00:00";
            long long s = static_cast<long long>(difftime(time(nullptr), loginTime));
            return formatClock(s);
        }
    
        time_t currentTime() const {
            return time(nullptr);
        }
    };

    // forward declaration: toLower is defined later in this translation unit
    std::string toLower(std::string input);

    namespace origin {
        bool multiplicationOverflows(long long left, long long right) {
            const auto minimum = std::numeric_limits<long long>::min();
            const auto maximum = std::numeric_limits<long long>::max();
            if (left > 0) {
                return right > 0 ? left > maximum / right : right < minimum / left;
            }
            if (left < 0) {
                return right > 0 ? left < minimum / right :
                    (right < 0 && left < maximum / right);
            }
            return false;
        }

        void echo(const Command& cmd) {
            if (cmd.args.empty() || cmd.args.size() > 2) {
                Console::errormsg("MISSING_ACTION", "Usage: echo <text> [count]");
                return;
            }
            int count = 1;
            if (cmd.args.size() == 2) {
                try {
                    size_t consumed = 0;
                    count = std::stoi(cmd.args[1], &consumed);
                    if (consumed != cmd.args[1].size() || count < 0 || count > 10000) {
                        throw std::out_of_range("count");
                    }
                } catch (const std::exception&) {
                    Console::errormsg("INVALID_TARGET", "ECHO: count must be an integer from 0 to 10000");
                    return;
                }
            }
            for (int index = 0; index < count; ++index) Console::println(cmd.args[0]);
        }

        void calc(const Command& cmd) {
            if (cmd.args.size() != 3) {
                Console::errormsg("MISSING_ACTION", "Usage: calc <integer> <+|-|*|/> <integer>");
                return;
            }
            try {
                size_t leftConsumed = 0;
                size_t rightConsumed = 0;
                const long long left = std::stoll(cmd.args[0], &leftConsumed);
                const long long right = std::stoll(cmd.args[2], &rightConsumed);
                if (leftConsumed != cmd.args[0].size() || rightConsumed != cmd.args[2].size()) {
                    Console::errormsg("INVALID_TARGET", "CALC: operands must be integers");
                    return;
                }
                long long result = 0;
                if (cmd.args[1] == "+") {
                    if ((right > 0 && left > std::numeric_limits<long long>::max() - right) ||
                        (right < 0 && left < std::numeric_limits<long long>::min() - right)) {
                        Console::errormsg("INVALID_TARGET", "CALC: integer overflow");
                        return;
                    }
                    result = left + right;
                } else if (cmd.args[1] == "-") {
                    if ((right < 0 && left > std::numeric_limits<long long>::max() + right) ||
                        (right > 0 && left < std::numeric_limits<long long>::min() + right)) {
                        Console::errormsg("INVALID_TARGET", "CALC: integer overflow");
                        return;
                    }
                    result = left - right;
                } else if (cmd.args[1] == "*") {
                    if (multiplicationOverflows(left, right)) {
                        Console::errormsg("INVALID_TARGET", "CALC: integer overflow");
                        return;
                    }
                    result = left * right;
                } else if (cmd.args[1] == "/") {
                    if (right == 0) {
                        Console::errormsg("INVALID_TARGET", "CALC: division by zero");
                        return;
                    }
                    if (left == std::numeric_limits<long long>::min() && right == -1) {
                        Console::errormsg("INVALID_TARGET", "CALC: integer overflow");
                        return;
                    }
                    result = left / right;
                } else {
                    Console::errormsg("INVALID_TARGET", "CALC: unsupported operator");
                    return;
                }
                Console::println("answer is " + std::to_string(result));
            } catch (const std::exception&) {
                Console::errormsg("INVALID_TARGET", "CALC: operands must be integers");
            }
        }
    }

    namespace logs{
        bool loggingAccess = true; // Set to true to enable logging, false to disable
        void log(const std::string& message) {
            if (loggingAccess) {
                try {
                        const auto logPath = JojoPaths::applicationDirectory() / "log" / "history.log";
                        std::filesystem::create_directories(logPath.parent_path());
                        std::ofstream logFile(logPath, std::ios::app);
                    if (logFile.is_open()) {
                        time_t now = time(nullptr);
                        char timeBuffer[20];
                        strftime(timeBuffer, sizeof(timeBuffer), "%Y-%m-%d %H:%M:%S", localtime(&now));
                        logFile << "[" << timeBuffer << "] " << message << "\n";
                    }
                } catch (...) {
                    // ignore logging errors
                }
            }
        }
        void logaccess(const Command& cmd) {
            if (cmd.args.empty()) {
                Console::errormsg("MISSING_ACTION", "Usage: logaccess <true|false>");
                return;
            }
            if (!g_kernel) return;
            if (!g_kernel->canAccessRootArea()) {
                Console::errormsg("ACCES_DENIED", "you don't have a permissions");
                return;
            }
            std::string v = toLower(cmd.args[0]);
            if (v == "true" || v == "1") loggingAccess = true;
            else if (v == "false" || v == "0") loggingAccess = false;
            else Console::errormsg("MISSING_ACTION", "Usage: logaccess <true|false>");
        }
    };

    std::string toLower(std::string input) {
        std::transform(input.begin(), input.end(), input.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return input;
    }

    bool endsWith(const std::string& value, const std::string& suffix) {
        if (suffix.size() > value.size()) {
            return false;
        }
        return std::equal(suffix.rbegin(), suffix.rend(), value.rbegin());
    }
}

// Global pointer to allow tools to interact with the running kernel
Kernel* g_kernel = nullptr;

    ULONGLONG fileTimeToULL(const FILETIME& ft) {
        ULARGE_INTEGER value;
        value.LowPart = ft.dwLowDateTime;
        value.HighPart = ft.dwHighDateTime;
        return value.QuadPart;
    }

    bool isProcessNameMatch(const std::string& inputName, const std::string& exeName) {
        std::string input = toLower(inputName);
        std::string exe = toLower(exeName);
        if (input == exe) {
            return true;
        }
        if (!endsWith(input, ".exe") && (input + ".exe") == exe) {
            return true;
        }
        return false;
    }

    bool queryProcessUptimeSeconds(const std::string& processName,
        long long& seconds,
        int& matchCount,
        std::string& matchedExe,
        std::string& error) {
        matchCount = 0;
        matchedExe.clear();

        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) {
            error = "snapshot_failed";
            return false;
        }

        PROCESSENTRY32 entry;
        entry.dwSize = sizeof(entry);

        ULONGLONG oldestCreate = 0;
        int readableMatches = 0;

        if (Process32First(snapshot, &entry)) {
            do {
                std::wstring exe = entry.szExeFile;
                char exeBuffer[260];
                WideCharToMultiByte(CP_ACP, 0, exe.c_str(), -1, exeBuffer, sizeof(exeBuffer), NULL, NULL);
                std::string exeName = exeBuffer;
                if (!isProcessNameMatch(processName, exeName)) {
                    continue;
                }

                matchCount++;
                HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
                if (!proc) {
                    continue;
                }

                FILETIME create;
                FILETIME exit;
                FILETIME kernel;
                FILETIME user;
                if (GetProcessTimes(proc, &create, &exit, &kernel, &user)) {
                    ULONGLONG createTicks = fileTimeToULL(create);
                    if (oldestCreate == 0 || createTicks < oldestCreate) {
                        oldestCreate = createTicks;
                        matchedExe = exeName;
                    }
                    readableMatches++;
                }
                CloseHandle(proc);
            } while (Process32Next(snapshot, &entry));
        }

        CloseHandle(snapshot);

        if (matchCount == 0) {
            error = "not_found";
            return false;
        }
        if (readableMatches == 0 || oldestCreate == 0) {
            error = "access_denied";
            return false;
        }

        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        ULONGLONG nowTicks = fileTimeToULL(now);
        seconds = static_cast<long long>((nowTicks - oldestCreate) / 10000000ULL);
        return true;
    }

    std::string cpuArchName(WORD arch) {
        switch (arch) {
        case PROCESSOR_ARCHITECTURE_AMD64:
            return "x64";
        case PROCESSOR_ARCHITECTURE_INTEL:
            return "x86";
        case PROCESSOR_ARCHITECTURE_ARM64:
            return "ARM64";
        default:
            return "unknown";
        }
    }

    double bytesToGiB(ULONGLONG bytes) {
        return static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    }

    std::string detectWindowsVersion() {
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll) {
            auto rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(
                GetProcAddress(ntdll, "RtlGetVersion"));
            if (rtlGetVersion) {
                OSVERSIONINFOW osInfo{};
                osInfo.dwOSVersionInfoSize = sizeof(osInfo);
                if (rtlGetVersion(&osInfo) == 0) {
                    std::ostringstream out;
                    out << "Windows "
                        << osInfo.dwMajorVersion << "."
                        << osInfo.dwMinorVersion
                        << " (build " << osInfo.dwBuildNumber << ")";
                    return out.str();
                }
            }
        }

        OSVERSIONINFOEXA fallback{};
        fallback.dwOSVersionInfoSize = sizeof(fallback);
        if (GetVersionExA(reinterpret_cast<OSVERSIONINFOA*>(&fallback))) {
            std::ostringstream out;
            out << "Windows "
                << fallback.dwMajorVersion << "."
                << fallback.dwMinorVersion
                << " (build " << fallback.dwBuildNumber << ")";
            return out.str();
        }

        return "Windows";
    }

Kernel::Kernel() : currentUser(nullptr), systemState(SystemState::LOGGED_OUT),
    moduleExecutionDepth(0), nextJobId(1), launchInBackground(false), pipelineInputActive(false),
    preserveRoot(false), restartRequested(false) {
    environment["SHELL"] = "jojo";
    environment["TERM"] = "jojo-console";
    environment["VERSION"] = kJojoVersion;
    if (const char* path = std::getenv("PATH")) environment["PATH"] = path;
    // attempt to load persisted users; fall back to defaults
    loadUsers();
    if (users.empty()) {
        if (!saveUsers()) {
            Console::errormsg("IO_ERROR", "Could not initialize the user database");
        }
        const auto historyPath = JojoPaths::applicationDirectory() / "data" / "log" / "commands.log";
        std::ifstream historyInput(historyPath);
        std::string historyLine;
        while (std::getline(historyInput, historyLine)) commandHistory.push_back(historyLine);
        if (commandHistory.size() > 1000) {
            commandHistory.erase(commandHistory.begin(),
                commandHistory.begin() + static_cast<std::ptrdiff_t>(commandHistory.size() - 1000));
        }
    }
    createStartupUsers();

    fileSystem = std::make_unique<FileSystem>(this);
    initCommands();
}

Kernel::~Kernel() {
    for (auto& job : backgroundJobs) {
        if (job.child.process && !job.completed) {
            TerminateProcess(job.child.process, 1);
            WaitForSingleObject(job.child.process, INFINITE);
        }
        if (job.outputReader.joinable()) job.outputReader.join();
        WindowsProcess::close(job.child);
    }
}
Sysctl sysctl;
InstalatorTool instl;
SystemUptime uptime;
NetworkMonitor networkMonitor;

static std::string packageManifestName(const std::filesystem::path& packagePath) {
    std::ifstream input(packagePath);
    if (!input) return {};
    std::string line;
    while (std::getline(input, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || line[first] == '#') continue;
        const auto last = line.find_last_not_of(" \t\r\n");
        line = line.substr(first, last - first + 1);
        if (line.rfind("module ", 0) == 0) return toLower(trim(line.substr(7)));
    }
    return {};
}

std::vector<std::string> Kernel::installedPackageNames() const {
    std::vector<std::string> names;
    std::set<std::string> seen;
    const std::vector<std::filesystem::path> candidates = {
        JojoPaths::installedModulesDirectory() / "installed_packages.txt",
        JojoPaths::installedModulesDirectory() / "installed_modules.txt"
    };
    for (const auto& candidate : candidates) {
        std::ifstream input(candidate);
        if (!input) continue;
        std::string line;
        while (std::getline(input, line)) {
            const auto trimmed = trim(line);
            if (trimmed.empty() || trimmed[0] == '#') continue;
            const std::string lowered = toLower(trimmed);
            if (seen.insert(lowered).second) names.push_back(lowered);
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

bool Kernel::isModuleLoaded(const std::string& name) const {
    return modules.count(toLower(name)) != 0;
}

bool Kernel::unloadModulePublic(const std::string& name) {
    return unloadModulePackage(name);
}

std::string Kernel::hashPassword(const std::string& password) {
    return std::to_string(std::hash<std::string>{}(password));
}

void Kernel::boot() {
    Console::titlebar("");
    if (fileSystem) {
        fileSystem->syncToPermissions();
    }
    SYSTEM_INFO sysInfo;
    GetNativeSystemInfo(&sysInfo);
    logs::log("System booted. Version: " + std::string(kJojoVersion) + ", Windows: " + detectWindowsVersion() + ", Arch: " + cpuArchName(sysInfo.wProcessorArchitecture));
    const auto packageDirectory = JojoPaths::installedPackageRepositoryDirectory();
    const auto installedNames = installedPackageNames();
    const auto installedSet = std::set<std::string>(installedNames.begin(), installedNames.end());
    try {
        std::filesystem::create_directories(packageDirectory);
        const auto legacyPackageDirectory = JojoPaths::modulesDirectory() / "package_repo";
        if (std::filesystem::exists(legacyPackageDirectory)) {
            std::vector<std::filesystem::path> legacyPackages;
            for (const auto& entry : std::filesystem::directory_iterator(legacyPackageDirectory)) {
                if (entry.is_regular_file() && entry.path().extension() == ".pkg") {
                    legacyPackages.push_back(entry.path());
                }
            }
            std::sort(legacyPackages.begin(), legacyPackages.end());
            std::set<std::string> migratedNames;
            for (const auto& packageFile : legacyPackages) {
                const std::string manifestName = packageManifestName(packageFile);
                if (manifestName.empty() || installedSet.count(manifestName) == 0 ||
                    !migratedNames.insert(manifestName).second) {
                    continue;
                }
                const auto destination = packageDirectory / packageFile.filename();
                if (std::filesystem::exists(destination)) continue;
                std::error_code migrationError;
                std::filesystem::rename(packageFile, destination, migrationError);
                if (migrationError) {
                    logs::log("Could not migrate installed module '" + manifestName + "': " +
                        migrationError.message());
                    Console::errormsg("MODULE_ERROR", "Could not migrate installed module '" +
                        manifestName + "': " + migrationError.message());
                }
            }
        }
        std::vector<std::filesystem::path> packageFiles;
        for (const auto& entry : std::filesystem::directory_iterator(packageDirectory)) {
            if (entry.is_symlink()) continue;
            if (entry.is_regular_file() && entry.path().extension() == ".pkg") {
                packageFiles.push_back(entry.path());
            } else if (entry.is_directory()) {
                const auto manifest = entry.path() / "module.pkg";
                if (!std::filesystem::is_symlink(manifest) &&
                    std::filesystem::is_regular_file(manifest) &&
                    toLower(entry.path().filename().string()) == packageManifestName(manifest)) {
                    packageFiles.push_back(manifest);
                }
            }
        }
        std::sort(packageFiles.begin(), packageFiles.end());
        for (const auto& packageFile : packageFiles) {
            const std::string manifestName = packageManifestName(packageFile);
            const bool enabledByList = !manifestName.empty() && installedSet.count(manifestName) != 0;
            if (enabledByList && modules.count(manifestName) == 0) {
                if (!loadModulePackage(packageFile.string())) {
                    logs::log("Installed module failed to load: " + packageFile.string());
                }
            }
        }
    } catch (const std::filesystem::filesystem_error& error) {
        logs::log("Module scan failed during boot: " + std::string(error.what()));
        Console::errormsg("MODULE_ERROR", "Could not scan installed modules: " + std::string(error.what()));
    }
}

bool Kernel::loadModulePackage(const std::string& packagePath) {
    std::ifstream input(packagePath);
    if (!input) return false;

    struct ModuleCommandDefinition {
        std::string name;
        std::string description;
        std::vector<std::string> body;
        std::string executable;
        std::string script;
    };
    std::string moduleName;
    std::string moduleVersion = "1.0.0";
    std::string moduleDescription;
    std::vector<ModuleCommandDefinition> moduleCommands;
    ModuleCommandDefinition* currentCommand = nullptr;
    std::string line;
    while (std::getline(input, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || line[first] == '#') continue;
        const auto last = line.find_last_not_of(" \t\r\n");
        line = line.substr(first, last - first + 1);
        if (line.rfind("module ", 0) == 0) {
            moduleName = trim(line.substr(7));
            currentCommand = nullptr;
            continue;
        }
        if (line.rfind("version ", 0) == 0) {
            moduleVersion = trim(line.substr(8));
            currentCommand = nullptr;
            continue;
        }
        if (line.rfind("description ", 0) == 0) {
            moduleDescription = trim(line.substr(12));
            currentCommand = nullptr;
            continue;
        }
        if (line.rfind("exec ", 0) == 0) {
            const Command definition = parseCommand(line);
            if (definition.args.size() < 2 || definition.args.size() > 3) return false;
            ModuleCommandDefinition command;
            command.name = definition.args[0];
            command.executable = definition.args[1];
            if (definition.args.size() == 3) command.script = definition.args[2];
            command.description = "Run " + command.executable +
                (command.script.empty() ? "" : " " + command.script);
            moduleCommands.push_back(std::move(command));
            currentCommand = nullptr;
            continue;
        }
        if (line.rfind("builtin ", 0) == 0) {
            currentCommand = nullptr;
            continue;
        }
        if (line.rfind("provides ", 0) == 0) {
            currentCommand = nullptr;
            continue;
        }
        if (line.rfind("command ", 0) == 0) {
            std::string definition = line.substr(8);
            const auto separator = definition.find_first_of(" \t");
            ModuleCommandDefinition command;
            command.name = definition.substr(0, separator);
            if (separator != std::string::npos) {
                const auto descriptionStart = definition.find_first_not_of(" \t", separator);
                if (descriptionStart != std::string::npos) command.description = definition.substr(descriptionStart);
            }
            moduleCommands.push_back(std::move(command));
            currentCommand = &moduleCommands.back();
            continue;
        }
        if (line == "end") {
            currentCommand = nullptr;
            continue;
        }
        if (currentCommand) {
            if (line.rfind("run ", 0) == 0) line = line.substr(4);
            currentCommand->body.push_back(line);
            continue;
        }
        logs::log("Module manifest has an unknown directive: " + line);
    }

    moduleName = toLower(moduleName);
    if (moduleName.empty() || moduleCommands.empty() || modules.count(moduleName) != 0 ||
        !std::isalnum(static_cast<unsigned char>(moduleName.front())) ||
        !std::all_of(moduleName.begin(), moduleName.end(), [](unsigned char character) {
            return std::isalnum(character) || character == '.' || character == '_' || character == '-';
        })) return false;

    const std::filesystem::path moduleDirectory =
        std::filesystem::weakly_canonical(std::filesystem::path(packagePath).parent_path());
    auto resolveModuleFile = [&moduleDirectory](const std::string& relative,
        std::filesystem::path& resolved) {
        if (relative.empty()) return false;
        const std::filesystem::path relativePath(relative);
        if (relativePath.is_absolute() || relativePath.has_root_name()) return false;
        for (const auto& component : relativePath) {
            if (component == "..") return false;
        }
        resolved = std::filesystem::weakly_canonical(moduleDirectory / relativePath);
        const std::filesystem::path within = resolved.lexically_relative(moduleDirectory);
        if (within.empty() || within.is_absolute() || *within.begin() == "..") return false;
        return std::filesystem::is_regular_file(resolved);
    };
    for (const auto& command : moduleCommands) {
        if (command.executable.empty()) continue;
        const std::filesystem::path executablePath(command.executable);
        const std::string executableExtension = toLower(executablePath.extension().string());
        const bool executableIsPath = executablePath.has_parent_path() ||
            executablePath.is_absolute() || executableExtension == ".exe";
        if (executableIsPath) {
            std::filesystem::path resolved;
            if (!resolveModuleFile(command.executable, resolved)) return false;
        } else if (command.executable.find_first_of("/\\:") != std::string::npos) {
            return false;
        }
        if (!command.script.empty()) {
            std::filesystem::path resolved;
            if (!resolveModuleFile(command.script, resolved)) return false;
        }
    }

    std::unordered_map<std::string, bool> seenCommands;
    for (const auto& command : moduleCommands) {
        const std::string commandName = toLower(command.name);
        if (commandName.empty() || !seenCommands.emplace(commandName, true).second) return false;
        if (!std::all_of(commandName.begin(), commandName.end(), [](unsigned char character) {
            return std::isalnum(character) || character == '_' || character == '-';
        })) return false;
        const auto existing = commands.find(commandName);
        if (existing != commands.end() &&
            !(moduleName == "network-monitor" && existing->second.moduleName == moduleName)) {
            logs::log("Module '" + moduleName + "' rejected because command '" + commandName + "' is already registered.");
            return false;
        }
    }

    if (moduleName == "network-monitor") registerNetworkMonitor();
    ModuleInfo info{moduleName, moduleVersion, packagePath, {}};
    for (const auto& command : moduleCommands) {
        const std::string commandName = toLower(command.name);
        const std::string description = command.description;
        const std::vector<std::string> body = command.body;
        const std::string executable = command.executable;
        const std::string scriptPath = command.script;
        const std::string moduleDirectoryString = moduleDirectory.string();
        if (commands.find(commandName) == commands.end()) {
            addCommand(commandName, [this, moduleName, description, body, executable,
                scriptPath, moduleDirectoryString](const Command& commandArgs) {
                if (!executable.empty()) {
                    runModuleProcess(moduleName, moduleDirectoryString, executable, scriptPath,
                        commandArgs.args);
                    return;
                }
                if (body.empty()) {
                    Console::println("\033[1;32m[" + moduleName + "]\033[0m " + description);
                    return;
                }
                if (moduleExecutionDepth >= 16) {
                    Console::errormsg("MODULE_ERROR", "Maximum nested module call depth reached");
                    return;
                }
                struct InvocationGuard {
                    std::unordered_map<std::string, std::string>& environment;
                    unsigned int& depth;
                    std::unordered_map<std::string, std::string> previousEnvironment;
                    ~InvocationGuard() {
                        environment = std::move(previousEnvironment);
                        --depth;
                    }
                };
                auto savedEnvironment = environment;
                environment["MODULE_NAME"] = moduleName;
                environment["MODULE_ARGC"] = std::to_string(commandArgs.args.size());
                for (size_t index = 0; index < commandArgs.args.size(); ++index) {
                    environment["MODULE_ARG_" + std::to_string(index + 1)] = commandArgs.args[index];
                }
                std::ostringstream source;
                for (const auto& scriptLine : body) source << scriptLine << '\n';
                ++moduleExecutionDepth;
                InvocationGuard guard{environment, moduleExecutionDepth, std::move(savedEnvironment)};
                ScriptEngine script([this](const std::string& scriptLine) {
                    return executeLine(scriptLine);
                });
                std::string error;
                try {
                    if (!script.run(source.str(), error)) {
                        Console::errormsg("MODULE_ERROR", moduleName + ": " + error);
                    }
                } catch (const std::exception& exception) {
                    Console::errormsg("MODULE_ERROR", moduleName + ": " + exception.what());
                }
            }, SystemState::GUEST, false, moduleName, !executable.empty());
        }
        info.commandNames.push_back(commandName);
        manualPages[commandName] = description;
    }
    modules.emplace(moduleName, std::move(info));
    logs::log("Module '" + moduleName + "' loaded (" + moduleVersion + "): " + moduleDescription);
    Console::println("\033[1;32mModule loaded: " + moduleName + " @ " + moduleVersion + "\033[0m");
    return true;
}

void Kernel::registerNetworkMonitor() {
    networkMonitor.registerCommands(this);
}

void Kernel::initCommands() {
    commands.clear();
    modules.clear();
    manualPages.clear();
    externalModuleCommands.clear();
    // core commands
    addCommand("login", [this](const Command& cmd) { cmdLogin(cmd); }, SystemState::LOGGED_OUT);
    addCommand("logout", [this](const Command& cmd) { cmdLogout(cmd); }, SystemState::GUEST);
    addCommand("help", [this](const Command& cmd) { cmdHelp(cmd); }, SystemState::LOGGED_OUT);
    addCommand("echo", origin::echo, SystemState::LOGGED_OUT);
    addCommand("calc", origin::calc, SystemState::LOGGED_OUT);
    addCommand("whoiam", [this](const Command& cmd) { cmdWhoiam(cmd); }, SystemState::GUEST);
    addCommand("passwd", [this](const Command& cmd) { cmdPasswd(cmd); }, SystemState::GUEST);
    addCommand("read", [this](const Command& cmd) { cmdRead(cmd); }, SystemState::GUEST);
    addCommand("cat", [this](const Command& cmd) { cmdRead(cmd); }, SystemState::GUEST);
    addCommand("write", [this](const Command& cmd) { cmdWrite(cmd); }, SystemState::GUEST);
    addCommand("append", [this](const Command& cmd) { cmdAppend(cmd); }, SystemState::GUEST);
    addCommand("nano", [this](const Command& cmd) { cmdNano(cmd); }, SystemState::GUEST);
    addCommand("root", [this](const Command& cmd) { cmdRoot(cmd); }, SystemState::ADMIN);
    addCommand("ps", [this](const Command& cmd) { cmdProcesses(cmd); }, SystemState::GUEST);
    addCommand("processes", [this](const Command& cmd) { cmdProcesses(cmd); }, SystemState::GUEST);
    addCommand("time", [this](const Command& cmd) { timeof(cmd); }, SystemState::GUEST);
    addCommand("jojo", [this](const Command& cmd) { cmdJojo(cmd); }, SystemState::LOGGED_OUT);
    addCommand("procctl", [this](const Command& cmd) { cmdProcctl(cmd); }, SystemState::GUEST, true);
    addCommand("logaccess", [this](const Command& cmd) {logs::logaccess(cmd);}, SystemState::GUEST, true);
    addCommand("user", [this](const Command& cmd) { cmdUser(cmd); }, SystemState::GUEST);
    addCommand("env", [this](const Command& cmd) { cmdEnv(cmd); }, SystemState::GUEST);
    addCommand("export", [this](const Command& cmd) { cmdExport(cmd); }, SystemState::GUEST);
    addCommand("unset", [this](const Command& cmd) { cmdUnset(cmd); }, SystemState::GUEST);
    addCommand("rpl", [this](const Command& cmd) { cmdModules(cmd); }, SystemState::GUEST);
    addCommand("modules", [this](const Command& cmd) { cmdModules(cmd); }, SystemState::GUEST);
    addCommand("module", [this](const Command& cmd) { cmdModule(cmd); }, SystemState::GUEST);
    addCommand("grep", [this](const Command& cmd) { cmdGrep(cmd); }, SystemState::GUEST);
    addCommand("history", [this](const Command& cmd) { cmdHistory(cmd); }, SystemState::LOGGED_OUT);
    addCommand("jobs", [this](const Command& cmd) { cmdJobs(cmd); }, SystemState::GUEST);
    addCommand("kill", [this](const Command& cmd) { cmdKill(cmd); }, SystemState::GUEST);
    addCommand("man", [this](const Command& cmd) { cmdMan(cmd); }, SystemState::LOGGED_OUT);

    manualPages = {
        {"login", "login <username> <password> - Start a JOJO session."},
        {"logout", "logout - End the current JOJO session."},
        {"help", "help [-e] - List commands and common error codes."},
        {"echo", "echo <text> [count] - Print text; output can be piped or redirected."},
        {"calc", "calc <integer> <+|-|*|/> <integer> - Evaluate an integer expression."},
        {"read", "read <file> - Read a file inside the active virtual filesystem boundary."},
        {"write", "write <file> <text...> - Write a file inside the active virtual filesystem boundary."},
        {"append", "append <file> <text...> - Append text inside the active virtual filesystem boundary."},
        {"ls", "ls - List the current virtual directory."},
        {"cd", "cd <directory> - Change the virtual working directory."},
        {"ps", "ps - List Windows processes."},
        {"grep", "grep [-i] <text> - Print input lines containing text; use after a pipe."},
        {"history", "history - Show saved command history."},
        {"jobs", "jobs - List background external module processes."},
        {"kill", "kill <job-id> - Terminate a background external module process."},
        {"man", "man <command> - Show help for one command."},
        {"install", "install <name|#index> - Install a repository module (root/admin only)."},
        {"uninstall", "uninstall <name> - Unload and remove a module (root/admin only)."},
        {"rpl", "rpl [-l|-i <name>|-load <file>|-unload <name>] - Repository Packages Loader."},
        {"modules", "Legacy alias for rpl -l."},
        {"module", "Legacy alias for rpl -i/-load/-unload."},
        {"user", "user <add|remove|list> [username] - Manage users (root/admin only)."},
        {"passwd", "passwd <new-password> - Change the current user's password."},
        {"whoiam", "whoiam - Show the current user."},
        {"env", "env - Show environment variables."},
        {"export", "export <name>=<value> - Set an environment variable."},
        {"unset", "unset <name> - Remove an environment variable."},
        {"time", "time - Show system uptime and time since last boot."},
        {"root", "root <password> - Switch to root user (admin only)."},
        {"procctl", "procctl <pid> <priority|suspend|resume|terminate> - Control a Windows process (admin only)."},
        {"logaccess", "logaccess <true|false> - Enable or disable command logging (admin only)."}
    };

    // let modules register their own commands
    if (fileSystem) fileSystem->registerCommands(this);
    // sysctl and instalator are global module objects
    sysctl.sysctl_init();
    // actual module registration
    instl.registerCommands(this);
    sysctl.registerCommands(this);
}

Command Kernel::parseCommand(const std::string& input) {
    Command cmd;
    std::vector<std::string> tokens;
    std::string current;
    bool inQuotes = false;
    char quoteChar = 0;
    for (size_t i = 0; i < input.size(); ++i) {
        const char ch = input[i];
        if (ch == '\\' && i + 1 < input.size() &&
            (input[i + 1] == '"' || input[i + 1] == '\'' || input[i + 1] == '\\')) {
            current.push_back(input[++i]);
            continue;
        }

        if (inQuotes) {
            if (ch == quoteChar) {
                inQuotes = false;
                quoteChar = 0;
                tokens.push_back(current);
                current.clear();
            } else {
                current.push_back(ch);
            }
            continue;
        }

        if (ch == '"' || ch == '\'') {
            inQuotes = true;
            quoteChar = ch;
            continue;
        }

        if (std::isspace(static_cast<unsigned char>(ch))) {
            if (!current.empty()) {
                tokens.push_back(current);
                current.clear();
            }
            continue;
        }

        current.push_back(ch);
    }

    if (!current.empty()) {
        tokens.push_back(current);
    }

    if (!tokens.empty()) {
        cmd.name = toLower(tokens[0]);
        cmd.args.assign(tokens.begin() + 1, tokens.end());
    }

    return cmd;
}

std::string Kernel::expandEnvironment(const std::string& input) const {
    std::string expanded;
    for (size_t index = 0; index < input.size();) {
        if (input[index] != '$') {
            expanded += input[index++];
            continue;
        }
        size_t start = index + 1;
        size_t end = start;
        bool braced = start < input.size() && input[start] == '{';
        if (braced) {
            start++;
            end = input.find('}', start);
            if (end == std::string::npos) { expanded += input[index++]; continue; }
        } else {
            while (end < input.size() && (std::isalnum(static_cast<unsigned char>(input[end])) || input[end] == '_')) ++end;
        }
        const auto found = environment.find(input.substr(start, end - start));
        if (found != environment.end()) expanded += found->second;
        index = braced ? end + 1 : end;
    }
    return expanded;
}

bool Kernel::userExists(const std::string& login) const { //check if user with given name exists
    return std::any_of(users.begin(), users.end(),
        [&](const User& u) { return u.username == login; });
}

void Kernel::run() { //main loop of the kernel
    std::string input;
    while (true) {
        const std::string prompt = Console::buildPrompt("", systemState, currentUser);
        if (!readInteractiveLine(prompt, input)) break;
        if (!input.empty()) {
            Command entered = parseCommand(input);
            const std::string historyEntry = entered.name == "login" ?
                "login <credentials redacted>" : input;
            commandHistory.push_back(historyEntry);
            if (commandHistory.size() > 1000) commandHistory.erase(commandHistory.begin());
            const auto historyPath = JojoPaths::applicationDirectory() / "data" / "log" / "commands.log";
            std::error_code directoryError;
            std::filesystem::create_directories(historyPath.parent_path(), directoryError);
            if (directoryError) {
                Console::errormsg("IO_ERROR", "Could not create command-history directory: " +
                    directoryError.message());
            } else {
                std::ofstream historyOutput(historyPath, std::ios::trunc);
                if (!historyOutput) {
                    Console::errormsg("IO_ERROR", "Could not save command history.");
                } else {
                    for (const auto& entry : commandHistory) historyOutput << entry << "\n";
                    if (!historyOutput) Console::errormsg("IO_ERROR", "Could not save command history.");
                }
            }
        }
        if (input == "exit") break;
        if (input.empty()) continue;
        executeLine(input);
        if (restartRequested) break;
    }
}

bool Kernel::readInteractiveLine(const std::string& prompt, std::string& input) {
    if (_isatty(_fileno(stdin)) == 0) {
        std::cout << prompt;
        return static_cast<bool>(std::getline(std::cin, input));
    }

    std::cout << prompt;
    input.clear();
    std::size_t historyPosition = commandHistory.size();
    const std::string editablePrompt = prompt;
    while (true) {
        const int key = _getch();
        if (key == 13) {
            std::cout << "\n";
            return true;
        }
        if (key == 26) {
            std::cout << "\n";
            return false;
        }
        if (key == 3) {
            std::cout << "^C\n";
            input.clear();
            return true;
        }
        if (key == 0 || key == 224) {
            const int navigation = _getch();
            if (navigation == 72 && historyPosition > 0) {
                --historyPosition;
                input = commandHistory[historyPosition];
            } else if (navigation == 80 && historyPosition < commandHistory.size()) {
                ++historyPosition;
                input = historyPosition == commandHistory.size() ? "" : commandHistory[historyPosition];
            } else {
                continue;
            }
            std::cout << "\r" << editablePrompt << input << "  ";
            std::cout << "\r" << editablePrompt << input;
            continue;
        }
        if (key == 8) {
            if (!input.empty()) {
                input.pop_back();
                std::cout << "\b \b";
            }
            continue;
        }
        if (key == 9 && input.find_first_of(" \t") == std::string::npos) {
            std::vector<std::string> matches;
            for (const auto& command : commands) {
                if (command.first.rfind(toLower(input), 0) == 0) matches.push_back(command.first);
            }
            std::sort(matches.begin(), matches.end());
            if (!matches.empty()) {
                std::string completion = matches.front();
                for (const auto& match : matches) {
                    std::size_t index = 0;
                    while (index < completion.size() && index < match.size() &&
                        completion[index] == match[index]) ++index;
                    completion.resize(index);
                }
                if (completion.size() > input.size()) {
                    const std::string extension = completion.substr(input.size());
                    input += extension;
                    if (matches.size() == 1) input += " ";
                    std::cout << extension;
                    if (matches.size() == 1) std::cout << " ";
                } else {
                    std::cout << "\n";
                    for (const auto& match : matches) std::cout << match << "  ";
                    std::cout << "\n" << editablePrompt << input;
                }
            }
            continue;
        }
        if (key >= 32 && key <= 126) {
            input.push_back(static_cast<char>(key));
            std::cout << static_cast<char>(key);
        }
    }
}

bool Kernel::readPassword(const std::string& prompt, std::string& input) {
    std::cout << prompt;
    input.clear();
    if (_isatty(_fileno(stdin)) == 0) {
        return static_cast<bool>(std::getline(std::cin, input));
    }
    while (true) {
        const int key = _getch();
        if (key == 13) {
            std::cout << "\n";
            return true;
        }
        if (key == 26 || key == 3) {
            std::cout << "\n";
            input.clear();
            return false;
        }
        if (key == 8) {
            if (!input.empty()) input.pop_back();
        } else if (key >= 32 && key <= 126) {
            input.push_back(static_cast<char>(key));
        }
    }
}

bool Kernel::executeLine(const std::string& input) {
    const std::string expandedInput = expandEnvironment(input);
    std::vector<std::pair<std::string, std::string>> parts;
    size_t start = 0;
    bool inQuotes = false;
    char quote = 0;
    for (size_t index = 0; index < expandedInput.size(); ++index) {
        const char character = expandedInput[index];
        if ((character == '"' || character == '\'') && (index == 0 || expandedInput[index - 1] != '\\')) {
            if (inQuotes && character == quote) inQuotes = false;
            else if (!inQuotes) { inQuotes = true; quote = character; }
        }
        if (inQuotes) continue;
        if (index + 1 < expandedInput.size() &&
            ((expandedInput[index] == '&' && expandedInput[index + 1] == '&') ||
             (expandedInput[index] == '|' && expandedInput[index + 1] == '|'))) {
            parts.emplace_back(expandedInput.substr(start, index - start), expandedInput.substr(index, 2));
            start = index + 2;
            ++index;
        } else if (expandedInput[index] == '&' || expandedInput[index] == '|') {
            parts.emplace_back(expandedInput.substr(start, index - start),
                std::string(1, expandedInput[index]));
            start = index + 1;
        }
    }
    parts.emplace_back(expandedInput.substr(start), "");

    bool result = false;
    bool shouldRun = true;
    for (size_t partIndex = 0; partIndex < parts.size(); ++partIndex) {
        std::vector<std::string> pipeline;
        pipeline.push_back(parts[partIndex].first);
        while (parts[partIndex].second == "|" && partIndex + 1 < parts.size()) {
            ++partIndex;
            pipeline.push_back(parts[partIndex].first);
        }
        const std::string connector = parts[partIndex].second;
        const bool background = connector == "&";
        if (shouldRun) {
            if (background && pipeline.size() != 1) {
                Console::errormsg("INVALID_TARGET", "Background jobs cannot contain a pipeline.");
                result = false;
            } else {
                bool pipelineSucceeded = true;
                std::string pipelineInput;
                for (size_t commandIndex = 0; commandIndex < pipeline.size(); ++commandIndex) {
                    Command command = parseCommand(pipeline[commandIndex]);
                    std::string outputPath;
                    std::vector<std::string> cleanArgs;
                    bool redirectionValid = true;
                    bool hasRedirection = false;
                    for (size_t index = 0; index < command.args.size(); ++index) {
                        if (command.args[index] == "-to") {
                            if (hasRedirection || index + 1 >= command.args.size() ||
                                command.args[index + 1].empty()) {
                                redirectionValid = false;
                            } else {
                                hasRedirection = true;
                                outputPath = command.args[++index];
                            }
                        } else {
                            cleanArgs.push_back(command.args[index]);
                        }
                    }
                    command.args = std::move(cleanArgs);
                    const bool redirectInPipeline = hasRedirection &&
                        commandIndex + 1 < pipeline.size();
                    const bool redirectAccessDenied = hasRedirection &&
                        systemState == SystemState::LOGGED_OUT;
                    const bool captureOutput = commandIndex + 1 < pipeline.size() ||
                        (hasRedirection && !redirectAccessDenied);
                    const int errorsBefore = Console::errorCount();
                    std::string captured;
                    {
                        std::unique_ptr<CoutRedirect> redirect;
                        if (captureOutput) redirect = std::make_unique<CoutRedirect>();
                        std::unique_ptr<std::istringstream> inputStream;
                        std::unique_ptr<CinRedirect> inputRedirect;
                        if (commandIndex > 0) {
                            inputStream = std::make_unique<std::istringstream>(pipelineInput);
                            inputRedirect = std::make_unique<CinRedirect>(*inputStream);
                        }
                        pipelineInputActive = commandIndex > 0;
                        const auto found = commands.find(command.name);
                        if (!redirectionValid) {
                            Console::errormsg("MISSING_ACTION", "Usage: <command> -to <file>");
                        } else if (redirectInPipeline) {
                            Console::errormsg("INVALID_TARGET",
                                "Output redirection is only supported on the final command in a pipeline.");
                        } else if (command.name.empty()) {
                            Console::errormsg("MISSING_ACTION", "Command is empty.");
                        } else if (found == commands.end()) {
                            Console::errormsg("UNKNOWN_COMMAND", "Type 'help' for available commands.");
                        } else if (background && (!found->second.externalProcess || hasRedirection)) {
                            Console::errormsg("INVALID_TARGET",
                                "Background jobs are supported for external module commands without -to.");
                        } else if (redirectAccessDenied) {
                            Console::errormsg("ACCES_DENIED", "Output redirection requires an active login.");
                        } else if (!authorizeCommand(found->second)) {
                            // The authorization helper reports the denial.
                        } else {
                            const bool previousBackground = launchInBackground;
                            launchInBackground = background;
                            try {
                                handleCommand(command);
                            } catch (const std::exception& exception) {
                                Console::errormsg("INTERNAL", exception.what());
                            }
                            launchInBackground = previousBackground;
                        }
                        if (redirect) captured = redirect->str();
                        pipelineInputActive = false;
                    }
                    if (Console::errorCount() != errorsBefore) {
                        pipelineSucceeded = false;
                        if (captureOutput) {
                            std::cout.write(captured.data(), static_cast<std::streamsize>(captured.size()));
                        }
                        break;
                    }
                    if (commandIndex + 1 < pipeline.size()) {
                        pipelineInput = std::move(captured);
                    } else if (hasRedirection && !redirectAccessDenied) {
                        std::string error;
                        if (!fileSystem->saveText(outputPath, captured, error)) {
                            Console::errormsg("IO_ERROR", error);
                        }
                    }
                    if (Console::errorCount() != errorsBefore) pipelineSucceeded = false;
                }
                result = pipelineSucceeded;
            }
        }
        if (connector == "&&") shouldRun = result;
        else if (connector == "||") shouldRun = !result;
        else shouldRun = true;
    }
    return result;
}

bool Kernel::login(const std::string& username, const std::string& password) { //attempt to login with given credentials
    std::string hashed = hashPassword(password);

    for (auto& user : users) {
        if (user.username == username && user.passwordHash == hashed) {
            currentUser = &user;
            if (user.isAdmin) {
                systemState = SystemState::ADMIN;
            } else if (toLower(user.username) == "guest") {
                systemState = SystemState::GUEST;
            } else if (user.hasRoot) {
                systemState = SystemState::ROOT;
            } else {
                systemState = SystemState::USER;
            }

            if (fileSystem) {
                fileSystem->syncToPermissions();
            }

            Console::clear();
            Console::titlebar("");
            Console::colortxt("Login successful. Welcome, ", "green");
            if (systemState == SystemState::ADMIN) {
                Console::colortxt(username, "red");
            } else if (isRootUser()) {
                Console::colortxt(username, "yellow");
            } else if (systemState == SystemState::GUEST) {
                Console::colortxt(username, "cyan");
            } else {
                Console::colortxt(username, "green");
            }
            if (isRootUser()) {
                Console::print(" (root)");
            }
            Console::println("");
            uptime.onLogin();
            loadConfigForUser(username);
            return true;
        }
    }

    Console::errormsg("NO_MEMBER_FOUND", "Invalid username or password.");
    logs::log("A failed login attempt for user '" + username + "'.");
    return false;
}

void Kernel::handleCommand(const Command& cmd) { //handle incoming commands
    if (cmd.name.empty()) {
        return;
    }
    auto it = commands.find(cmd.name);
    if (it == commands.end()) {
        Console::errormsg("UNKNOWN_COMMAND", "Type 'help' for available commands.");
        return;
    }

    if (!authorizeCommand(it->second)) return;
    it->second.handler(cmd);
}

void Kernel::addCommand(const std::string& name, std::function<void(const Command&)> handler, //
                       SystemState minState, bool requireRoot, const std::string& moduleName,
                       bool externalProcess) {
    const std::string commandName = toLower(name);
    CommandEntry entry{std::move(handler), minState, requireRoot, moduleName, externalProcess};
    const auto inserted = commands.emplace(commandName, std::move(entry));
    if (!inserted.second) {
        logs::log("Command registration rejected because '" + toLower(name) + "' is already registered.");
    } else if (externalProcess) {
        externalModuleCommands.insert(commandName);
    }
}

bool Kernel::authorizeCommand(const CommandEntry& entry) const {
    if (entry.requireRoot && !canAccessRootArea()) {
        Console::errormsg("ACCES_DENIED", "Please login with a user with root/admin rights.");
        return false;
    }
    if (static_cast<int>(systemState) < static_cast<int>(entry.minState)) {
        Console::errormsg("MISSING_ACTION", "Please login first.");
        return false;
    }
    return true;
}

void Kernel::cmdLogin(const Command& cmd) { //handle login command
    if (systemState != SystemState::LOGGED_OUT) {
        Console::errormsg("MISSING_ACTION", "Use 'logout' first.");
        return;
    }

    std::string username;
    std::string password;

    if (!cmd.args.empty()) {
        username = cmd.args[0];
    } else if (!readInteractiveLine("Username: ", username) || trim(username).empty()) {
        Console::errormsg("MISSING_ACTION", "Login canceled.");
        return;
    }

    if (cmd.args.size() >= 2) {
        password = cmd.args[1];
    } else if (!readPassword("Password: ", password) || password.empty()) {
        Console::errormsg("MISSING_ACTION", "Login canceled.");
        return;
    }

    if (login(username, password)) {
        logs::log("User '" + currentUsername() + "' logged in.");
    }
}

void Kernel::cmdLogout(const Command& cmd) { //handle logout command
    (void)cmd;
    if (systemState == SystemState::LOGGED_OUT) {
        Console::errormsg("MISSING_ACTION", "Not logged in.");
        return;
    }

    const std::string loggedOutUser = currentUsername();
    currentUser = nullptr;
    systemState = SystemState::LOGGED_OUT;
    uptime.onLogout();
    if (fileSystem) {
        fileSystem->syncToPermissions();
    }

    logs::log("User '" + loggedOutUser + "' logged out.");
    Console::clear();
    Console::titlebar("");
    Console::println("Logged out successfully.");
}

void Kernel::cmdHelp(const Command& cmd) {
    Console::println("Available commands:");
    Console::println("  login [username] [password] - Login (password is hidden when prompted)");
    Console::println("  logout - Logout from the system");
    Console::println("  help [-e] - Show this help message");
    Console::println("  whoiam - Show who is logged in");
    Console::println("  passwd <current-password> <new-password> - Change your password");
    Console::println("  echo <text> [count] - Print text up to 10000 times");
    Console::println("  calc <integer> <+|-|*|/> <integer> - Calculate using integers");
    Console::println("  root grant|revoke <username> - Manage root rights (admin only)");
    Console::println("  root list - Show users with root rights");
    Console::println("  modules [info <name>] - List loaded package modules");
    Console::println("  module load|unload <file-or-name> - Manage modules (root/admin)");
    Console::println("  man <command> - Show a command's manual page");
    Console::println("  history - Show entered command history");
    Console::println("  <command> | grep [-i] <text> - Filter command output");
    Console::println("  <external-module-command> & - Start an external module job");
    Console::println("  jobs - List background module jobs");
    Console::println("  kill <job-id> - Terminate a background module job");
    Console::println("  user add [username] [password] [--admin] - Create a new user (admin/root only)");
    Console::println("  user del <username> - Delete a user (admin/root only)");
    Console::println("  user list - List users (admin/root only)");
    Console::println("  where [text] - Search all visible files and directories");
    Console::println("  cd <directory> - Change directory");
    Console::println("  ls - List directory contents");
    Console::println("  mkdir <name> - Create directory");
    Console::println("  mkfile <name> [--txt|--json|--csv|--xml|--md|--log] - Create file");
    Console::println("  mktxt|mkjson|mkcsv|mkxml|mkmd <name> - Quick file creation");
    Console::println("  read <file> - Read file content");
    Console::println("  write <file> <text...> - Overwrite file");
    Console::println("  append <file> <text...> - Append to file");
    Console::println("  nano <file> [--hide|--unhide] - Open and optionally hide a file");
    Console::println("  nano hide|unhide <file> - Change file visibility in where");
    Console::println("  rm <file> - Remove file");
    Console::println("  rmdir <directory> - Remove directory recursively");
    Console::println("  ps - List running processes (duplicates shown as xN)");
    Console::println("  time - Show real system date and clock");
    Console::println("  time live - Update real system clock every second");
    Console::println("  time sys - Show system + session uptime");
    Console::println("  time <process> --process - Show process uptime");
    Console::println("  jojo --version - Show system information");
    Console::println("  instalator - Open installer tool");
    Console::println("  install <name|#index> - Install package by name or catalog index");
    Console::println("  systemctl <command> [args] - Manage services");
    Console::println("  git clone <url> [directory] - Clone a Git repository into the current directory");
    Console::println("  exit - Exit the terminal");
    Console::println("  env [NAME] - Show environment variables");
    Console::println("  export NAME=value - Set an environment variable");
    Console::println("  unset NAME - Remove an environment variable");
    Console::println("  <command> -to <file> - Write command output to a file");

    if (!cmd.args.empty() && cmd.args[0] == "-e") {
        Console::println("MISSING_ACTION - Missing required action");
        Console::println("NO_MEMBER_FOUND - No user found with given name");
        Console::println("ROOT: admin only - Command requires admin privileges");
        Console::println("UNKNOWN_COMMAND - Command not recognized");
        Console::println("ACCES_DENIED - You don't have permission to do this");
        Console::println("INVALID_TARGET - The specified target cannot be used for action");
        Console::println("ALREADY_EXISTS - The specified item already exists");
    }
}

void Kernel::cmdModules(const Command& cmd) {
    if (!cmd.args.empty() && (cmd.args[0] == "-i" || cmd.args[0] == "--info")) {
        if (cmd.args.size() != 2) {
            Console::errormsg("MISSING_ACTION", "Usage: rpl -i <name>");
            return;
        }
        const auto module = modules.find(toLower(cmd.args[1]));
        if (module == modules.end()) {
            Console::errormsg("NO_MODULE", "Module not found");
            return;
        }
        Console::println(module->second.name + " @ " + module->second.version);
        Console::println("Package: " + module->second.packagePath);
        Console::println("Commands:");
        for (const auto& command : module->second.commandNames) Console::println("  " + command);
        return;
    }
    if (!cmd.args.empty() && (cmd.args[0] == "-l" || cmd.args[0] == "--list")) {
        if (cmd.args.size() != 1) {
            Console::errormsg("MISSING_ACTION", "Usage: rpl -l");
            return;
        }
        if (modules.empty()) {
            Console::println("No package modules loaded.");
            return;
        }
        std::vector<std::string> names;
        names.reserve(modules.size());
        for (const auto& module : modules) names.push_back(module.first);
        std::sort(names.begin(), names.end());
        Console::println("Loaded modules:");
        for (const auto& name : names) {
            const auto& module = modules.at(name);
            Console::println("  " + module.name + " @ " + module.version +
                " (" + std::to_string(module.commandNames.size()) + " commands)");
        }
        return;
    } else if (!cmd.args.empty() &&
        (cmd.args[0] == "-load" || cmd.args[0] == "--load" ||
         cmd.args[0] == "-unload" || cmd.args[0] == "--unload")) {
        if (cmd.args.size() != 2) {
            Console::errormsg("MISSING_ACTION", "Usage: rpl -load <file.pkg> | rpl -unload <name>");
            return;
        }
        if (!canAccessRootArea()) {
            Console::errormsg("ACCES_DENIED", "Loading or unloading modules requires root/admin rights");
            return;
        }
        if (cmd.args[0].find("load") != std::string::npos && cmd.args[0] != "-unload" && cmd.args[0] != "--unload") {
            if (!loadModulePackage(cmd.args[1])) {
                Console::errormsg("INVALID_PACKAGE", "Module could not be loaded; check its manifest and command names");
            }
        } else {
            instl.uninstall(cmd.args[1]);
        }
        return;
    } else if (!cmd.args.empty() && (cmd.args[0] == "-h" || cmd.args[0] == "--help")) {
        Console::println("Usage: rpl [-l|-i <name>|-load <file.pkg>|-unload <name>]");
        return;
    } else if (!cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: rpl [-l|-i <name>|-load <file.pkg>|-unload <name>]");
        return;
    }
    if (cmd.args.size() == 2 && toLower(cmd.args[0]) == "info") {
        const auto module = modules.find(toLower(cmd.args[1]));
        if (module == modules.end()) {
            Console::errormsg("NO_MODULE", "Module not found");
            return;
        }
        Console::println(module->second.name + " @ " + module->second.version);
        Console::println("Package: " + module->second.packagePath);
        Console::println("Commands:");
        for (const auto& command : module->second.commandNames) Console::println("  " + command);
        return;
    }
    if (!cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: modules [info <name>]");
        return;
    }
    if (modules.empty()) {
        Console::println("No package modules loaded.");
        return;
    }
    std::vector<std::string> names;
    names.reserve(modules.size());
    for (const auto& module : modules) names.push_back(module.first);
    std::sort(names.begin(), names.end());
    Console::println("Loaded modules:");
    for (const auto& name : names) {
        const auto& module = modules.at(name);
        Console::println("  " + module.name + " @ " + module.version +
            " (" + std::to_string(module.commandNames.size()) + " commands)");
    }
}

void Kernel::cmdGrep(const Command& cmd) {
    if (!pipelineInputActive) {
        Console::errormsg("MISSING_ACTION", "Usage: <command> | grep [-i] <text>");
        return;
    }
    bool ignoreCase = false;
    size_t argumentIndex = 0;
    if (!cmd.args.empty() && cmd.args[0] == "-i") {
        ignoreCase = true;
        argumentIndex = 1;
    }
    if (argumentIndex >= cmd.args.size()) {
        Console::errormsg("MISSING_ACTION", "Usage: grep [-i] <text>");
        return;
    }

    std::string search = cmd.args[argumentIndex];
    auto normalize = [](std::string value) {
        std::transform(value.begin(), value.end(), value.begin(),
            [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
        return value;
    };
    if (ignoreCase) search = normalize(std::move(search));
    std::string line;
    while (std::getline(std::cin, line)) {
        const std::string candidate = ignoreCase ? normalize(line) : line;
        if (candidate.find(search) != std::string::npos) Console::println(line);
    }
}

void Kernel::cmdHistory(const Command& cmd) {
    if (!cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: history");
        return;
    }
    if (commandHistory.empty()) {
        Console::println("No command history.");
        return;
    }
    for (size_t index = 0; index < commandHistory.size(); ++index) {
        Console::println(std::to_string(index + 1) + "  " + commandHistory[index]);
    }
}

void Kernel::cmdJobs(const Command& cmd) {
    if (!cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: jobs");
        return;
    }
    if (backgroundJobs.empty()) {
        Console::println("No background jobs.");
        return;
    }
    for (auto& job : backgroundJobs) {
        if (!job.completed && job.child.process) {
            const DWORD status = WaitForSingleObject(job.child.process, 0);
            if (status == WAIT_OBJECT_0) {
                if (!GetExitCodeProcess(job.child.process, &job.exitCode)) {
                    Console::errormsg("PROCESS_ERROR", "Could not read job exit code.");
                }
                if (job.outputReader.joinable()) job.outputReader.join();
                WindowsProcess::close(job.child);
                job.completed = true;
            } else if (status == WAIT_FAILED) {
                Console::errormsg("PROCESS_ERROR", "Could not inspect job " +
                    std::to_string(job.id) + ".");
            }
        }
        if (job.completed) {
            Console::println("[" + std::to_string(job.id) + "] Done (exit " +
                std::to_string(job.exitCode) + ") " + job.command);
        } else {
            Console::println("[" + std::to_string(job.id) + "] Running " + job.command);
        }
    }
}

void Kernel::cmdKill(const Command& cmd) {
    if (cmd.args.size() != 1) {
        Console::errormsg("MISSING_ACTION", "Usage: kill <job-id>");
        return;
    }
    unsigned long id = 0;
    try {
        size_t consumed = 0;
        id = std::stoul(cmd.args[0], &consumed);
        if (consumed != cmd.args[0].size() || id == 0) throw std::invalid_argument("job id");
    } catch (const std::exception&) {
        Console::errormsg("INVALID_TARGET", "Job ID must be a positive integer.");
        return;
    }
    const auto found = std::find_if(backgroundJobs.begin(), backgroundJobs.end(),
        [id](const BackgroundJob& job) { return job.id == id; });
    if (found == backgroundJobs.end() || found->completed || !found->child.process) {
        Console::errormsg("NO_MEMBER_FOUND", "Background job not found or already completed.");
        return;
    }
    if (!TerminateProcess(found->child.process, 1)) {
        Console::errormsg("PROCESS_ERROR", "Could not terminate job " + std::to_string(id) +
            " (Windows error " + std::to_string(GetLastError()) + ").");
        return;
    }
    WaitForSingleObject(found->child.process, INFINITE);
    if (found->outputReader.joinable()) found->outputReader.join();
    found->exitCode = 1;
    found->completed = true;
    WindowsProcess::close(found->child);
    Console::println("Job " + std::to_string(id) + " terminated.");
}

void Kernel::cmdMan(const Command& cmd) {
    if (cmd.args.size() != 1) {
        Console::errormsg("MISSING_ACTION", "Usage: man <command>");
        return;
    }
    const std::string name = toLower(cmd.args[0]);
    if (commands.find(name) == commands.end()) {
        Console::errormsg("UNKNOWN_COMMAND", "No command named '" + name + "'.");
        return;
    }
    const auto manual = manualPages.find(name);
    if (manual == manualPages.end() || manual->second.empty()) {
        Console::println(name + " - No detailed manual page is available; try help.");
        return;
    }
    Console::println(manual->second);
}

void Kernel::cmdModule(const Command& cmd) {
    if (cmd.args.size() != 2) {
        Console::errormsg("MISSING_ACTION", "Usage: module load <file.pkg> | module unload <name>");
        return;
    }
    if (!canAccessRootArea()) {
        Console::errormsg("ACCES_DENIED", "Loading or unloading modules requires root/admin rights");
        return;
    }
    const std::string action = toLower(cmd.args[0]);
    if (action == "load") {
        if (!loadModulePackage(cmd.args[1])) {
            Console::errormsg("INVALID_PACKAGE", "Module could not be loaded; check its manifest and command names");
        }
        return;
    }
    if (action == "unload") {
        instl.uninstall(cmd.args[1]);
        return;
    }
    Console::errormsg("MISSING_ACTION", "Usage: module load <file.pkg> | module unload <name>");
}

bool Kernel::unloadModule(const std::string& name) {
    const std::string key = toLower(name);
    auto module = modules.find(key);
    if (module == modules.end()) return false;
    for (auto& job : backgroundJobs) {
        if (job.moduleName != key || job.completed || !job.child.process) continue;
        DWORD status = WaitForSingleObject(job.child.process, 0);
        if (status == WAIT_TIMEOUT) {
            if (!TerminateProcess(job.child.process, 1) &&
                WaitForSingleObject(job.child.process, 0) != WAIT_OBJECT_0) {
                Console::errormsg("PROCESS_ERROR", "Could not stop background job " +
                    std::to_string(job.id) + " while unloading module '" + key + "'.");
                return false;
            }
            status = WaitForSingleObject(job.child.process, INFINITE);
        }
        if (status != WAIT_OBJECT_0) {
            Console::errormsg("PROCESS_ERROR", "Could not wait for background job " +
                std::to_string(job.id) + " while unloading module '" + key + "'.");
            return false;
        }
        if (!GetExitCodeProcess(job.child.process, &job.exitCode)) {
            Console::errormsg("PROCESS_ERROR", "Could not read background job exit code while unloading '" +
                key + "'.");
            return false;
        }
        if (job.outputReader.joinable()) job.outputReader.join();
        WindowsProcess::close(job.child);
        job.completed = true;
    }
    for (auto command = commands.begin(); command != commands.end();) {
        if (command->second.moduleName == key) {
            externalModuleCommands.erase(command->first);
            manualPages.erase(command->first);
            command = commands.erase(command);
        }
        else ++command;
    }
    logs::log("Module '" + key + "' unloaded.");
    modules.erase(module);
    return true;
}

bool Kernel::unloadModulePackage(const std::string& name) {
    return unloadModule(name);
}

bool Kernel::runModuleProcess(const std::string& moduleName, const std::string& moduleDirectory,
    const std::string& executable, const std::string& script,
    const std::vector<std::string>& arguments) {
    const std::filesystem::path moduleRoot = std::filesystem::weakly_canonical(moduleDirectory);
    std::filesystem::path executablePath(executable);
    const std::string executableExtension = toLower(executablePath.extension().string());
    const bool executableIsPath = executablePath.has_parent_path() ||
        executablePath.is_absolute() || executableExtension == ".exe";
    if (executableIsPath) {
        if (executablePath.is_absolute() || executablePath.has_root_name()) {
            Console::errormsg("MODULE_ERROR", moduleName + ": executable path must be relative to the module directory.");
            return false;
        }
        for (const auto& component : executablePath) {
            if (component == "..") {
                Console::errormsg("MODULE_ERROR", moduleName + ": executable path escapes its module directory.");
                return false;
            }
        }
        executablePath = std::filesystem::weakly_canonical(moduleRoot / executablePath);
        const auto within = executablePath.lexically_relative(moduleRoot);
        if (within.empty() || within.is_absolute() || *within.begin() == ".." ||
            !std::filesystem::is_regular_file(executablePath)) {
            Console::errormsg("MODULE_ERROR", moduleName + ": executable is missing or outside its module directory.");
            return false;
        }
    }

    std::filesystem::path scriptPath;
    if (!script.empty()) {
        const std::filesystem::path relativeScript(script);
        if (relativeScript.is_absolute() || relativeScript.has_root_name()) {
            Console::errormsg("MODULE_ERROR", moduleName + ": script path must be relative to the module directory.");
            return false;
        }
        for (const auto& component : relativeScript) {
            if (component == "..") {
                Console::errormsg("MODULE_ERROR", moduleName + ": script path escapes its module directory.");
                return false;
            }
        }
        scriptPath = std::filesystem::weakly_canonical(moduleRoot / relativeScript);
        const auto within = scriptPath.lexically_relative(moduleRoot);
        if (within.empty() || within.is_absolute() || *within.begin() == ".." ||
            !std::filesystem::is_regular_file(scriptPath)) {
            Console::errormsg("MODULE_ERROR", moduleName + ": script is missing or outside its module directory.");
            return false;
        }
    }

    const std::string executableName = toLower(std::filesystem::path(executable).filename().string());
    bool isPython = executableName == "python" || executableName == "python.exe";
    if (!isPython && executableName.rfind("python", 0) == 0) {
        std::string version = executableName.substr(6);
        if (version.size() >= 4 && version.substr(version.size() - 4) == ".exe") {
            version.resize(version.size() - 4);
        }
        isPython = !version.empty() && version.front() == '3' &&
            std::all_of(version.begin(), version.end(), [](unsigned char character) {
                return std::isdigit(character) || character == '.';
            });
    }
    std::string processExecutable = executableIsPath ? executablePath.string() : executable;
    bool usePythonLauncher = false;
    if (isPython && !executableIsPath) {
        std::string pythonError;
        processExecutable = findPythonExecutable(executable, usePythonLauncher, pythonError);
        if (processExecutable.empty()) {
            Console::errormsg("MODULE_ERROR", moduleName + ": " + pythonError);
            return false;
        }
    }
    std::vector<std::string> childArguments;
    if (usePythonLauncher) childArguments.push_back("-3");
    if (isPython) childArguments.push_back("-u");
    if (!scriptPath.empty()) childArguments.push_back(scriptPath.string());
    childArguments.insert(childArguments.end(), arguments.begin(), arguments.end());

    WindowsProcess::ChildProcess child;
    std::string error;
    if (!WindowsProcess::start(processExecutable,
            childArguments, moduleRoot.string(), child, error)) {
        Console::errormsg("MODULE_ERROR", moduleName + ": " + error);
        return false;
    }

    if (launchInBackground) {
        const unsigned int jobId = nextJobId++;
        BackgroundJob job{};
        job.id = jobId;
        job.moduleName = moduleName;
        job.command = moduleName + " " + executable;
        job.child = child;
        try {
            job.outputReader = std::thread([output = child.output]() {
                std::string outputError;
                if (!WindowsProcess::drainOutput(output, nullptr, outputError)) {
                    Console::errormsg("PROCESS_ERROR", outputError);
                }
            });
        } catch (const std::system_error& exception) {
            TerminateProcess(child.process, 1);
            WaitForSingleObject(child.process, INFINITE);
            std::string ignoredError;
            WindowsProcess::drainOutput(child.output, nullptr, ignoredError);
            WindowsProcess::close(child);
            Console::errormsg("PROCESS_ERROR", "Could not create background job: " +
                std::string(exception.what()));
            return false;
        }
        Console::println("[" + std::to_string(jobId) + "] started (PID " +
            std::to_string(child.processId) + ")");
        backgroundJobs.push_back(std::move(job));
        return true;
    }

    WindowsProcess::Result result;
    const bool outputRead = WindowsProcess::drainOutput(child.output, &result.output, error);
    const bool processWait = WindowsProcess::wait(child, result.exitCode, error);
    WindowsProcess::close(child);
    std::cout.write(result.output.data(), static_cast<std::streamsize>(result.output.size()));
    if (!outputRead || !processWait) {
        Console::errormsg("PROCESS_ERROR", moduleName + ": " + error);
        return false;
    }
    if (result.exitCode != 0) {
        Console::errormsg("MODULE_ERROR", moduleName + ": process exited with code " +
            std::to_string(result.exitCode));
        return false;
    }
    return true;
}

void Kernel::cmdEnv(const Command& cmd) {
    if (!cmd.args.empty()) {
        const auto found = environment.find(cmd.args[0]);
        if (found != environment.end()) Console::println(found->first + "=" + found->second);
        return;
    }
    for (const auto& variable : environment) Console::println(variable.first + "=" + variable.second);
}

void Kernel::cmdPasswd(const Command& cmd) {
    if (!currentUser || systemState == SystemState::LOGGED_OUT) {
        Console::errormsg("ACCES_DENIED", "PASSWD: login is required");
        return;
    }
    if (cmd.args.size() != 2) {
        Console::errormsg("MISSING_ACTION", "Usage: passwd <current-password> <new-password>");
        return;
    }
    if (currentUser->passwordHash != hashPassword(cmd.args[0])) {
        Console::errormsg("ACCES_DENIED", "PASSWD: current password is incorrect");
        return;
    }
    if (cmd.args[1].size() < 8 || cmd.args[1].find_first_of("\r\n") != std::string::npos) {
        Console::errormsg("INVALID_TARGET", "PASSWD: new password must contain at least 8 characters");
        return;
    }

    const std::string oldPasswordHash = currentUser->passwordHash;
    currentUser->passwordHash = hashPassword(cmd.args[1]);
    if (!saveUsers()) {
        currentUser->passwordHash = oldPasswordHash;
        Console::errormsg("IO_ERROR", "PASSWD: could not save the new password");
        return;
    }
    Console::println("Password updated.");
    logs::log("User '" + currentUsername() + "' changed their password.");
}

void Kernel::cmdExport(const Command& cmd) {
    if (cmd.args.empty()) { cmdEnv(cmd); return; }
    const std::string assignment = cmd.args[0];
    const auto separator = assignment.find('=');
    if (separator == std::string::npos || separator == 0) {
        Console::errormsg("MISSING_ACTION", "Usage: export NAME=value");
        return;
    }
    environment[assignment.substr(0, separator)] = assignment.substr(separator + 1);
}

void Kernel::cmdUnset(const Command& cmd) {
    if (cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: unset NAME");
        return;
    }
    environment.erase(cmd.args[0]);
}

void Kernel::cmdWhoiam(const Command& cmd) { //show current user and role
    (void)cmd;
    if (systemState == SystemState::LOGGED_OUT || currentUser == nullptr) {
        Console::errormsg("MISSING_ACTION", "You're not logged in.");
        return;
    }

    Console::print("Now logged in: ");
    if (systemState == SystemState::ADMIN) {
        Console::colortxt(currentUser->username, "red");
    } else if (isRootUser()) {
        Console::colortxt(currentUser->username, "yellow");
    } else if (systemState == SystemState::GUEST) {
        Console::colortxt(currentUser->username, "cyan");
    } else {
        Console::colortxt(currentUser->username, "green");
    }
    Console::print(" (");
    Console::print(currentRoleName());
    Console::println(")");
    logs::log("User '" + currentUsername() + "' checked whoiam.");
}

void Kernel::cmdRoot(const Command& cmd) { //grant or revoke root rights to user, or list users with root rights (admin only)
    if (systemState != SystemState::ADMIN) {
        Console::errormsg("ACCES_DENIED", "ROOT: admin only");
        return;
    }

    if (cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: root grant|revoke <username> | root list");
        return;
    }

    std::string action = toLower(cmd.args[0]);
    if (action == "list") {
        Console::println("Users with root rights:");
        bool hasAny = false;
        for (const auto& user : users) {
            if (user.hasRoot && !user.isAdmin) {
                Console::println("  " + user.username);
                hasAny = true;
            }
        }
        if (!hasAny) {
            Console::println("  (none)");
        }
        return;
    }

    if (cmd.args.size() < 2) {
        Console::errormsg("MISSING_ACTION", "Usage: root grant|revoke <username>");
        return;
    }

    User* target = findUser(cmd.args[1]);
    if (!target) {
        Console::errormsg("NO_MEMBER_FOUND", "ROOT: user not found");
        return;
    }
    if (target->isAdmin) {
        Console::errormsg("INVALID_TARGET", "ROOT: admin already has full access");
        return;
    }
    if (toLower(target->username) == "guest") {
        Console::errormsg("INVALID_TARGET", "ROOT: guest cannot receive root");
        return;
    }

    if (action == "grant") {
        if (target->hasRoot) {
            Console::errormsg("ALREADY_EXISTS", "ROOT: user already has root");
            return;
        }
        target->hasRoot = true;
        if (!saveUsers()) {
            target->hasRoot = false;
            Console::errormsg("IO_ERROR", "ROOT: could not persist root access");
            return;
        }
        Console::println("ROOT: access granted to " + target->username);
        logs::log("Admin " + currentUsername() + " granted root to " + target->username);
        return;
    }

    if (action == "revoke") {
        if (!target->hasRoot) {
            Console::errormsg("MISSING_ACTION", "ROOT: user does not have root");
            return;
        }
        target->hasRoot = false;
        if (!saveUsers()) {
            target->hasRoot = true;
            Console::errormsg("IO_ERROR", "ROOT: could not persist root access");
            return;
        }
        Console::println("ROOT: access revoked from " + target->username);
        logs::log("Admin " + currentUsername() + " revoked root from " + target->username);
        return;
    }

    Console::errormsg("MISSING_ACTION", "Usage: root grant|revoke <username> | root list");
}

void Kernel::cmdUser(const Command& cmd) {
    if (cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: user add|del|list ...");
        return;
    }

    std::string action = toLower(cmd.args[0]);
    if (action == "list") {
        if (!canAccessRootArea()) {
            Console::errormsg("ACCES_DENIED", "user list requires admin/root rights");
            return;
        }
        Console::println("Users:");
        for (const auto& u : users) {
            std::string marker;
            if (u.isAdmin) marker = " (admin)";
            else if (u.hasRoot) marker = " (root)";
            Console::println("  " + u.username + marker);
        }
        return;
    }

    if (action == "add") {
        if (!canAccessRootArea()) {
            Console::errormsg("ACCES_DENIED", "user add requires admin/root rights");
            return;
        }
        std::string username;
        std::string password;
        bool isAdmin = false;

        if (cmd.args.size() >= 2) {
            username = cmd.args[1];
        } else if (!readInteractiveLine("Username: ", username) || trim(username).empty()) {
            Console::errormsg("MISSING_ACTION", "User creation canceled.");
            return;
        }

        if (cmd.args.size() >= 3) {
            password = cmd.args[2];
        } else if (!readPassword("Password: ", password) || password.empty()) {
            Console::errormsg("MISSING_ACTION", "User creation canceled.");
            return;
        }

        if (cmd.args.size() > 3 && (cmd.args[3] == "--admin" || toLower(cmd.args[3]) == "admin")) {
            isAdmin = true;
        }
        if (isAdmin && systemState != SystemState::ADMIN) {
            Console::errormsg("ACCES_DENIED", "Only an admin can create another admin account");
            return;
        }
        if (!addUser(username, password, isAdmin)) {
            Console::errormsg("INVALID_TARGET", "User could not be created; check the name and whether it already exists");
            return;
        }
        Console::println("User added: " + username);
        return;
    }

    if (action == "del" || action == "delete") {
        if (!canAccessRootArea()) {
            Console::errormsg("ACCES_DENIED", "user del requires admin/root rights");
            return;
        }
        if (cmd.args.size() < 2) {
            Console::errormsg("MISSING_ACTION", "Usage: user del <username>");
            return;
        }
        std::string username = cmd.args[1];
        if (toLower(username) == "guest") {
            Console::errormsg("INVALID_TARGET", "guest cannot be deleted");
            return;
        }
        auto it = std::find_if(users.begin(), users.end(), [&](const User& u){ return u.username == username; });
        if (it == users.end()) {
            Console::errormsg("NO_MEMBER_FOUND", "User not found");
            return;
        }
        if (currentUser == &*it) {
            Console::errormsg("INVALID_TARGET", "You cannot delete the currently logged-in account");
            return;
        }
        User removed = *it;
        users.erase(it);
        if (!saveUsers()) {
            users.push_back(std::move(removed));
            Console::errormsg("IO_ERROR", "User data could not be saved");
            return;
        }
        Console::println("User deleted: " + username);
        return;
    }

    Console::errormsg("UNKNOWN_COMMAND", "user subcommand not recognized");
}

void Kernel::cmdRead(const Command& cmd) { //read and cat do the same thing
    if (cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: read <file>");
        return;
    }
    fileSystem->readFile(cmd.args[0]);
    logs::log("File '" + cmd.args[0] + "' was read.");
}

void Kernel::cmdWrite(const Command& cmd) { //overwrite file
    if (cmd.args.size() < 2) {
        Console::errormsg("MISSING_ACTION", "Usage: write <file> <text...");
        return;
    }

    std::string text = commandTail(cmd, 1);
    if (text.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: write <file> <text...");
        return;
    }

    fileSystem->writeFile(cmd.args[0], text, false);
    logs::log("File '" + cmd.args[0] + "' overwritten.");
}

void Kernel::cmdAppend(const Command& cmd) { //append to file
    if (cmd.args.size() < 2) {
        Console::errormsg("MISSING_ACTION", "Usage: append <file> <text...");
        return;
    }

    std::string text = commandTail(cmd, 1);
    if (text.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: append <file> <text...");
        return;
    }

    fileSystem->writeFile(cmd.args[0], text, true);
    logs::log(currentRoleName() + " appended to " + cmd.args[0]);
}

void Kernel::cmdNano(const Command& cmd) {
    if (cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: nano <file> [--hide|--unhide|-as_script]");
        return;
    }

    std::string path = cmd.args[0];
    bool visibilityChange = false;
    bool hide = false;
    bool runAsScript = false;
    if (path == "hide" || path == "unhide") {
        if (cmd.args.size() < 2) {
            Console::errormsg("MISSING_ACTION", "Usage: nano hide|unhide <file>");
            return;
        }
        path = cmd.args[1];
        visibilityChange = true;
        hide = cmd.args[0] == "hide";
    } else if (cmd.args.size() > 1 && (cmd.args[1] == "--hide" || cmd.args[1] == "--unhide")) {
        visibilityChange = true;
        hide = cmd.args[1] == "--hide";
    }
    for (const auto& argument : cmd.args) {
        if (argument == "-as_script" || argument == "--as-script") runAsScript = true;
    }

    if (runAsScript) {
        std::string source;
        std::string error;
        if (!fileSystem->isRegularFile(path, error)) {
            Console::errormsg("SCRIPT", error);
            return;
        }
        if (!fileSystem->loadText(path, source, error)) {
            Console::errormsg("SCRIPT", error);
            return;
        }
        ScriptEngine engine([this](const std::string& line) { return executeLine(line); });
        if (!engine.run(source, error)) Console::errormsg("SCRIPT", error);
        else Console::println("Script completed: " + path);
        return;
    }

    if (visibilityChange) {
        std::string error;
        if (!fileSystem->setHidden(path, hide, error)) {
            Console::errormsg("NANO", error);
            return;
        }
        Console::println(std::string("NANO: file ") + (hide ? "hidden from" : "visible to") + " where.");
        if (cmd.args[0] == "hide" || cmd.args[0] == "unhide") return;
    }

    NanoEditor editor;
    editor.edit(path,
        [this](const std::string& path, std::string& content, std::string& error) {
            return fileSystem->loadText(path, content, error);
        },
        [this](const std::string& path, const std::string& content, std::string& error) {
            return fileSystem->saveText(path, content, error);
        });
    logs::log("File '" + path + "' opened in nano.");
}

void Kernel::cmdProcesses(const Command& cmd) { //list running processes, showing duplicates as xN
    (void)cmd;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);

    if (snapshot == INVALID_HANDLE_VALUE) {
        Console::errormsg("PROCESS_ERROR", "Failed to query process list.");
        return;
    }

    PROCESSENTRY32W entry;
    entry.dwSize = sizeof(PROCESSENTRY32W);

    std::map<std::string, int> counts;
    std::unordered_map<std::string, std::string> displayName;

    if (Process32FirstW(snapshot, &entry)) {

        do {
            std::wstring exe = entry.szExeFile;

            char exeBuffer[260];

            WideCharToMultiByte(
                CP_UTF8,
                0,
                exe.c_str(),
                -1,
                exeBuffer,
                sizeof(exeBuffer),
                NULL,
                NULL
            );

            std::string name = exeBuffer;

            std::string key = toLower(name);

            counts[key]++;

            if (displayName.find(key) == displayName.end()) {
                displayName[key] = name;
            }

        } while (Process32NextW(snapshot, &entry));
    }

    CloseHandle(snapshot);

    if (counts.empty()) {
        Console::println("No running processes found.");
        return;
    }

    for (const auto& item : counts) {

        const std::string& key = item.first;
        int count = item.second;

        std::cout << displayName[key];

        if (count > 1) {
            std::cout << " x" << count;
        }

        std::cout << "\n";
    }
    logs::log("Process list viewed.");
}

void Kernel::cmdJojo(const Command& cmd) {
    if (systemState == SystemState::LOGGED_OUT) {
        Console::errormsg("MISSING_ACTION", "JOJO: login is required");
        return;
    }
    if (cmd.args.empty()) {
        Console::errormsg("MISSING_ACTION", "Usage: jojo --version|--restart|--preserve-root|--no-preserve-root");
        return;
    }

    std::string password;
    if (!readPassword("Password: ", password) || password.empty()) {
        Console::errormsg("ACCES_DENIED", "JOJO: password confirmation canceled");
        return;
    }
    if (hashPassword(password) != currentUser->passwordHash) {
        Console::errormsg("ACCES_DENIED", "JOJO: invalid password");
        return;
    }

    if (!cmd.args.empty() && cmd.args[0] == "--version") {
        printVersionPage();
        return;
    }
    if (cmd.args.size() == 1 && cmd.args[0] == "--restart") {
        restartRequested = true;
        Console::println("Restarting JOJO safely...");
        return;
    }
    if (cmd.args.size() == 1 && cmd.args[0] == "--preserve-root") {
        setPreserveRoot(true);
        Console::println("Preserve-root protection enabled.");
        return;
    }
    if (cmd.args.size() == 1 && cmd.args[0] == "--no-preserve-root") {
        setPreserveRoot(false);
        Console::println("Preserve-root protection disabled.");
        return;
    }

    Console::errormsg("MISSING_ACTION", "Usage: jojo --version|--restart|--preserve-root|--no-preserve-root");
}

void Kernel::timeof(const Command& cmd) { //time sys shows system uptime and session uptime, time <process> --process shows process uptime
    if (cmd.args.empty()) {
        time_t now = time(nullptr);
        tm local{};
        if (localtime_s(&local, &now) == 0) {
            char buffer[64];
            if (strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local) != 0) {
                Console::println(std::string("Real system time: ") + buffer);
                return;
            }
        }
        Console::println("Real system time unavailable.");
        return;
    }
    if (cmd.args.size() == 1 && cmd.args[0] == "live") {
        if (_isatty(_fileno(stdin)) == 0) {
            time_t now = time(nullptr);
            tm local{};
            char buffer[64] = {};
            if (localtime_s(&local, &now) == 0) strftime(buffer, sizeof(buffer), "%H:%M:%S", &local);
            Console::println(std::string("Live system time: ") + buffer);
            return;
        }
        Console::println("Press Q or ESC to stop live clock.");
        while (true) {
            if (_kbhit()) {
                const int key = _getch();
                if (key == 27 || key == 'q' || key == 'Q' || key == 3) break;
            }
            time_t now = time(nullptr);
            tm local{};
            char buffer[64] = {};
            if (localtime_s(&local, &now) == 0) strftime(buffer, sizeof(buffer), "%H:%M:%S", &local);
            std::cout << "\rLive system time: " << buffer << std::flush;
            Sleep(1000);
        }
        std::cout << "\n";
        return;
    }
    if (!cmd.args.empty() && cmd.args.back() == "--process") {
        if (cmd.args.size() < 2) {
            Console::errormsg("MISSING_ACTION", "Usage: time <process> --process");
            return;
        }

        std::string processName = cmd.args[0];
        long long seconds = 0;
        int matches = 0;
        std::string exeName;
        std::string error;
        if (!queryProcessUptimeSeconds(processName, seconds, matches, exeName, error)) {
            if (error == "not_found") {
                Console::errormsg("NO_PROCESS", "Process not found.");
            } else if (error == "access_denied") {
                Console::errormsg("ACCES_DENIED", "Access denied for process info.");
            } else {
                Console::errormsg("PROCESS_ERROR", "Failed to query process list.");
            }
            return;
        }

        Console::print("process ");
        Console::print(exeName);
        Console::print(" uptime: ");
        std::cout << formatClock(seconds) << "\n";
        if (matches > 1) {
            Console::println("Note: multiple processes matched; showing longest running.");
        }
        return;
    }

    if (!cmd.args.empty() && cmd.args[0] == "sys") {
        Console::print("from start: ");
        std::cout << uptime.systemUptime() << "\n";
        if (systemState == SystemState::LOGGED_OUT) {
            Console::println("no active session");
            return;
        }
        Console::print("session: ");
        std::cout << uptime.sessionUptime() << "\n";
        return;
    }

    Console::errormsg("MISSING_ACTION", "Usage: time sys | time <process> --process");
}

void Kernel::printVersionPage() const { //print version information
    char computerNameBuffer[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD computerNameSize = MAX_COMPUTERNAME_LENGTH + 1;
    std::string computerName = "unknown";
    if (GetComputerNameA(computerNameBuffer, &computerNameSize)) {
        computerName.assign(computerNameBuffer, computerNameSize);
    }

    SYSTEM_INFO systemInfo{};
    GetNativeSystemInfo(&systemInfo);

    MEMORYSTATUSEX memoryStatus{};
    memoryStatus.dwLength = sizeof(memoryStatus);
    bool hasMemoryInfo = GlobalMemoryStatusEx(&memoryStatus) != 0;

    std::string osVersion = detectWindowsVersion();

    std::ostringstream ramOut;
    if (hasMemoryInfo) {
        ramOut << std::fixed << std::setprecision(2) << bytesToGiB(memoryStatus.ullTotalPhys) << " GB";
    } else {
        ramOut << "unknown";
    }

    std::string userInfo = "not logged in";
    if (currentUser) {
        userInfo = currentUser->username + " (" + currentRoleName() + ")";
    }

    Console::clear();
    Console::println("\033[1;36m+======================================================+\033[0m");
    Console::println("\033[1;36m|                 J O J O   O S                         |\033[0m");
    Console::println("\033[1;36m|                                                       |\033[0m");
    Console::println("\033[1;33m|                 ############                          |\033[0m");
    Console::println("\033[1;33m|                       ##                              |\033[0m");
    Console::println("\033[1;33m|                       ##                              |\033[0m");
    Console::println("\033[1;33m|                 ##    ##                              |\033[0m");
    Console::println("\033[1;33m|                  ######                               |\033[0m");
    Console::println("\033[1;36m|                                                       |\033[0m");
    Console::println("\033[1;36m+======================================================+\033[0m");
    Console::println("\033[1mProgram\033[0m");
    Console::println(std::string("  Version          : v") + kJojoVersion);
    Console::println("  Runtime mode     : normal");
    Console::println("");
    Console::println("\033[1mComputer\033[0m");
    Console::println("  Host name        : " + computerName);
    Console::println("  OS               : " + osVersion);
    Console::println("  CPU arch         : " + cpuArchName(systemInfo.wProcessorArchitecture));
    Console::println("  Logical cores    : " + std::to_string(systemInfo.dwNumberOfProcessors));
    Console::println("  RAM              : " + ramOut.str());
    Console::println("  Color palette    : \033[48;2;255;85;85m  \033[0m \033[48;2;255;165;0m  \033[0m \033[48;2;255;221;87m  \033[0m \033[48;2;90;200;250m  \033[0m \033[48;2;114;137;218m  \033[0m \033[48;2;186;85;211m  \033[0m \033[48;2;255;255;255m  \033[0m");
    Console::println("");
    Console::println("\033[1mSession\033[0m");
    Console::println("  Current user     : " + userInfo);
    Console::println("  System uptime    : " + uptime.systemUptime());
    if (systemState == SystemState::LOGGED_OUT) {
        Console::println("  Logged session uptime   : none");
    } else {
        Console::println("  Logged session uptime   : " + uptime.sessionUptime());
    }
    Console::println("");
    Console::println("Use 'help' to see available commands.");
}

User* Kernel::findUser(const std::string& username) { //find user by name and return pointer to it, or nullptr if not found
    for (auto& user : users) {
        if (user.username == username) {
            return &user;
        }
    }
    return nullptr;
}

std::string Kernel::commandTail(const Command& cmd, size_t start) const { //get the part of the command after the first N tokens, used for write and append text
    if (cmd.args.size() <= start) {
        return "";
    }

    std::ostringstream out;
    for (size_t i = start; i < cmd.args.size(); ++i) {
        if (i > start) {
            out << " ";
        }
        out << cmd.args[i];
    }
    return out.str();
}

bool Kernel::isRootUser() const { //check if current user has root rights (but is not admin, since admin has separate full access)
    return systemState != SystemState::LOGGED_OUT &&
        currentUser != nullptr && currentUser->hasRoot && !currentUser->isAdmin;
}

bool Kernel::addUser(const std::string& username, const std::string& password, bool isAdmin) {
    if (username.empty() || password.empty() ||
        username.find_first_of(":\r\n") != std::string::npos ||
        userExists(username) ||
        std::any_of(users.begin(), users.end(), [&](const User& user) {
            return toLower(user.username) == toLower(username);
        })) return false;

    User u;
    u.username = username;
    u.passwordHash = hashPassword(password);
    u.isAdmin = isAdmin;
    u.hasRoot = false;
    users.push_back(u);
    if (!saveUsers()) {
        users.pop_back();
        return false;
    }
    logs::log("New user added: " + username + (isAdmin ? " (admin)" : ""));
    return true;
}

std::string Kernel::currentPathLabel() const {
    return fileSystem ? fileSystem->currentPathLabel() : "/";
}

void Kernel::loadConfig() {
    loadConfigForUser(currentUser ? currentUser->username : "");
}

void Kernel::loadConfigForUser(const std::string& username) {
    const std::vector<std::filesystem::path> paths = {
        JojoPaths::startupConfiguration(),
        username.empty() ? std::filesystem::path{} : JojoPaths::userStartupConfiguration(username)
    };
    for (const auto& configPath : paths) {
        if (configPath.empty() || !std::filesystem::exists(configPath)) continue;
        std::ifstream input(configPath);
        if (!input) {
            Console::errormsg("CONFIG_ERROR", "Could not read startup configuration: " + configPath.string());
            continue;
        }
        Console::println("Loading startup config: " + configPath.filename().string());
        std::string line;
        size_t lineNumber = 0;
        while (std::getline(input, line)) {
            ++lineNumber;
            const auto first = line.find_first_not_of(" \t\r\n");
            if (first == std::string::npos || line[first] == '#') continue;
            const std::string trimmedLine = trim(line.substr(first));
            if (toLower(trimmedLine).rfind("user add ", 0) == 0) continue;
            if (!executeLine(line.substr(first))) {
                logs::log("Startup configuration command failed at line " +
                    std::to_string(lineNumber) + " in " + configPath.string() + ".");
            }
        }
    }
}

void Kernel::createStartupUsers() {
    const std::filesystem::path configPath = JojoPaths::startupConfiguration();
    std::ifstream input(configPath);
    if (!input) return;

    std::string line;
    while (std::getline(input, line)) {
        const std::string trimmed = trim(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        std::istringstream stream(trimmed);
        std::string action;
        std::string subAction;
        std::string username;
        std::string password;
        std::string role;
        stream >> action >> subAction >> username >> password >> role;
        if (toLower(action) != "user" || toLower(subAction) != "add" ||
            username.empty() || password.empty()) continue;
        bool isAdmin = toLower(role) == "--admin" || toLower(role) == "admin";
        if (!userExists(username)) addUser(username, password, isAdmin);
    }
}

void Kernel::loadUsers() {
    users.clear();
    bool removedTestUser = false;
    try {
        const std::filesystem::path p = JojoPaths::userDatabase();
        std::ifstream in(p);
        if (!in) return;
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            // format: username:passwordHash:isAdmin:hasRoot
            std::vector<std::string> parts;
            std::istringstream ss(line);
            std::string tok;
            while (std::getline(ss, tok, ':')) parts.push_back(tok);
            if (parts.size() >= 2) {
                User u;
                u.username = parts[0];
                if (toLower(u.username) == "guest") {
                    removedTestUser = true;
                    continue;
                }
                u.passwordHash = parts[1];
                u.isAdmin = (parts.size() > 2 && parts[2] == "1");
                u.hasRoot = (parts.size() > 3 && parts[3] == "1");
                users.push_back(u);
            }
        }
        if (removedTestUser) saveUsers();
        logs::log("User data loaded. " + std::to_string(users.size()) + " users found.");
    } catch (const std::filesystem::filesystem_error& error) {
        logs::log("User database could not be read: " + std::string(error.what()));
    }
}

bool Kernel::saveUsers() {
    std::filesystem::path temporaryPath;
    try {
        std::filesystem::path dir = JojoPaths::userDatabase().parent_path();
        std::filesystem::create_directories(dir);
        std::filesystem::path p = dir / "users.txt";
        temporaryPath = p;
        temporaryPath += ".tmp";
        std::ofstream out(temporaryPath, std::ios::trunc);
        if (!out) return false;
        for (const auto& u : users) {
            out << u.username << ":" << u.passwordHash << ":" << (u.isAdmin ? "1" : "0") << ":" << (u.hasRoot ? "1" : "0") << "\n";
        }
        out.flush();
        if (!out) {
            out.close();
            std::filesystem::remove(temporaryPath);
            return false;
        }
        out.close();
#ifdef _WIN32
        if (!MoveFileExW(temporaryPath.c_str(), p.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::filesystem::remove(temporaryPath);
            return false;
        }
#else
        std::filesystem::rename(temporaryPath, p);
#endif
    } catch (...) {
        if (!temporaryPath.empty()) {
            std::error_code ignored;
            std::filesystem::remove(temporaryPath, ignored);
        }
        return false;
    }
    logs::log("New user data saved.");
    return true;
}

void Kernel::cmdProcctl(const Command& cmd) {
    if (modules.count("process-control") == 0) {
        Console::errormsg("ACCES_DENIED", "Process control package not installed.");
        return;
    }

    if (cmd.args.empty()) {
        Console::println("Usage: procctl start <exe-path> | procctl kill <pid>");
        return;
    }

    std::string action = cmd.args[0];
    if (action == "start") {
        if (cmd.args.size() < 2) {
            Console::errormsg("MISSING_ACTION", "Usage: procctl start <exe-path>");
            return;
        }
        std::string exe = cmd.args[1];
        STARTUPINFOA si{};
        PROCESS_INFORMATION pi{};
        si.cb = sizeof(si);
        BOOL ok = CreateProcessA(nullptr, const_cast<char*>(exe.c_str()), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
        if (!ok) {
            Console::errormsg("PROCESS_ERROR", "Failed to start process.");
            return;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        Console::println("Process started: " + exe);
        logs::log("Process started via procctl: " + exe);
        return;
    }

    if (action == "kill") {
        if (cmd.args.size() < 2) {
            Console::errormsg("MISSING_ACTION", "Usage: procctl kill <pid>");
            return;
        }
        const std::string& arg = cmd.args[1];
        unsigned long pid = 0;
        size_t used = 0;
        try { pid = std::stoul(arg, &used); } catch (...) { used = 0; }
        if (used != arg.size() || pid == 0) {
            Console::errormsg("INVALID_TARGET", "Usage: procctl kill <pid>");
            return;
        }
        HANDLE proc = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
        if (!proc) {
            Console::errormsg("PROCESS_ERROR", "Failed to open process.");
            return;
        }
        if (!TerminateProcess(proc, 1)) {
            CloseHandle(proc);
            Console::errormsg("PROCESS_ERROR", "Failed to terminate process.");
            return;
        }
        CloseHandle(proc);
        Console::println("Process " + std::to_string(pid) + " terminated.");
        logs::log("Process killed via procctl: PID " + std::to_string(pid));
        return;
    }

    Console::errormsg("UNKNOWN_COMMAND", "procctl command not recognized.");
}

bool Kernel::canAccessRootArea() const { //check if user can access root area, which is either admin or has root rights
    if (preserveRoot) return false;
    return systemState == SystemState::ADMIN || systemState == SystemState::ROOT;
}

void Kernel::setPreserveRoot(bool enabled) {
    preserveRoot = enabled;
    if (fileSystem) fileSystem->syncToPermissions();
}

bool Kernel::preserveRootEnabled() const {
    return preserveRoot;
}

bool Kernel::shouldRestart() const {
    return restartRequested;
}

std::string Kernel::currentUsername() const { //get current username or empty string if not logged in
    return currentUser ? currentUser->username : "";
}

std::string Kernel::currentRoleName() const { //get current role name
    if (systemState == SystemState::ADMIN) return "admin";
    if (systemState == SystemState::ROOT) return "root";
    if (systemState == SystemState::GUEST) return "guest";
    if (systemState == SystemState::USER) return "user";
    return "logged_out";
}

std::string Kernel::currentRoleLabel() const { //get current role label for display, e.g. in prompt
    return currentRoleName();
}
