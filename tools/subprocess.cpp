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
    if (prog.find_first_of(L"/\\:") != std::wstring::npos) return prog;
    DWORD needed = SearchPathW(nullptr, prog.c_str(), L".exe", 0, nullptr, nullptr);
    if (needed == 0) return {};
    std::wstring found(needed, L'\0');
    DWORD got = SearchPathW(nullptr, prog.c_str(), L".exe", needed, found.data(), nullptr);
    if (got == 0 || got >= needed) return {};
    found.resize(got);
    return found;
}

}  // namespace

Finished run(const std::vector<std::string> & args, bool capture, bool quiet) {
    Finished f;
    if (args.empty()) return f;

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

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul_in != INVALID_HANDLE_VALUE ? nul_in : GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = capture ? pipe_write : (inherited_err != INVALID_HANDLE_VALUE ? inherited_err : std_err);
    si.hStdError = quiet ? nul_err : (inherited_err != INVALID_HANDLE_VALUE ? inherited_err : std_err);

    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(app.c_str(), cmdline.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);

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
