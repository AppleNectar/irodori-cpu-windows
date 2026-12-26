#include "update.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#include "subprocess.h"
#include "release-keys.h"
#include "release.h"
#include "version.h"

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace irodori {

namespace {

constexpr const char * kRepository = IRODORI_RELEASE_REPOSITORY;

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

std::vector<int> numbers(const std::string & version) {
    const size_t dash = version.find('-');
    const std::string core = version.substr(0, dash);
    std::vector<int> out;
    size_t at = 0;
    while (at < core.size()) {
        const size_t dot = core.find('.', at);
        out.push_back(std::stoi(core.substr(at, dot - at)));
        if (dot == std::string::npos) break;
        at = dot + 1;
    }
    int rev = 0;
    if (dash != std::string::npos) {
        const size_t dot = version.find('.', dash + 1);
        if (dot != std::string::npos && dot + 1 < version.size()) rev = std::stoi(version.substr(dot + 1));
    }
    out.push_back(rev);
    return out;
}

// The latest release's version: where /releases/latest redirects, which needs no API and no token.
std::string latest() {
    if (!on_path("curl")) throw std::runtime_error("curl is needed to find the latest release");
    const std::string url = std::string("https://github.com/") + kRepository + "/releases/latest";
#if defined(_WIN32)
    constexpr const char * kNullDevice = "NUL";
#else
    constexpr const char * kNullDevice = "/dev/null";
#endif
    const Finished f =
        run({"curl", "-fsLI", "--proto", "=https", "--proto-redir", "=https", "-o", kNullDevice, "-w", "%{url_effective}", url}, true, true);
    const size_t tag = f.out.rfind("/v");
    const std::string version = tag == std::string::npos ? std::string() : trimmed(f.out.substr(tag + 2));
    if (f.code != 0 || !is_version(version)) throw std::runtime_error("cannot read the latest release from " + url);
    return version;
}

// This binary's path, its links resolved. macOS has no /proc, and update there refused an install.sh install as put
// elsewhere (2026-12-16).
fs::path executable(std::error_code & e) {
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) {
        e = std::make_error_code(std::errc::no_such_file_or_directory);
        return {};
    }
    path.resize(std::strlen(path.c_str()));
    return fs::canonical(path, e);
#elif defined(_WIN32)
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD) buf.size());
        if (n == 0) {
            e = std::make_error_code(std::errc::no_such_file_or_directory);
            return {};
        }
        if (n < buf.size()) {
            buf.resize(n);
            return fs::canonical(fs::path(buf), e);
        }
        buf.resize(buf.size() * 2);
    }
#else
    return fs::canonical("/proc/self/exe", e);
#endif
}

// The installer's folder of this binary, ~/.local/share/irodori-cpu/<version>/ (or %LOCALAPPDATA%\irodori-cpu-windows on
// Windows), or empty when it was put elsewhere.
fs::path installed_root() {
    std::error_code e;
    const fs::path self = executable(e);
    if (e) return {};
#if defined(_WIN32)
    const DWORD needed = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (needed == 0) return {};
    std::wstring val(needed, L'\0');
    const DWORD got = GetEnvironmentVariableW(L"LOCALAPPDATA", val.data(), needed);
    if (got == 0 || got >= needed) return {};
    val.resize(got);
    const fs::path root = fs::weakly_canonical(fs::path(val) / "irodori-cpu-windows" / "versions", e);
    return self.parent_path().parent_path() == root ? root : fs::path();
#else
    const char * home = std::getenv("HOME");
    if (!home) return {};
    const fs::path root = fs::weakly_canonical(fs::path(home) / ".local" / "share" / "irodori-cpu", e);
    return self.parent_path().parent_path() == root ? root : fs::path();
#endif
}

}  // namespace

int update(int argc, char ** argv) {
    bool check = false;
    for (int i = 2; i < argc; i++) {
        if (std::string(argv[i]) == "--check") {
            check = true;
        } else {
            throw std::runtime_error(std::string("there is no option ") + argv[i] + "; the option is --check");
        }
    }
    const std::string newest = latest();
    const std::string current = IRODORI_CPU_VERSION;
    if (numbers(newest) == numbers(current)) {
        std::fprintf(stderr, "irodori-cpu %s is the latest release\n", current.c_str());
        return 0;
    }
    if (numbers(newest) < numbers(current)) {
        std::fprintf(stderr, "irodori-cpu %s is newer than the latest release, %s; nothing to update\n", current.c_str(), newest.c_str());
        return 0;
    }
    if (check) {
        std::fprintf(stderr, "irodori-cpu %s is out (this is %s); irodori-cpu update installs it\n", newest.c_str(), current.c_str());
        return 0;
    }
    if (installed_root().empty()) {
        throw std::runtime_error("irodori-cpu " + newest + " is out, and this irodori-cpu was not put in place by install.sh, so it is left as "
                                 "it is: run install.sh, or pull and build again");
    }
    std::fprintf(stderr, "irodori-cpu %s is out (this is %s); installing it\n", newest.c_str(), current.c_str());
    const ReleaseSource source{std::string("https://github.com/") + kRepository + "/releases/download", "=https", parse_signing_keys(kReleaseKeys)};
    const fs::path root = installed_root();
#if defined(_WIN32)
    const fs::path bin = root.parent_path() / "bin";
#else
    const fs::path bin = fs::path(std::getenv("HOME")) / ".local" / "bin";
#endif
    const std::string signer = install_release(source, newest, root, bin);
    std::fprintf(stderr, "Installed irodori-cpu %s, signed with the key %s, in %s.\n", newest.c_str(), signer.c_str(), root.u8string().c_str());
    return 0;
}

}  // namespace irodori
