#include "instalator_tool.h"
#include "console.h"
#include "kernel.h"
#include "jojo_paths.h"
#include "windows_process.h"
#include <fstream>
#include <iostream>
#include <filesystem>
#include <thread>
#include <chrono>
#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <iomanip>
#include <cctype>
#include <functional>
#include <chrono>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#endif

namespace fs = std::filesystem;

struct PackageInfo {
    std::string name;
    std::string version;
    std::string url;
    std::string description;
    std::string entry;
    std::string sha256;
    std::string filename;
};

static fs::path packageDataDirectory() {
    return JojoPaths::moduleRepositoryDirectory();
}

static bool downloadFile(const std::string& url, const fs::path& targetPath);
static std::string toLower(const std::string& value);

static bool isValidPackageNameValue(const std::string& value) {
    if (value.empty() ||
        !((value.front() >= 'a' && value.front() <= 'z') ||
          (value.front() >= '0' && value.front() <= '9'))) return false;
    for (unsigned char character : value) {
        if ((character >= 'a' && character <= 'z') ||
            (character >= '0' && character <= '9') ||
            character == '.' || character == '_' || character == '-') {
            continue;
        }
        return false;
    }
    return true;
}

static bool isValidPackageVersionValue(const std::string& value) {
    if (value.empty() ||
        !((value.front() >= 'a' && value.front() <= 'z') ||
          (value.front() >= '0' && value.front() <= '9'))) return false;
    for (unsigned char character : value) {
        if ((character >= 'a' && character <= 'z') ||
            (character >= '0' && character <= '9') ||
            character == '.' || character == '_' || character == '-') {
            continue;
        }
        return false;
    }
    return true;
}

static std::string trim(const std::string& value) {
    size_t start = 0;
    while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start]))) {
        start++;
    }
    size_t end = value.size();
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) {
        end--;
    }
    return value.substr(start, end - start);
}

static bool parseJsonString(const std::string& content, size_t& pos, std::string& output) {
    output.clear();
    while (pos < content.size() && std::isspace(static_cast<unsigned char>(content[pos]))) {
        pos++;
    }
    if (pos >= content.size() || content[pos] != '"') {
        return false;
    }
    pos++;
    while (pos < content.size()) {
        char ch = content[pos++];
        if (ch == '\\') {
            if (pos >= content.size()) {
                return false;
            }
            output.push_back(content[pos++]);
            continue;
        }
        if (ch == '"') {
            return true;
        }
        output.push_back(ch);
    }
    return false;
}

static bool skipWhitespace(const std::string& content, size_t& pos) {
    while (pos < content.size() && std::isspace(static_cast<unsigned char>(content[pos]))) {
        pos++;
    }
    return pos < content.size();
}

static bool parseJsonObject(const std::string& content, size_t& pos, std::map<std::string, std::string>& object) {
    object.clear();
    if (!skipWhitespace(content, pos) || content[pos] != '{') {
        return false;
    }
    pos++;
    while (true) {
        if (!skipWhitespace(content, pos)) {
            return false;
        }
        if (content[pos] == '}') {
            pos++;
            return true;
        }
        std::string key;
        if (!parseJsonString(content, pos, key)) {
            return false;
        }
        if (!skipWhitespace(content, pos) || content[pos] != ':') {
            return false;
        }
        pos++;
        std::string value;
        if (!parseJsonString(content, pos, value)) {
            return false;
        }
        object[key] = value;
        if (!skipWhitespace(content, pos)) {
            return false;
        }
        if (content[pos] == '}') {
            pos++;
            return true;
        }
        if (content[pos] != ',') {
            return false;
        }
        pos++;
    }
}

static bool parsePackageIndex(const std::string& content, std::vector<PackageInfo>& packages) {
    packages.clear();
    size_t pos = 0;
    if (!skipWhitespace(content, pos) || pos >= content.size() || content[pos] != '[') {
        return false;
    }
    pos++;
    while (true) {
        if (!skipWhitespace(content, pos)) {
            return false;
        }
        if (content[pos] == ']') {
            pos++;
            return true;
        }
        std::map<std::string, std::string> object;
        if (!parseJsonObject(content, pos, object)) {
            return false;
        }
        PackageInfo pkg;
        pkg.name = object["name"];
        pkg.version = object["version"];
        pkg.url = object["url"];
        pkg.description = object["description"];
        pkg.entry = object["entry"];
        pkg.sha256 = object["sha256"];
        pkg.filename = object["filename"];
        if (pkg.name.empty() || pkg.version.empty() || pkg.url.empty()) return false;
        packages.push_back(pkg);
        if (!skipWhitespace(content, pos)) {
            return false;
        }
        if (content[pos] == ',') {
            pos++;
            continue;
        }
        if (content[pos] == ']') {
            pos++;
            return true;
        }
        return false;
    }
}

static std::vector<PackageInfo> loadPackageIndex() {
    std::vector<PackageInfo> packages;
    const auto cacheDirectory = JojoPaths::moduleCacheDirectory();
    std::error_code directoryError;
    fs::create_directories(cacheDirectory, directoryError);
    if (directoryError) return packages;

    std::string repositoryUrl;
    {
        std::ifstream configured(JojoPaths::moduleRepositoryUrl());
        if (configured) std::getline(configured, repositoryUrl);
        repositoryUrl = trim(repositoryUrl);
    }
    fs::path indexPath = cacheDirectory / "packages.json";
    const fs::path downloadedIndex = cacheDirectory / "packages.json.tmp";
    if (!repositoryUrl.empty() && downloadFile(repositoryUrl, downloadedIndex)) {
#ifdef _WIN32
        if (!MoveFileExW(downloadedIndex.c_str(), indexPath.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            Console::errormsg("REPOSITORY_ERROR", "Could not update the cached module index (Windows error " +
                std::to_string(GetLastError()) + ").");
            fs::remove(downloadedIndex, directoryError);
        }
#else
        fs::rename(downloadedIndex, indexPath, directoryError);
        if (directoryError) {
            fs::remove(downloadedIndex, directoryError);
            Console::errormsg("REPOSITORY_ERROR", "Could not update the cached module index.");
        }
#endif
    } else if (!repositoryUrl.empty()) {
        fs::remove(downloadedIndex, directoryError);
        Console::errormsg("REPOSITORY_ERROR", "Could not fetch module index from " + repositoryUrl +
            (fs::exists(indexPath) ? "; using the last cached index" : ""));
    }
    if (!fs::exists(indexPath)) {
        indexPath = packageDataDirectory() / "packages.json";
        if (!fs::exists(indexPath)) indexPath = packageDataDirectory() / "index.json";
    }
    if (!fs::exists(indexPath)) return packages;
    std::ifstream in(indexPath, std::ios::binary);
    if (!in) return packages;
    std::ostringstream contents;
    contents << in.rdbuf();
    if (!parsePackageIndex(contents.str(), packages)) {
        Console::errormsg("REPOSITORY_ERROR", "Module index is invalid JSON: " + indexPath.string());
        packages.clear();
        return packages;
    }
    if (!repositoryUrl.empty()) {
        const auto baseEnd = repositoryUrl.find_last_of('/');
        const std::string base = baseEnd == std::string::npos ?
            repositoryUrl : repositoryUrl.substr(0, baseEnd + 1);
        for (auto& package : packages) {
            if (package.url.find("://") == std::string::npos && !base.empty()) {
                package.url = base + package.url;
            }
        }
    } else {
        for (auto& package : packages) {
            if (package.url.find("://") == std::string::npos) {
                package.url = "file://" + (packageDataDirectory() / package.url).string();
            } else if (package.url.rfind("file://./", 0) == 0 ||
                       package.url.rfind("file://.\\", 0) == 0) {
                const std::string relativePath = package.url.substr(9);
                package.url = "file://" + (packageDataDirectory() / relativePath).string();
            }
        }
    }
    std::sort(packages.begin(), packages.end(), [](const PackageInfo& left, const PackageInfo& right) {
        const std::string leftName = toLower(left.name);
        const std::string rightName = toLower(right.name);
        if (leftName != rightName) return leftName < rightName;
        if (left.name != right.name) return left.name < right.name;
        if (left.version != right.version) return left.version < right.version;
        return left.url < right.url;
    });
    return packages;
}

static std::vector<std::string> loadInstalledPackages() {
    std::vector<std::string> installed;
    std::set<std::string> seen;
    const fs::path installedDirectory = JojoPaths::installedModulesDirectory();
    const std::vector<fs::path> installedPaths = {
        installedDirectory / "installed_packages.txt",
        installedDirectory / "installed_modules.txt"
    };
    for (const auto& installedPath : installedPaths) {
        std::ifstream in(installedPath);
        if (!in) continue;
        std::string line;
        while (std::getline(in, line)) {
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;
            const std::string normalized = toLower(line);
            if (seen.insert(normalized).second) {
                installed.push_back(normalized);
            }
        }
    }
    return installed;
}

static bool saveInstalledPackages(const std::vector<std::string>& installed) {
    const fs::path installedDirectory = JojoPaths::installedModulesDirectory();
    std::error_code error;
    fs::create_directories(installedDirectory, error);
    if (error) return false;
    const std::vector<fs::path> installedPaths = {
        installedDirectory / "installed_packages.txt",
        installedDirectory / "installed_modules.txt"
    };
    for (const auto& installedPath : installedPaths) {
        std::ofstream out(installedPath, std::ios::trunc);
        if (!out) return false;
        for (const auto& item : installed) {
            out << item << "\n";
        }
        if (!out) return false;
    }
    return true;
}

static bool isAlreadyInstalled(const std::vector<std::string>& installed, const std::string& name) {
    return std::find(installed.begin(), installed.end(), name) != installed.end();
}

static std::string toLower(const std::string& value) {
    std::string result(value);
    std::transform(result.begin(), result.end(), result.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}

static std::vector<std::string> tokenize(const std::string& line) {
    std::vector<std::string> tokens;
    std::string current;
    bool inQuotes = false;
    char quoteChar = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '\\' && i + 1 < line.size() &&
            (line[i + 1] == '"' || line[i + 1] == '\'' || line[i + 1] == '\\')) {
            current.push_back(line[++i]);
            continue;
        }
        if (inQuotes) {
            if (ch == quoteChar) {
                inQuotes = false;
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
    return tokens;
}

static fs::path resolvePackageSource(const std::string& url) {
    if (url.rfind("file://", 0) == 0) {
        std::string pathPart = url.substr(7);
        if (pathPart.rfind("./", 0) == 0 || pathPart.rfind(".\\", 0) == 0) {
            return fs::weakly_canonical(fs::current_path() / pathPart.substr(2));
        }
        return fs::weakly_canonical(pathPart);
    }
    if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) {
        return fs::path();
    }
    return fs::weakly_canonical(fs::current_path() / url);
}

static bool downloadFile(const std::string& url, const fs::path& targetPath) {
    if (url.rfind("file://", 0) == 0 || (!url.empty() && url.find("://") == std::string::npos)) {
        fs::path source = resolvePackageSource(url);
        if (!fs::exists(source)) {
            return false;
        }
        try {
            fs::create_directories(targetPath.parent_path());
            fs::copy_file(source, targetPath, fs::copy_options::overwrite_existing);
            return true;
        } catch (...) {
            return false;
        }
    }

#ifdef _WIN32
    using URLDownloadToFileAFunc = HRESULT(WINAPI*)(LPUNKNOWN, LPCSTR, LPCSTR, DWORD, void*);
    HMODULE hUrlmon = LoadLibraryA("urlmon.dll");
    if (!hUrlmon) {
        return false;
    }
    auto dllFunc = reinterpret_cast<URLDownloadToFileAFunc>(GetProcAddress(hUrlmon, "URLDownloadToFileA"));
    if (!dllFunc) {
        FreeLibrary(hUrlmon);
        return false;
    }
    HRESULT hr = dllFunc(nullptr, url.c_str(), targetPath.string().c_str(), 0, nullptr);
    FreeLibrary(hUrlmon);
    return SUCCEEDED(hr);
#else
    (void)url;
    (void)targetPath;
    return false;
#endif
}

static std::string packageFilename(const PackageInfo& package) {
    std::string filename = package.filename;
    if (filename.empty()) {
        const auto separator = package.url.find_last_of("/\\");
        filename = separator == std::string::npos ? package.url : package.url.substr(separator + 1);
        const auto query = filename.find_first_of("?#");
        if (query != std::string::npos) filename.resize(query);
    }
    if (filename.empty() || filename == "." || filename == ".." ||
        fs::path(filename).filename() != fs::path(filename)) return {};
    for (unsigned char character : filename) {
        if (!(std::isalnum(character) || character == '-' || character == '_' ||
              character == '.' || character == '+')) return {};
    }
    const std::string extension = toLower(fs::path(filename).extension().string());
    return extension == ".zip" || extension == ".pkg" ? filename : std::string();
}

static std::string parseModuleNameFromPackage(const fs::path& packagePath) {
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

static bool computeSha256(const fs::path& path, std::string& digest) {
#ifdef _WIN32
    struct HashHandles {
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;
        ~HashHandles() {
            if (hash) BCryptDestroyHash(hash);
            if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        }
    } handles;
    if (BCryptOpenAlgorithmProvider(&handles.algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return false;
    }

    ULONG objectLength = 0;
    ULONG hashLength = 0;
    ULONG resultLength = 0;
    if (BCryptGetProperty(handles.algorithm, BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&objectLength), sizeof(objectLength), &resultLength, 0) != 0 ||
        BCryptGetProperty(handles.algorithm, BCRYPT_HASH_LENGTH,
            reinterpret_cast<PUCHAR>(&hashLength), sizeof(hashLength), &resultLength, 0) != 0 ||
        hashLength != 32) {
        return false;
    }

    std::vector<UCHAR> hashObject(objectLength);
    std::vector<UCHAR> hashBytes(hashLength);
    if (BCryptCreateHash(handles.algorithm, &handles.hash, hashObject.data(), objectLength,
            nullptr, 0, 0) != 0) {
        return false;
    }

    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::vector<UCHAR> buffer(64 * 1024);
    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()),
            static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0 && BCryptHashData(handles.hash, buffer.data(),
                static_cast<ULONG>(count), 0) != 0) {
            return false;
        }
    }
    if (input.bad() ||
        BCryptFinishHash(handles.hash, hashBytes.data(), hashLength, 0) != 0) {
        return false;
    }

    std::ostringstream encoded;
    encoded << std::hex << std::setfill('0');
    for (const UCHAR byte : hashBytes) {
        encoded << std::setw(2) << static_cast<unsigned int>(byte);
    }
    digest = encoded.str();
    return true;
#else
    (void)path;
    (void)digest;
    return false;
#endif
}

static bool matchesSha256(const fs::path& path, const std::string& expected) {
    std::string actual;
    if (!computeSha256(path, actual)) return false;
    return toLower(actual) == toLower(expected);
}

static bool validateArchiveListing(const std::string& listing, const std::string& verboseListing,
    std::string& error) {
    std::istringstream members(listing);
    std::istringstream details(verboseListing);
    std::string member;
    std::string detail;
    bool containsManifest = false;
    while (std::getline(members, member)) {
        if (!member.empty() && member.back() == '\r') member.pop_back();
        if (member.empty()) continue;
        const fs::path memberPath(member);
        if (memberPath.is_absolute() || memberPath.has_root_name()) {
            error = "Archive contains an absolute path.";
            return false;
        }
        for (const auto& component : memberPath) {
            if (component == ".." || component.string().find(':') != std::string::npos) {
                error = "Archive contains a path outside its module directory.";
                return false;
            }
        }
        if (memberPath == fs::path("module.pkg") || memberPath == fs::path("./module.pkg")) {
            containsManifest = true;
        }
        if (!std::getline(details, detail) || detail.empty() ||
            (detail[0] != '-' && detail[0] != 'd')) {
            error = "Archive contains a link or unsupported file type.";
            return false;
        }
    }
    if (!containsManifest) {
        error = "Archive does not contain module.pkg at its root.";
        return false;
    }
    error.clear();
    return true;
}

static bool extractModuleArchive(const fs::path& archive, const fs::path& destination,
    std::string& error) {
    WindowsProcess::Result listing;
    if (!WindowsProcess::runCaptured("tar.exe", {"-tf", archive.string()}, "", listing, error) ||
        listing.exitCode != 0) {
        if (error.empty()) error = "tar.exe could not list the module archive.";
        return false;
    }
    WindowsProcess::Result verboseListing;
    if (!WindowsProcess::runCaptured("tar.exe", {"-tvf", archive.string()}, "", verboseListing, error) ||
        verboseListing.exitCode != 0) {
        if (error.empty()) error = "tar.exe could not inspect the module archive.";
        return false;
    }
    if (!validateArchiveListing(listing.output, verboseListing.output, error)) return false;

    WindowsProcess::Result extraction;
    if (!WindowsProcess::runCaptured("tar.exe",
            {"-xf", archive.string(), "-C", destination.string()}, "", extraction, error) ||
        extraction.exitCode != 0) {
        if (error.empty()) {
            error = "tar.exe failed to extract the module archive: " + extraction.output;
        }
        return false;
    }

    const fs::path root = fs::weakly_canonical(destination);
    for (const auto& entry : fs::recursive_directory_iterator(destination)) {
        if (entry.is_symlink()) {
            error = "Extracted archive contains a symbolic link.";
            return false;
        }
        const fs::path resolved = fs::weakly_canonical(entry.path());
        const fs::path relative = resolved.lexically_relative(root);
        if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") {
            error = "Extracted archive escaped its staging directory.";
            return false;
        }
    }
    error.clear();
    return true;
}

class ScopedDirectory {
public:
    explicit ScopedDirectory(fs::path path) : path_(std::move(path)) {}
    ~ScopedDirectory() {
        std::error_code error;
        fs::remove_all(path_, error);
        if (error) {
            Console::errormsg("IO_ERROR", "Could not clean temporary module directory: " + error.message());
        }
    }
private:
    fs::path path_;
};

void InstalatorTool::listAvailable() const {
    auto packages = loadPackageIndex();
    auto installed = loadInstalledPackages();
    Console::println("Available packages:");
    if (packages.empty()) {
        Console::println("  No packages found. Configure a repository with 'repo set <URL>'.");
        return;
    }
    for (size_t index = 0; index < packages.size(); ++index) {
        const auto& pkg = packages[index];
        Console::print("  #" + std::to_string(index + 1) + " " + pkg.name + " @ " + pkg.version + " - ");
        Console::print(pkg.description.empty() ? "No description." : pkg.description);
        if (isAlreadyInstalled(installed, pkg.name)) {
            Console::print(" [installed]");
        }
        Console::println("");
    }
}

void InstalatorTool::listInstalled() const {
    auto installed = loadInstalledPackages();
    Console::println("Installed packages:");
    if (installed.empty()) {
        Console::println("  (none)");
        return;
    }
    for (const auto& pkg : installed) {
        Console::println("  " + pkg);
    }
}

void InstalatorTool::search(const std::string& filter) const {
    auto packages = loadPackageIndex();
    if (packages.empty()) {
        Console::println("No package repository available.");
        return;
    }
    std::string query = toLower(filter);
    bool found = false;
    for (size_t index = 0; index < packages.size(); ++index) {
        const auto& pkg = packages[index];
        if (toLower(pkg.name).find(query) != std::string::npos || toLower(pkg.description).find(query) != std::string::npos) {
            Console::println("  #" + std::to_string(index + 1) + " " + pkg.name + " @ " + pkg.version + " - " + pkg.description);
            found = true;
        }
    }
    if (!found) {
        Console::println("No packages matched '" + filter + "'.");
    }
}

void InstalatorTool::showInfo(const std::string& package) const {
    auto packages = loadPackageIndex();
    for (const auto& pkg : packages) {
        if (pkg.name == package) {
            Console::println("Name: " + pkg.name);
            Console::println("Version: " + pkg.version);
            Console::println("URL: " + pkg.url);
            Console::println("Description: " + pkg.description);
            if (!pkg.entry.empty()) {
                Console::println("Entry: " + pkg.entry);
            }
            return;
        }
    }
    Console::errormsg("NO_PACKAGE", "Package '" + package + "' not found in repository.");
}

void InstalatorTool::configureRepository(const std::vector<std::string>& args) const {
    if (g_kernel && !g_kernel->canAccessRootArea()) {
        Console::errormsg("ACCES_DENIED", "Changing the module repository requires root/admin rights.");
        return;
    }
    if (args.empty() || toLower(args[0]) == "show") {
        std::ifstream configured(JojoPaths::moduleRepositoryUrl());
        std::string url;
        if (configured && std::getline(configured, url) && !trim(url).empty()) {
            Console::println("Module index: " + trim(url));
        } else {
            Console::println("No remote module index configured.");
            Console::println("Start package_server.py, then run: repo set http://127.0.0.1:8080/packages.json");
        }
        return;
    }
    if (args.size() != 2 || toLower(args[0]) != "set") {
        Console::errormsg("MISSING_ACTION", "Usage: repo show | repo set <index-url-or-GitHub-repository-url>");
        return;
    }

    std::string url = trim(args[1]);
    constexpr const char* githubPrefix = "https://github.com/";
    if (url.rfind(githubPrefix, 0) == 0) {
        std::string repositoryPath = url.substr(std::char_traits<char>::length(githubPrefix));
        while (!repositoryPath.empty() && repositoryPath.back() == '/') repositoryPath.pop_back();
        if (repositoryPath.size() >= 4 &&
            repositoryPath.substr(repositoryPath.size() - 4) == ".git") repositoryPath.resize(repositoryPath.size() - 4);
        const auto treeMarker = repositoryPath.find("/tree/");
        if (treeMarker == std::string::npos) {
            url = "https://raw.githubusercontent.com/" + repositoryPath + "/main/packages.json";
        } else {
            const std::string ownerAndRepo = repositoryPath.substr(0, treeMarker);
            const std::string branchAndPath = repositoryPath.substr(treeMarker + 6);
            const auto branchEnd = branchAndPath.find('/');
            const std::string branch = branchAndPath.substr(0, branchEnd);
            const std::string subdirectory = branchEnd == std::string::npos ? "" : branchAndPath.substr(branchEnd + 1);
            url = "https://raw.githubusercontent.com/" + ownerAndRepo + "/" + branch + "/";
            if (!subdirectory.empty()) url += subdirectory + "/";
            url += "packages.json";
        }
    }
    if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0) {
        Console::errormsg("INVALID_TARGET", "Repository URL must use HTTPS or HTTP.");
        return;
    }

    const auto repositoryFile = JojoPaths::moduleRepositoryUrl();
    std::error_code error;
    fs::create_directories(repositoryFile.parent_path(), error);
    if (error) {
        Console::errormsg("IO_ERROR", "Could not create modules directory: " + error.message());
        return;
    }
    std::ofstream output(repositoryFile, std::ios::trunc);
    if (!output) {
        Console::errormsg("IO_ERROR", "Could not save module repository URL.");
        return;
    }
    output << url << "\n";
    output.close();
    fs::remove(JojoPaths::moduleCacheDirectory() / "packages.json", error);
    Console::println("Module repository set to " + url);
}

void InstalatorTool::install(const std::vector<std::string>& args) {
    if (g_kernel && !g_kernel->canAccessRootArea()) {
        Console::errormsg("ACCES_DENIED", "Package installation requires root/admin rights.");
        return;
    }
    if (args.size() != 1) {
        Console::println("Usage: install <name|#index>");
        return;
    }

    const std::string selector = args[0];
    auto packages = loadPackageIndex();
    const PackageInfo* selected = nullptr;
    if (!selector.empty() && selector.front() == '#') {
        const std::string indexText = selector.substr(1);
        if (indexText.empty() || !std::all_of(indexText.begin(), indexText.end(),
            [](unsigned char character) { return std::isdigit(character); })) {
            Console::errormsg("INVALID_TARGET", "Use a positive catalog index such as '#2'.");
            return;
        }
        unsigned long long index = 0;
        try {
            size_t consumed = 0;
            index = std::stoull(indexText, &consumed);
            if (consumed != indexText.size()) {
                Console::errormsg("INVALID_TARGET", "Catalog index must be a positive integer.");
                return;
            }
        } catch (const std::exception&) {
            Console::errormsg("INVALID_TARGET", "Catalog index must be a positive integer.");
            return;
        }
        if (index == 0 || index > packages.size()) {
            Console::errormsg("INVALID_TARGET", "Catalog index is out of range; run 'list' to see available indexes.");
            return;
        }
        selected = &packages[static_cast<size_t>(index - 1)];
    } else {
        const std::string packageName = toLower(selector);
        for (const auto& pkg : packages) {
            if (toLower(pkg.name) == packageName) {
                selected = &pkg;
                break;
            }
        }
        if (!selected) {
            Console::errormsg("NO_PACKAGE", "Package '" + packageName + "' not found in repository.");
            return;
        }
    }
    if (!isValidPackageNameValue(selected->name) || !isValidPackageVersionValue(selected->version)) {
        Console::errormsg("INVALID_PACKAGE", "Package name or version contains unsafe characters.");
        return;
    }
    const std::string packageName = toLower(selected->name);
    const std::string filename = packageFilename(*selected);
    if (filename.empty()) {
        Console::errormsg("INVALID_PACKAGE", "Package index contains an unsafe archive filename.");
        return;
    }
    auto installed = loadInstalledPackages();
    if (isAlreadyInstalled(installed, packageName)) {
        Console::println("Package '" + packageName + "' is already installed.");
        return;
    }
    if (g_kernel && g_kernel->isModuleLoaded(packageName)) {
        Console::errormsg("ALREADY_EXISTS", "Unload the manually loaded module before installing its repository package.");
        return;
    }

    Console::println("Preparing installation of '" + selected->name + "'...");
    const fs::path packageDir = JojoPaths::installedPackageRepositoryDirectory();
    const fs::path cacheDirectory = JojoPaths::moduleCacheDirectory();
    std::error_code directoryError;
    fs::create_directories(packageDir, directoryError);
    if (directoryError) {
        Console::errormsg("IO_ERROR", "Could not create module directory: " + directoryError.message());
        return;
    }
    fs::create_directories(cacheDirectory, directoryError);
    if (directoryError) {
        Console::errormsg("IO_ERROR", "Could not create module download cache: " + directoryError.message());
        return;
    }
    const fs::path archivePath = cacheDirectory / filename;
    const fs::path moduleDirectory = packageDir / packageName;
    if (fs::exists(moduleDirectory, directoryError) || directoryError) {
        Console::errormsg("ALREADY_EXISTS", "Module directory already exists; remove it before installing.");
        return;
    }

    Console::println("Downloading package from " + selected->url + "...");
    if (!downloadFile(selected->url, archivePath)) {
        Console::errormsg("DOWNLOAD_FAILED", "Failed to download package from " + selected->url);
        fs::remove(archivePath, directoryError);
        return;
    }

    const std::string extension = toLower(fs::path(filename).extension().string());
    const bool isArchive = extension == ".zip";
    if (isArchive && (selected->sha256.size() != 64 ||
        !std::all_of(selected->sha256.begin(), selected->sha256.end(),
            [](unsigned char character) { return std::isxdigit(character) != 0; }))) {
        Console::errormsg("INVALID_PACKAGE", "ZIP packages must include a 64-character SHA-256 digest.");
        fs::remove(archivePath, directoryError);
        return;
    }
    if (!selected->sha256.empty() && !matchesSha256(archivePath, selected->sha256)) {
        std::error_code removeError;
        fs::remove(archivePath, removeError);
        Console::errormsg("INTEGRITY", "SHA-256 verification failed for package '" + selected->name + "'.");
        if (removeError) {
            Console::errormsg("IO_ERROR", "Could not remove the package that failed integrity verification: " +
                removeError.message());
        }
        return;
    }

    if (!isArchive && extension != ".pkg") {
        Console::errormsg("INVALID_PACKAGE", "Only ZIP archives and legacy .pkg manifests are supported.");
        fs::remove(archivePath, directoryError);
        return;
    }
    const auto stagingName = ".staging-" + packageName + "-" +
        std::to_string(GetCurrentProcessId()) + "-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const fs::path stagingDirectory = packageDir / stagingName;
    if (!fs::create_directory(stagingDirectory, directoryError) || directoryError) {
        Console::errormsg("IO_ERROR", "Could not create staging directory: " + directoryError.message());
        return;
    }
    ScopedDirectory stagingCleanup(stagingDirectory);
    const fs::path stagedManifest = stagingDirectory / "module.pkg";
    std::string extractionError;
    if (isArchive) {
        if (!extractModuleArchive(archivePath, stagingDirectory, extractionError)) {
            Console::errormsg("INVALID_PACKAGE", extractionError);
            return;
        }
    } else {
        fs::copy_file(archivePath, stagedManifest, fs::copy_options::overwrite_existing, directoryError);
        if (directoryError) {
            Console::errormsg("IO_ERROR", "Could not stage legacy module manifest: " + directoryError.message());
            return;
        }
    }

    const std::string parsedModuleName = parseModuleNameFromPackage(stagedManifest);
    if (parsedModuleName.empty() || parsedModuleName != packageName) {
        Console::errormsg("INVALID_PACKAGE", "Package manifest name does not match the repository entry.");
        return;
    }

    fs::rename(stagingDirectory, moduleDirectory, directoryError);
    if (directoryError) {
        Console::errormsg("IO_ERROR", "Could not move the extracted module into modules/: " +
            directoryError.message());
        return;
    }

    const fs::path installedManifest = moduleDirectory / "module.pkg";
    if (!g_kernel || !g_kernel->loadModulePackage(installedManifest.string())) {
        std::error_code removeError;
        fs::remove_all(moduleDirectory, removeError);
        Console::errormsg("INVALID_PACKAGE", "Package has no valid module manifest or its commands conflict.");
        if (removeError) {
            Console::errormsg("IO_ERROR", "Could not remove the invalid module directory: " +
                removeError.message());
        }
        return;
    }

    installed.push_back(parsedModuleName);
    if (!saveInstalledPackages(installed)) {
        g_kernel->unloadModulePublic(parsedModuleName);
        std::error_code removeError;
        fs::remove_all(moduleDirectory, removeError);
        Console::errormsg("IO_ERROR", "Failed to record installed package metadata.");
        if (removeError) {
            Console::errormsg("IO_ERROR", "Could not remove the unrecorded module directory: " +
                removeError.message());
        }
        return;
    }

    Console::println("Package '" + selected->name + "' installed to " + moduleDirectory.string() + ".");
}

void InstalatorTool::uninstall(const std::string& package) {
    if (g_kernel && !g_kernel->canAccessRootArea()) {
        Console::errormsg("ACCES_DENIED", "Package removal requires root/admin rights.");
        return;
    }
    const std::string moduleName = toLower(package);
    if (moduleName.empty()) {
        Console::println("Usage: uninstall <package>");
        return;
    }

    auto installed = loadInstalledPackages();
    installed.erase(std::remove(installed.begin(), installed.end(), moduleName), installed.end());
    if (g_kernel && g_kernel->isModuleLoaded(moduleName) &&
        !g_kernel->unloadModulePublic(moduleName)) {
        Console::errormsg("MODULE_ERROR", "Module could not be unloaded; installed-package state was retained.");
        return;
    }

    const fs::path packageDirectory = JojoPaths::installedPackageRepositoryDirectory();
    std::error_code error;
    const fs::path moduleDirectory = packageDirectory / moduleName;
    bool removedInstalledFiles = false;
    if (fs::exists(moduleDirectory, error) && !error) {
        const fs::path canonicalRoot = fs::weakly_canonical(packageDirectory, error);
        const fs::path canonicalModule = fs::weakly_canonical(moduleDirectory, error);
        const fs::path relativeModule = canonicalModule.lexically_relative(canonicalRoot);
        if (error || relativeModule.empty() || relativeModule.is_absolute() ||
            *relativeModule.begin() == ".." || fs::is_symlink(moduleDirectory)) {
            Console::errormsg("INVALID_PACKAGE", "Installed module path is outside modules/.");
            return;
        }
        fs::remove_all(moduleDirectory, error);
        if (error) {
            Console::errormsg("IO_ERROR", "Could not remove module directory: " + error.message());
            return;
        }
        removedInstalledFiles = true;
    }
    if (error) {
        Console::errormsg("IO_ERROR", "Could not inspect module directory: " + error.message());
        return;
    }
    for (const auto& entry : fs::directory_iterator(packageDirectory, error)) {
        if (error) break;
        if (!entry.is_regular_file() || entry.path().extension() != ".pkg") continue;
        if (parseModuleNameFromPackage(entry.path()) == moduleName) {
            if (!fs::remove(entry.path(), error) || error) {
                Console::errormsg("IO_ERROR", "Could not remove legacy module package: " + error.message());
                return;
            }
            removedInstalledFiles = true;
        }
    }
    if (error) {
        Console::errormsg("IO_ERROR", "Could not scan installed modules: " + error.message());
        return;
    }
    if (!saveInstalledPackages(installed)) {
        if (removedInstalledFiles) {
            Console::errormsg("IO_ERROR", "Module files were removed, but installed-package metadata could not be updated.");
        } else {
            Console::errormsg("IO_ERROR", "Failed to update installed packages list.");
        }
        return;
    }
    Console::println("Package '" + moduleName + "' has been uninstalled.");
}

void InstalatorTool::run() {
    Console::titlebar("Instalator");
    Console::println("Welcome to the Instalator Tool. Type 'help' for commands.");
    std::string input;
    while (true) {
        Console::print("instalator> ");
        std::getline(std::cin, input);
        if (input.empty()) {
            continue;
        }

        auto tokens = tokenize(input);
        if (tokens.empty()) {
            continue;
        }

        std::string command = toLower(tokens[0]);
        if (command == "exit") {
            break;
        }
        if (command == "help") {
            Console::println("Available commands:");
            Console::println("  list - List available repository packages");
            Console::println("  list installed - Show installed packages");
            Console::println("  search <term> - Search available packages");
            Console::println("  info <package> - Show package details");
            Console::println("  repo show|set <URL> - Configure the module index");
            Console::println("  install <name|#index> - Install by package name or catalog index");
            Console::println("  uninstall <package> - Remove an installed package");
            Console::println("  exit - Exit the installer");
            continue;
        }
        if (command == "list") {
            if (tokens.size() > 1 && toLower(tokens[1]) == "installed") {
                listInstalled();
            } else {
                listAvailable();
            }
            continue;
        }
        if (command == "search") {
            if (tokens.size() < 2) {
                Console::println("Usage: search <term>");
                continue;
            }
            search(tokens[1]);
            continue;
        }
        if (command == "info") {
            if (tokens.size() < 2) {
                Console::println("Usage: info <package>");
                continue;
            }
            if (command == "repo" || command == "repository") {
                configureRepository(std::vector<std::string>(tokens.begin() + 1, tokens.end()));
                continue;
            }
            showInfo(tokens[1]);
            continue;
        }
        if (command == "install") {
            install(std::vector<std::string>(tokens.begin() + 1, tokens.end()));
            continue;
        }
        if (command == "uninstall") {
            if (tokens.size() < 2) {
                Console::println("Usage: uninstall <package>");
                continue;
            }
            uninstall(tokens[1]);
            continue;
        }

        Console::errormsg("UNKNOWN_COMMAND", "Type 'help' for available commands.");
    }
}

void InstalatorTool::registerCommands(Kernel* kernel) {
    if (!kernel) return;
    kernel->addCommand("instalator", [this](const Command&){ this->run(); }, SystemState::GUEST);
    kernel->addCommand("install", [this](const Command& cmd){ this->install(cmd.args); }, SystemState::GUEST, true, "package-manager");
    kernel->addCommand("uninstall", [this](const Command& cmd){ if (cmd.args.empty()) { Console::println("Usage: uninstall <package>"); return; } this->uninstall(cmd.args[0]); }, SystemState::GUEST, true, "package-manager");
    kernel->addCommand("list", [this](const Command& cmd){ if (!cmd.args.empty() && toLower(cmd.args[0]) == "installed") { this->listInstalled(); } else { this->listAvailable(); } }, SystemState::GUEST);
    kernel->addCommand("search", [this](const Command& cmd){ if (cmd.args.empty()) { Console::println("Usage: search <term>"); return; } this->search(cmd.args[0]); }, SystemState::GUEST);
    kernel->addCommand("info", [this](const Command& cmd){ if (cmd.args.empty()) { Console::println("Usage: info <package>"); return; } this->showInfo(cmd.args[0]); }, SystemState::GUEST);
    kernel->addCommand("repo", [this](const Command& cmd){ this->configureRepository(cmd.args); }, SystemState::GUEST, true, "package-manager");
}
