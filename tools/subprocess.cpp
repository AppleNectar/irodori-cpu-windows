#include "subprocess.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char ** environ;
#endif

namespace irodori {

#if defined(_WIN32)
namespace {

std::wstring utf8_to_wide(const std::string & s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t) n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int) s.size(), w.data(), n);
    return w;
}

std::wstring quote_arg(const std::wstring & arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        } else if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

std::wstring resolve_program(const std::wstring & prog) {
    if (prog.empty() || prog.find(L'\0') != std::wstring::npos) return {};
    if (prog.find_first_of(L"/\\:") != std::wstring::npos) return prog;
    // Search only explicit absolute directories in PATH (never CWD, which SearchPathW(nullptr, ...) searches first).
    const DWORD path_len = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (path_len == 0) return {};
    std::wstring path_env(path_len, L'\0');
    const DWORD got_path = GetEnvironmentVariableW(L"PATH", path_env.data(), path_len);
    if (got_path == 0 || got_path >= path_len) return {};
    path_env.resize(got_path);
    for (size_t at = 0; at <= path_env.size();) {
        const size_t sep = std::min(path_env.find(L';', at), path_env.size());
        std::wstring dir = path_env.substr(at, sep - at);
        at = sep + 1;
        if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') dir = dir.substr(1, dir.size() - 2);
        const bool absolute = (dir.size() >= 3 && dir[1] == L':' && (dir[2] == L'\\' || dir[2] == L'/')) ||
                              (dir.size() >= 2 && dir[0] == L'\\' && dir[1] == L'\\');
        if (!absolute) continue;
        const DWORD needed = SearchPathW(dir.c_str(), prog.c_str(), L".exe", 0, nullptr, nullptr);
        if (needed == 0) continue;
        std::wstring found(needed, L'\0');
        const DWORD got = SearchPathW(dir.c_str(), prog.c_str(), L".exe", needed, found.data(), nullptr);
        if (got > 0 && got < needed) {
            found.resize(got);
            return found;
        }
    }
    return {};
}

}  // namespace

Finished run(const std::vector<std::string> & args, bool capture, bool quiet) {
    Finished f;
    if (args.empty()) return f;
    for (const std::string & a : args) {
        if (a.find('\0') != std::string::npos) return f;
    }

    const std::wstring app = resolve_program(utf8_to_wide(args[0]));
    if (app.empty()) return f;

    std::wstring cmdline;
    for (size_t i = 0; i < args.size(); i++) {
        if (i) cmdline.push_back(L' ');
        cmdline += quote_arg(i == 0 ? app : utf8_to_wide(args[i]));
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE nul_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE nul_err = quiet ? CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr)
                           : INVALID_HANDLE_VALUE;
    HANDLE pipe_read = nullptr, pipe_write = nullptr;
    if (capture) {
        if (!CreatePipe(&pipe_read, &pipe_write, &sa, 0)) {
            if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);
            if (nul_err != INVALID_HANDLE_VALUE) CloseHandle(nul_err);
            return f;
        }
        SetHandleInformation(pipe_read, HANDLE_FLAG_INHERIT, 0);
    }

    HANDLE inherited_err = INVALID_HANDLE_VALUE;
    HANDLE std_err = GetStdHandle(STD_ERROR_HANDLE);
    if (std_err != INVALID_HANDLE_VALUE && std_err != nullptr) {
        DuplicateHandle(GetCurrentProcess(), std_err, GetCurrentProcess(), &inherited_err, 0, TRUE, DUPLICATE_SAME_ACCESS);
    }

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul_in != INVALID_HANDLE_VALUE ? nul_in : GetStdHandle(STD_INPUT_HANDLE);
    si.StartupInfo.hStdOutput = capture ? pipe_write : (inherited_err != INVALID_HANDLE_VALUE ? inherited_err : std_err);
    si.StartupInfo.hStdError = quiet ? nul_err : (inherited_err != INVALID_HANDLE_VALUE ? inherited_err : std_err);

    // Explicitly limit inherited handles to only the stdio handles for this child process.
    HANDLE inherit_list[3];
    DWORD inherit_count = 0;
    auto add_inherit = [&](HANDLE h) {
        if (!h || h == INVALID_HANDLE_VALUE) return;
        for (DWORD i = 0; i < inherit_count; i++) {
            if (inherit_list[i] == h) return;
        }
        inherit_list[inherit_count++] = h;
    };
    add_inherit(si.StartupInfo.hStdInput);
    add_inherit(si.StartupInfo.hStdOutput);
    add_inherit(si.StartupInfo.hStdError);

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<char> attr_buf(attr_size);
    bool has_attr_list = false;
    DWORD flags = 0;
    if (inherit_count > 0 && attr_size > 0) {
        auto * attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
        if (InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size) &&
            UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit_list,
                                      inherit_count * sizeof(HANDLE), nullptr, nullptr)) {
            si.lpAttributeList = attr_list;
            flags |= EXTENDED_STARTUPINFO_PRESENT;
            has_attr_list = true;
        }
    }

    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(app.c_str(), cmdline.data(), nullptr, nullptr, TRUE, flags, nullptr, nullptr,
                                   &si.StartupInfo, &pi);

    if (has_attr_list) DeleteProcThreadAttributeList(si.lpAttributeList);
    if (nul_in != INVALID_HANDLE_VALUE) CloseHandle(nul_in);
    if (nul_err != INVALID_HANDLE_VALUE) CloseHandle(nul_err);
    if (inherited_err != INVALID_HANDLE_VALUE) CloseHandle(inherited_err);
    if (pipe_write) CloseHandle(pipe_write);

    if (!ok) {
        if (pipe_read) CloseHandle(pipe_read);
        return f;
    }

    if (capture) {
        char buffer[4096];
        DWORD n = 0;
        while (ReadFile(pipe_read, buffer, sizeof buffer, &n, nullptr) && n > 0) {
            f.out.append(buffer, (size_t) n);
        }
        CloseHandle(pipe_read);
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    if (GetExitCodeProcess(pi.hProcess, &code)) f.code = (int) code;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return f;
}

bool on_path(const std::string & program) {
    return !resolve_program(utf8_to_wide(program)).empty();
}

#else

Finished run(const std::vector<std::string> & args, bool capture, bool quiet) {
    Finished f;
    int pipe_fds[2] = {-1, -1};
    if (capture && pipe(pipe_fds) != 0) return f;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    if (capture) {
        posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], 1);
        posix_spawn_file_actions_addclose(&actions, pipe_fds[0]);
        posix_spawn_file_actions_addclose(&actions, pipe_fds[1]);
    } else {
        posix_spawn_file_actions_adddup2(&actions, 2, 1);
    }
    if (quiet) posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    std::vector<char *> argv;
    for (const std::string & a : args) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int spawned = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (capture) close(pipe_fds[1]);
    if (spawned != 0) {
        if (capture) close(pipe_fds[0]);
        return f;
    }
    if (capture) {
        char buffer[4096];
        for (ssize_t n; (n = read(pipe_fds[0], buffer, sizeof buffer)) != 0;) {
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) break;
            f.out.append(buffer, (size_t) n);
        }
        close(pipe_fds[0]);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    f.code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    return f;
}

bool on_path(const std::string & program) {
    const char * path = std::getenv("PATH");
    if (!path) return false;
    const std::string all = path;
    for (size_t at = 0; at <= all.size();) {
        const size_t end = std::min(all.find(':', at), all.size());
        const std::string candidate = (end > at ? all.substr(at, end - at) : std::string(".")) + "/" + program;
        if (access(candidate.c_str(), X_OK) == 0) return true;
        at = end + 1;
    }
    return false;
}

#endif

}  // namespace irodori
