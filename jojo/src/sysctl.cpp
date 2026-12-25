#include "sysctl.h"
#include "console.h"
#include "kernel.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
#include <windows.h>

namespace {
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    return value;
}

bool resolveService(const std::string& requested, std::string& serviceName) {
    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return false;
    DWORD bytesNeeded = 0, count = 0, resume = 0;
    EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32,
        SERVICE_STATE_ALL, nullptr, 0, &bytesNeeded, &count, &resume, nullptr);
    std::vector<unsigned char> buffer(bytesNeeded ? bytesNeeded : 1);
    DWORD actual = 0;
    BOOL ok = EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32,
        SERVICE_STATE_ALL, buffer.data(), static_cast<DWORD>(buffer.size()),
        &actual, &count, &resume, nullptr);
    if (ok) {
        auto* services = reinterpret_cast<ENUM_SERVICE_STATUS_PROCESSA*>(buffer.data());
        const std::string wanted = lower(requested);
        for (DWORD i = 0; i < count; ++i) {
            if (lower(services[i].lpServiceName) == wanted ||
                lower(services[i].lpDisplayName) == wanted) {
                serviceName = services[i].lpServiceName;
                CloseServiceHandle(scm);
                return true;
            }
        }
    }
    CloseServiceHandle(scm);
    return false;
}

bool openStatus(const std::string& requested, SC_HANDLE& scm, SC_HANDLE& service,
                 SERVICE_STATUS_PROCESS& status) {
    std::string name;
    if (!resolveService(requested, name)) return false;
    scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    service = OpenServiceA(scm, name.c_str(), SERVICE_QUERY_STATUS | SERVICE_START |
        SERVICE_STOP | SERVICE_CHANGE_CONFIG);
    if (!service) {
        CloseServiceHandle(scm);
        scm = nullptr;
        return false;
    }
    DWORD bytes = 0;
    QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&status),
        sizeof(status), &bytes);
    return true;
}

void printService(const std::string& name) {
    SC_HANDLE scm = nullptr;
    SC_HANDLE service = nullptr;
    SERVICE_STATUS_PROCESS status{};
    if (!openStatus(name, scm, service, status)) {
        Console::errormsg("SERVICE_NOT_FOUND", "Service '" + name + "' not found.");
        return;
    }
    const char* state = status.dwCurrentState == SERVICE_RUNNING ? "running" :
        status.dwCurrentState == SERVICE_STOPPED ? "stopped" : "other";
    Console::println(name + " " + state);
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
}

bool changeService(const std::string& requested, DWORD action) {
    std::string name;
    if (!resolveService(requested, name)) return false;
    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE service = OpenServiceA(scm, name.c_str(),
        SERVICE_START | SERVICE_STOP | SERVICE_CHANGE_CONFIG);
    if (!service) {
        CloseServiceHandle(scm);
        return false;
    }
    bool ok = false;
    if (action == SERVICE_START) {
        ok = StartServiceA(service, 0, nullptr) != FALSE;
        if (!ok && GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) ok = true;
    } else if (action == SERVICE_STOP) {
        SERVICE_STATUS status{};
        ok = ControlService(service, SERVICE_CONTROL_STOP, &status) != FALSE;
        if (!ok && GetLastError() == ERROR_SERVICE_NOT_ACTIVE) ok = true;
    } else if (action == 0x100) {
        ok = ChangeServiceConfigA(service, SERVICE_NO_CHANGE, SERVICE_AUTO_START,
            SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) != FALSE;
    } else if (action == 0x101) {
        ok = ChangeServiceConfigA(service, SERVICE_NO_CHANGE, SERVICE_DEMAND_START,
            SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) != FALSE;
    }
    CloseServiceHandle(service);
    CloseServiceHandle(scm);
    return ok;
}
}

void Sysctl::handle(const Command& cmd) {
    if (cmd.args.empty()) {
        Console::println("Usage: systemctl <status|list|start|stop|restart|enable|disable|netmngr> [service]");
        return;
    }
    const std::string action = lower(cmd.args[0]);
    if (action == "list" || action == "services") {
        SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
        if (!scm) {
            Console::errormsg("PROCESS_ERROR", "Could not open Windows Service Control Manager.");
            return;
        }
        DWORD bytesNeeded = 0, count = 0, resume = 0;
        EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32,
            SERVICE_STATE_ALL, nullptr, 0, &bytesNeeded, &count, &resume, nullptr);
        std::vector<unsigned char> buffer(bytesNeeded ? bytesNeeded : 1);
        DWORD actual = 0;
        if (EnumServicesStatusExA(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32,
            SERVICE_STATE_ALL, buffer.data(), static_cast<DWORD>(buffer.size()),
            &actual, &count, &resume, nullptr)) {
            auto* services = reinterpret_cast<ENUM_SERVICE_STATUS_PROCESSA*>(buffer.data());
            for (DWORD i = 0; i < count; ++i) {
                Console::println(std::string(services[i].lpDisplayName) + " [" +
                    std::string(services[i].lpServiceName) + "]");
            }
        }
        CloseServiceHandle(scm);
        return;
    }
    if (action == "status") {
        if (cmd.args.size() < 2) {
            Console::errormsg("MISSING_ACTION", "Usage: systemctl status <service>");
            return;
        }
        printService(cmd.args[1]);
        return;
    }
    if (action == "start" || action == "stop" || action == "restart" ||
        action == "enable" || action == "disable") {
        if (cmd.args.size() < 2) {
            Console::errormsg("MISSING_ACTION", "Usage: systemctl " + action + " <service>");
            return;
        }
        bool ok = false;
        if (action == "start") ok = changeService(cmd.args[1], SERVICE_START);
        else if (action == "stop") ok = changeService(cmd.args[1], SERVICE_STOP);
        else if (action == "restart") {
            ok = changeService(cmd.args[1], SERVICE_STOP);
            if (ok) ok = changeService(cmd.args[1], SERVICE_START);
        } else if (action == "enable") ok = changeService(cmd.args[1], 0x100);
        else if (action == "disable") ok = changeService(cmd.args[1], 0x101);
        if (!ok) Console::errormsg("SERVICE_ERROR", "Could not " + action + " service '" + cmd.args[1] + "'");
        else Console::println("Service '" + cmd.args[1] + "' " + action + " completed.");
        return;
    }
    if (action == "netmngr") {
        if (cmd.args.size() < 2) {
            Console::errormsg("MISSING_ACTION", "Usage: systemctl netmngr status|list|enable|disable");
            return;
        }
        const std::string sub = lower(cmd.args[1]);
        if (sub == "list" || sub == "status") {
            std::system("netsh interface show interface");
            return;
        }
        if (sub == "enable" || sub == "disable") {
            if (cmd.args.size() < 3) {
                Console::errormsg("MISSING_ACTION", "Usage: systemctl netmngr " + sub + " <interface>");
                return;
            }
            std::string name = cmd.args[2];
            if (name.find_first_of("\"&|<>^%!\r\n") != std::string::npos) {
                Console::errormsg("INVALID_TARGET", "Invalid network interface name.");
                return;
            }
            std::string command = "netsh interface set interface \"" + name + "\" " +
                std::string(sub == "enable" ? "enable" : "disable");
            const int result = std::system(command.c_str());
            if (result != 0) Console::errormsg("NETWORK_ERROR", "Could not change network interface.");
            else Console::println("Network interface '" + name + "' " + sub + "d.");
            return;
        }
        Console::errormsg("UNKNOWN_PARAMETER", "Use netmngr status|list|enable|disable.");
        return;
    }
    Console::errormsg("UNKNOWN_COMMAND", "systemctl command not recognized.");
}

void Sysctl::sysctl_init() {}
void Sysctl::services(const std::string&) {}
void Sysctl::netmngr(const std::string&, const std::string&) {}

void Sysctl::registerCommands(Kernel* kernel) {
    if (!kernel) return;
    kernel->addCommand("systemctl", [this](const Command& cmd){ handle(cmd); }, SystemState::GUEST);
    kernel->addCommand("services", [this](const Command& cmd){ handle(cmd); }, SystemState::GUEST);
}
