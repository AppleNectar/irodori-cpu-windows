#include "release.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "subprocess.h"
#include "sha256.h"

namespace fs = std::filesystem;

namespace irodori {

namespace {

[[noreturn]] void refuse(const std::string & why) {
    throw std::runtime_error(why + "; nothing was changed");
}

// A folder made beside the installed versions, so that the unpacked release is renamed into place on one file
// system, and removed with whatever is left in it.
class Work {
public:
    explicit Work(const fs::path & root) {
#if defined(_WIN32)
        std::random_device rd;
        for (int attempt = 0; attempt < 64; attempt++) {
            const uint64_t r0 = ((uint64_t) rd() << 32) | rd();
            const uint64_t r1 = ((uint64_t) rd() << 32) | rd();
            char suffix[33];
            std::snprintf(suffix, sizeof suffix, "%016llx%016llx", (unsigned long long) r0, (unsigned long long) r1);
            const fs::path candidate = root / (std::string(".update-") + suffix);
            std::error_code e;
            if (fs::create_directory(candidate, e) && !e) {
                path_ = candidate;
                return;
            }
        }
        refuse("cannot make a folder in " + root.u8string());
#else
        std::string pattern = (root / ".update-XXXXXX").string();
        if (!mkdtemp(pattern.data())) refuse("cannot make a folder in " + root.string());
        path_ = pattern;
#endif
    }
    ~Work() {
        std::error_code e;
        fs::remove_all(path_, e);
    }
    Work(const Work &) = delete;
    Work & operator=(const Work &) = delete;
    const fs::path & path() const { return path_; }

private:
    fs::path path_;
};

std::string read_file(const fs::path & path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string file_sha256(const fs::path & path) {
    std::ifstream in(path, std::ios::binary);
    Sha256 h;
    char buffer[1 << 16];
    while (in.read(buffer, sizeof buffer) || in.gcount() > 0) h.update(buffer, (size_t) in.gcount());
    return h.hex();
}

void fetch(const ReleaseSource & source, const std::string & url, const fs::path & to, const std::string & failure = "") {
    const Finished f = run({"curl", "-fsSL", "--proto", source.protocols, "--proto-redir", source.protocols, "-o", to.u8string(), url}, false);
    if (f.code != 0) refuse(failure.empty() ? "cannot download " + url : failure);
}

// The SHA-256 SHA256SUMS gives `name`, in sha256sum's format; the name carries the version, so the list of another
// release does not vouch for this one's archive.
std::string listed(const std::string & sums, const std::string & name) {
    std::string found;
    std::istringstream lines(sums);
    for (std::string line; std::getline(lines, line);) {
        if (line.size() < 66 || line[64] != ' ' || (line[65] != ' ' && line[65] != '*')) continue;
        if (line.substr(66) != name) continue;
        if (!found.empty()) refuse("SHA256SUMS lists " + name + " twice");
        found = line.substr(0, 64);
    }
    if (found.empty()) refuse("SHA256SUMS does not list " + name + ", so the release has no archive for this system");
    return found;
}

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

}  // namespace

bool is_version(const std::string & s) {
    const size_t dash = s.find('-');
    const std::string core = s.substr(0, dash);
    int parts = 0, digits = 0;
    for (char c : core) {
        if (c >= '0' && c <= '9') {
            if (++digits > 9) return false;
        } else if (c == '.' && digits > 0) {
            parts++;
            digits = 0;
        } else {
            return false;
        }
    }
    if (parts != 2 || digits == 0) return false;
    if (dash == std::string::npos) return true;
    // Optional fork suffix such as -win.1: ASCII letters/digits, then '.' and digits.
    const std::string suffix = s.substr(dash + 1);
    const size_t dot = suffix.find('.');
    if (dot == std::string::npos || dot == 0 || dot > 16 || dot + 1 >= suffix.size()) return false;
    for (size_t i = 0; i < dot; i++) {
        const char c = suffix[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    }
    int rev_digits = 0;
    for (size_t i = dot + 1; i < suffix.size(); i++) {
        const char c = suffix[i];
        if (c < '0' || c > '9' || ++rev_digits > 9) return false;
    }
    return rev_digits > 0;
}

const char * release_platform() {
#if defined(__linux__) && defined(__x86_64__)
    return "linux-x64";
#elif defined(__linux__) && defined(__aarch64__)
    return "linux-arm64";
#elif defined(__APPLE__) && defined(__aarch64__)
    return "macos-arm64";
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    return "windows-x64";
#elif defined(_WIN32) && (defined(_M_ARM64) || defined(__aarch64__))
    return "windows-arm64";
#else
    return "";
#endif
}

std::string install_release(const ReleaseSource & source, const std::string & version, const fs::path & root, const fs::path & bin) {
    if (!is_version(version)) refuse("\"" + version + "\" is not a release's version");
    if (source.keys.empty()) refuse("this irodori-cpu was built without the keys releases are signed with");
    if (source.platform.empty()) refuse("no release is made for this system; pull and build again");
    if (!on_path("curl")) refuse("curl is needed to download the release");
    if (!on_path("tar")) refuse("tar is needed to unpack the release");
    fs::create_directories(root);
    const Work work(root);
    const std::string name = "irodori-cpu-" + version + "-" + source.platform;
    const std::string url = source.base + "/v" + version + "/";

    fetch(source, url + "SHA256SUMS", work.path() / "SHA256SUMS");
    fetch(source, url + "SHA256SUMS.sig", work.path() / "SHA256SUMS.sig",
          "release " + version + " has no signature (" + url + "SHA256SUMS.sig cannot be downloaded); do not install it another "
          "way, and see https://github.com/nyosegawa/irodori-cpu");
    const std::string sums = read_file(work.path() / "SHA256SUMS");
    std::string signer;
    try {
        signer = verify_signature(sums, read_file(work.path() / "SHA256SUMS.sig"), kReleaseNamespace, source.keys);
    } catch (const std::runtime_error & e) {
        refuse("release " + version + "'s SHA256SUMS.sig does not hold (" + e.what() +
               "); do not install it another way, and see https://github.com/nyosegawa/irodori-cpu");
    }
    const std::string expected = listed(sums, name + ".tar.gz");

    const fs::path archive = work.path() / (name + ".tar.gz");
    fetch(source, url + name + ".tar.gz", archive);
    const std::string actual = file_sha256(archive);
    if (actual != expected) refuse("the SHA-256 of " + name + ".tar.gz is " + actual + ", not the signed " + expected);

    const fs::path unpacked = work.path() / "unpacked";
    fs::create_directory(unpacked);
#if defined(_WIN32)
    if (run({"tar", "-xzf", archive.u8string(), "-C", unpacked.u8string()}, false).code != 0) {
        refuse("cannot unpack " + name + ".tar.gz");
    }
#else
    if (run({"tar", "-xzf", archive.string(), "-C", unpacked.string(), "--no-same-owner"}, false).code != 0) {
        refuse("cannot unpack " + name + ".tar.gz");
    }
#endif
    const bool windows_pkg = source.platform.rfind("windows-", 0) == 0;
    const std::string bin_name = windows_pkg ? "irodori-cpu-windows.exe" : "irodori-cpu";
    const std::string version_prefix = windows_pkg ? "irodori-cpu-windows " : "irodori-cpu ";
    const fs::path folder = unpacked / name;
    const fs::path binary = folder / bin_name;
    if (!fs::is_regular_file(binary) || fs::is_symlink(binary)) refuse(name + ".tar.gz has no " + name + "/" + bin_name);
    const Finished started = run({binary.u8string(), "--version"}, true, true);
    if (started.code != 0 || trimmed(started.out) != version_prefix + version) {
        refuse("the unpacked " + bin_name + " says \"" + trimmed(started.out) + "\", not " + version_prefix + version);
    }

    // The link is made beside the old one and renamed over it, so that irodori-cpu is never missing from PATH.
    const fs::path target = root / version;
    const fs::path link = bin / bin_name;
#if defined(_WIN32)
    const unsigned long pid = GetCurrentProcessId();
#else
    const int pid = (int) getpid();
#endif
    const fs::path next = bin / ("." + bin_name + "." + std::to_string(pid));
    std::error_code e;
#if defined(_WIN32)
    if (fs::exists(target, e)) refuse(bin_name + " " + version + " is installed already");
    fs::rename(folder, target);
    const fs::path old = bin / (bin_name + ".old");
    bool moved_old = false;
    try {
        fs::create_directories(bin);
        fs::remove(next, e);
        fs::copy_file(target / bin_name, next, fs::copy_options::overwrite_existing);
        fs::remove(old, e);
        if (fs::exists(link, e)) {
            fs::rename(link, old);
            moved_old = true;
        }
        fs::rename(next, link);
        fs::remove(old, e);
    } catch (const fs::filesystem_error & failed) {
        if (moved_old && !fs::exists(link, e)) fs::rename(old, link, e);
        fs::remove(next, e);
        fs::remove_all(target, e);
        refuse(std::string("cannot install ") + link.u8string() + ": " + failed.what());
    }
#else
    if (fs::read_symlink(link, e) == target / bin_name) refuse("irodori-cpu " + version + " is installed already");
    fs::remove_all(target);
    fs::rename(folder, target);
    try {
        fs::create_directories(bin);
        fs::remove(next, e);
        fs::create_symlink(target / bin_name, next);
        fs::rename(next, link);
    } catch (const fs::filesystem_error & failed) {
        fs::remove(next, e);
        fs::remove_all(target, e);
        refuse(std::string("cannot link ") + link.string() + ": " + failed.what());
    }
#endif

    for (const fs::directory_entry & entry : fs::directory_iterator(root)) {
        const std::string other = entry.path().filename().string();
        if (is_version(other) && other != version) {
            fs::remove_all(entry.path(), e);
            if (!e) std::fprintf(stderr, "Removed %s, which %s replaces.\n", other.c_str(), version.c_str());
        }
    }
    return signer;
}

}  // namespace irodori
