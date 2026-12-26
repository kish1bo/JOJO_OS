#pragma once

#include "jojo_version.h"

#include <functional>
#include <memory>
#include <list>
#include <thread>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <vector>
#include "windows_process.h"

struct User {
    std::string username;
    std::string passwordHash;
    bool isAdmin;
    bool hasRoot;
};

struct Command {
    std::string name;
    std::vector<std::string> args;
};

enum class SystemState {
    LOGGED_OUT,
    GUEST,
    USER,
    ROOT,
    ADMIN
};

class FileSystem;

class Kernel {
private:
    struct CommandEntry {
        std::function<void(const Command&)> handler;
        SystemState minState;
        bool requireRoot;
        std::string moduleName;
        bool externalProcess;
    };
    struct ModuleInfo {
        std::string name;
        std::string version;
        std::string packagePath;
        std::vector<std::string> commandNames;
    };
    struct BackgroundJob {
        unsigned int id;
        std::string moduleName;
        std::string command;
        WindowsProcess::ChildProcess child;
        std::thread outputReader;
        bool completed = false;
        DWORD exitCode = STILL_ACTIVE;
    };
    std::unordered_map<std::string, CommandEntry> commands;
    std::unordered_map<std::string, ModuleInfo> modules;
    std::unordered_map<std::string, std::string> manualPages;
    std::unordered_set<std::string> externalModuleCommands;
    std::vector<BackgroundJob> backgroundJobs;
    std::list<User> users;
    User* currentUser;
    SystemState systemState;
    std::unique_ptr<FileSystem> fileSystem;
    std::unordered_map<std::string, std::string> environment;
    unsigned int moduleExecutionDepth;
    unsigned int nextJobId;
    bool launchInBackground;
    bool pipelineInputActive;
    bool preserveRoot;
    bool restartRequested;
    std::vector<std::string> commandHistory;

    // Command handlers
    void cmdLogin(const Command& cmd);
    void cmdLogout(const Command& cmd);
    void cmdHelp(const Command& cmd);
    void cmdWhoiam(const Command& cmd);
    void cmdRoot(const Command& cmd);
    void cmdRead(const Command& cmd);
    void cmdUser(const Command& cmd);
    void cmdWrite(const Command& cmd);
    void cmdAppend(const Command& cmd);
    void cmdNano(const Command& cmd);
    void cmdProcesses(const Command& cmd);
    void cmdJojo(const Command& cmd);
    void timeof(const Command& cmd);
    void printVersionPage() const;
    void cmdProcctl(const Command& cmd);
    void cmdEnv(const Command& cmd);
    void cmdExport(const Command& cmd);
    void cmdUnset(const Command& cmd);
    void cmdPasswd(const Command& cmd);
    void cmdModules(const Command& cmd);
    void cmdModule(const Command& cmd);
    void cmdGrep(const Command& cmd);
    void cmdHistory(const Command& cmd);
    void cmdJobs(const Command& cmd);
    void cmdKill(const Command& cmd);
    void cmdMan(const Command& cmd);

    // Utility functions
    std::string hashPassword(const std::string& password);
    bool login(const std::string& username, const std::string& password);
    Command parseCommand(const std::string& input);
    User* findUser(const std::string& username);
    std::string commandTail(const Command& cmd, size_t start = 1) const;
    std::string currentRoleName() const;
    std::string expandEnvironment(const std::string& input) const;
    bool authorizeCommand(const CommandEntry& entry) const;
    bool unloadModule(const std::string& name);
    bool runModuleProcess(const std::string& moduleName, const std::string& moduleDirectory,
        const std::string& executable, const std::string& script,
        const std::vector<std::string>& arguments);
    bool readInteractiveLine(const std::string& prompt, std::string& input);
    bool readPassword(const std::string& prompt, std::string& input);
    void createStartupUsers();
    void loadConfigForUser(const std::string& username);

public:
    Kernel();
    ~Kernel();
    std::vector<std::string> installedPackageNames() const;
    bool isModuleLoaded(const std::string& name) const;
    bool unloadModulePublic(const std::string& name);
    bool addUser(const std::string& username, const std::string& password, bool isAdmin = false);
    void loadUsers();
    bool saveUsers();
    void loadConfig();
    bool loadModulePackage(const std::string& packagePath);
    bool unloadModulePackage(const std::string& name);
    void registerNetworkMonitor();
    bool userExists(const std::string& login) const;
    void boot();
    void run();
    bool executeLine(const std::string& input);
    void initCommands();
    void handleCommand(const Command& cmd);

    // register a command with minimum state and whether root access is required
    void addCommand(const std::string& name, std::function<void(const Command&)> handler,
                    SystemState minState = SystemState::LOGGED_OUT, bool requireRoot = false,
                    const std::string& moduleName = "core", bool externalProcess = false);

    bool isRootUser() const;
    bool canAccessRootArea() const;
    void setPreserveRoot(bool enabled);
    bool preserveRootEnabled() const;
    bool shouldRestart() const;
    std::string currentUsername() const;
    std::string currentRoleLabel() const;
    std::string currentPathLabel() const;
    SystemState getSystemState() const { return systemState; }
};

// global kernel pointer (set from main)
extern Kernel* g_kernel;
