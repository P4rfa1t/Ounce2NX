#include "proc.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace o2n::gui
{
namespace {
std::mutex& spawnLock()
{
    static std::mutex m;
    return m;
}
} // namespace

bool Process::cancellationExpired()
{
    std::lock_guard<std::mutex> lock(lifecycle);
    if (!stopRequested || std::chrono::steady_clock::now() - stopAt <
                              std::chrono::milliseconds(500)) {
        return false;
    }
#ifdef _WIN32
    if (job) {
        TerminateJobObject(job, 1);
    }
#else
    if (pid > 0) {
        kill(-pid, SIGKILL);
    }
#endif
    return true;
}

#ifdef _WIN32
namespace
{
std::wstring wide(const std::string& s)
{
    if (s.empty()) {
        return {};
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// One argument quoted the way the C runtime's argv parser reads it back.
void quote(std::wstring& cmd, const std::wstring& arg)
{
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd += L'"';
    for (size_t i = 0;; i++) {
        size_t slashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            i++;
            slashes++;
        }
        if (i == arg.size()) {
            cmd.append(slashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            cmd.append(slashes * 2 + 1, L'\\');
        } else {
            cmd.append(slashes, L'\\');
        }
        cmd += arg[i];
    }
    cmd += L'"';
}

std::string lastError()
{
    DWORD e = GetLastError();
    wchar_t* msg = nullptr;
    DWORD len = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                  FORMAT_MESSAGE_IGNORE_INSERTS,
                              nullptr, e, 0, (LPWSTR)&msg, 0, nullptr);
    std::string out = "error " + std::to_string(e);
    if (msg) {
        int n = WideCharToMultiByte(CP_UTF8, 0, msg, (int)len, nullptr, 0, nullptr, nullptr);
        std::string t(n, '\0');
        if (n > 0) {
            WideCharToMultiByte(CP_UTF8, 0, msg, (int)len, t.data(), n, nullptr, nullptr);
        }
        LocalFree(msg);
        while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) {
            t.pop_back();
        }
        out = t + " (" + out + ")";
    }
    return out;
}
}

Process::~Process()
{
    stop();
    if (out) {
        CloseHandle(out);
    }
    if (process) {
        CloseHandle(process);
    }
    if (job) {
        CloseHandle(job);
    }
}

bool Process::start(const std::vector<std::string>& argv, const EnvList& env, std::string& error,
                    const std::string& cwd)
{
    if (argv.empty()) {
        error = "nothing to start";
        return false;
    }
    // The environment block: this process's, with `env` applied, sorted as
    // Windows expects (names compared without case).
    std::vector<std::wstring> vars;
    if (wchar_t* block = GetEnvironmentStringsW()) {
        for (wchar_t* p = block; *p; p += wcslen(p) + 1) {
            vars.emplace_back(p);
        }
        FreeEnvironmentStringsW(block);
    }
    for (const auto& kv : env) {
        std::wstring name = wide(kv.first);
        vars.erase(std::remove_if(vars.begin(), vars.end(),
                                  [&](const std::wstring& v) {
                                      return v.size() > name.size() && v[name.size()] == L'=' &&
                                             _wcsnicmp(v.c_str(), name.c_str(), name.size()) == 0;
                                  }),
                   vars.end());
        if (!kv.second.empty()) {
            vars.push_back(name + L"=" + wide(kv.second));
        }
    }
    std::sort(vars.begin(), vars.end(), [](const std::wstring& a, const std::wstring& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    });
    std::wstring block;
    for (const auto& v : vars) {
        block += v;
        block += L'\0';
    }
    block += L'\0';

    std::wstring cmd;
    for (size_t i = 0; i < argv.size(); i++) {
        if (i) {
            cmd += L' ';
        }
        quote(cmd, wide(argv[i]));
    }

    // One start at a time: the pipe's write end is inheritable until it is
    // closed below, and a program another thread starts meanwhile would
    // hold it, so this one's output would not end until that one does.
    std::lock_guard<std::mutex> once(spawnLock());
    SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        error = "no pipe: " + lastError();
        return false;
    }
    if (!SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0)) {
        error = "could not configure the output pipe: " + lastError();
        CloseHandle(rd);
        CloseHandle(wr);
        return false;
    }
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, 0, nullptr);
    if (nul == INVALID_HANDLE_VALUE) {
        error = "could not open NUL: " + lastError();
        CloseHandle(rd);
        CloseHandle(wr);
        return false;
    }

    HANDLE childJob = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {};
    // A shader pack build leaves the job on purpose (it outlives the app).
    li.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
    if (!childJob ||
        !SetInformationJobObject(childJob, JobObjectExtendedLimitInformation, &li, sizeof(li))) {
        error = "could not configure the process job: " + lastError();
        if (childJob) {
            CloseHandle(childJob);
        }
        CloseHandle(nul);
        CloseHandle(rd);
        CloseHandle(wr);
        return false;
    }

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi = {};
    std::wstring dir = wide(cwd);
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                             CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | CREATE_SUSPENDED,
                             block.data(), cwd.empty() ? nullptr : dir.c_str(), &si, &pi);
    std::string why = ok ? "" : lastError();
    CloseHandle(wr);
    CloseHandle(nul);
    if (!ok) {
        CloseHandle(rd);
        CloseHandle(childJob);
        error = "could not start " + argv[0] + ": " + why;
        return false;
    }
    const char* failed = nullptr;
    if (!AssignProcessToJobObject(childJob, pi.hProcess)) {
        failed = "could not assign the process job: ";
    } else if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
        failed = "could not resume the process: ";
    }
    if (failed) {
        error = failed + lastError();
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(childJob);
        CloseHandle(rd);
        return false;
    }
    CloseHandle(pi.hThread);
    {
        std::lock_guard<std::mutex> lock(lifecycle);
        job = childJob;
        process = pi.hProcess;
        if (stopRequested && !TerminateJobObject(job, 1)) {
            TerminateProcess(process, 1);
        }
    }
    out = rd;
    return true;
}

bool Process::readLine(std::string& line)
{
    for (;;) {
        if (cancellationExpired()) {
            buf.clear();
            return false;
        }
        size_t nl = buf.find('\n');
        if (nl != std::string::npos) {
            line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            return true;
        }
        if (eof || !out) {
            if (buf.empty()) {
                return false;
            }
            line.swap(buf);
            buf.clear();
            return true;
        }
        DWORD available = 0;
        if (cancellationExpired() || !PeekNamedPipe(out, nullptr, 0, nullptr, &available, nullptr)) {
            eof = true;
            continue;
        }
        if (!available) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        char chunk[4096];
        DWORD n = 0;
        if (!ReadFile(out, chunk, std::min<DWORD>(sizeof(chunk), available), &n, nullptr) || n == 0) {
            eof = true;
            continue;
        }
        buf.append(chunk, n);
    }
}

int Process::wait()
{
    if (!process) {
        return -1;
    }
    DWORD code = 0;
    if (WaitForSingleObject(process, INFINITE) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(process, &code)) {
        return -1;
    }
    return (int)code;
}

void Process::stop()
{
    std::lock_guard<std::mutex> lock(lifecycle);
    if (!stopRequested) {
        stopAt = std::chrono::steady_clock::now();
    }
    stopRequested = true;
    if (process && (!job || !TerminateJobObject(job, 1))) {
        TerminateProcess(process, 1);
    }
}

#else

Process::~Process()
{
    if (fd >= 0) {
        close(fd);
    }
    stop();
    wait();
}

bool Process::start(const std::vector<std::string>& argv, const EnvList& env, std::string& error,
                    const std::string& cwd)
{
    if (argv.empty()) {
        error = "nothing to start";
        return false;
    }
    // All of it is built before the spawn: nothing is allocated in the child.
    std::vector<std::string> vars;
    for (char** e = environ; e && *e; e++) {
        vars.emplace_back(*e);
    }
    for (const auto& kv : env) {
        std::string prefix = kv.first + "=";
        vars.erase(std::remove_if(vars.begin(), vars.end(),
                                  [&](const std::string& v) { return v.rfind(prefix, 0) == 0; }),
                   vars.end());
        if (!kv.second.empty()) {
            vars.push_back(prefix + kv.second);
        }
    }
    std::vector<char*> envp, args;
    for (auto& v : vars) {
        envp.push_back(v.data());
    }
    envp.push_back(nullptr);
    std::vector<std::string> argCopy(argv);
    for (auto& a : argCopy) {
        args.push_back(a.data());
    }
    args.push_back(nullptr);

    // One start at a time, and the pipe closed in every other program: a
    // program another thread starts meanwhile would otherwise hold this
    // one's write end, so its output would not end until that one does.
    std::lock_guard<std::mutex> once(spawnLock());
    int fds[2];
    if (pipe(fds) != 0) {
        error = std::string("no pipe: ") + std::strerror(errno);
        return false;
    }
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    if (!cwd.empty()) {
#if defined(__APPLE__) || (defined(__GLIBC__) && (__GLIBC__ > 2 || __GLIBC_MINOR__ >= 29))
        posix_spawn_file_actions_addchdir_np(&fa, cwd.c_str());
#else
        posix_spawn_file_actions_destroy(&fa);
        close(fds[0]);
        close(fds[1]);
        error = "this system cannot start a program in another folder";
        return false;
#endif
    }
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // Its own process group, so stop() reaches what it starts.
    short flags = POSIX_SPAWN_SETPGROUP;
#ifdef __APPLE__
    // The files and pipes the rest of the app has open stay out of it (a
    // file picker's: portable-file-dialogs starts osascript).
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    posix_spawnattr_setflags(&attr, flags);
    posix_spawnattr_setpgroup(&attr, 0);
    pid_t child = -1;
    int rc = posix_spawnp(&child, args[0], &fa, &attr, args.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        error = "could not start " + argv[0] + ": " + std::strerror(rc);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(lifecycle);
        pid = child;
        if (stopRequested) {
            kill(-pid, SIGTERM);
        }
    }
    fd = fds[0];
    return true;
}

bool Process::readLine(std::string& line)
{
    for (;;) {
        if (cancellationExpired()) {
            buf.clear();
            return false;
        }
        size_t nl = buf.find('\n');
        if (nl != std::string::npos) {
            line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            return true;
        }
        if (eof || fd < 0) {
            if (buf.empty()) {
                return false;
            }
            line.swap(buf);
            buf.clear();
            return true;
        }
        if (cancellationExpired()) {
            eof = true;
            continue;
        }
        struct pollfd ready = {fd, POLLIN, 0};
        int polled = poll(&ready, 1, 10);
        if (polled == 0 || (polled < 0 && errno == EINTR)) {
            continue;
        }
        if (polled < 0) {
            eof = true;
            continue;
        }
        char chunk[4096];
        ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            eof = true;
            continue;
        }
        buf.append(chunk, (size_t)n);
    }
}

int Process::wait()
{
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(lifecycle);
            if (pid <= 0) {
                return -1;
            }
            // Keep the group leader unreaped during the grace period so its
            // process-group ID cannot be reused before escalation.
            bool grace = stopRequested && std::chrono::steady_clock::now() - stopAt <
                                              std::chrono::milliseconds(500);
            if (stopRequested && !grace) {
                kill(-pid, SIGKILL);
            }
            int status = 0;
            pid_t result = grace ? 0 : waitpid(pid, &status, WNOHANG);
            if (result == pid) {
                pid = -1;
                return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            }
            if (result < 0 && errno != EINTR) {
                pid = -1;
                return -1;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void Process::stop()
{
    std::lock_guard<std::mutex> lock(lifecycle);
    if (!stopRequested) {
        stopAt = std::chrono::steady_clock::now();
    }
    stopRequested = true;
    if (pid > 0) {
        kill(-pid, SIGTERM);
    }
}
#endif
}
