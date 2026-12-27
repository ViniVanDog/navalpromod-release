#include "sys.h"

#include "log.h"
#include "../native/common/sha256.h"

#include <array>
#include <cstring>
#include <fstream>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace promod {

std::string random_bytes(std::size_t count) {
    std::string out(count, '\0');
#ifdef _WIN32
    if (count && BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&out[0]), static_cast<ULONG>(count),
                                 BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw PromodError("no secure random numbers");
#else
    std::FILE* source = std::fopen("/dev/urandom", "rb");
    if (!source) throw PromodError("no secure random numbers (/dev/urandom)");
    const std::size_t got = count ? std::fread(&out[0], 1, count, source) : 0;
    std::fclose(source);
    if (got != count) throw PromodError("no secure random numbers (/dev/urandom)");
#endif
    return out;
}

std::string token_hex(std::size_t count) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : random_bytes(count)) {
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}

std::string token_urlsafe(std::size_t count) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    const std::string bytes = random_bytes(count);
    std::string out;
    std::uint32_t bits = 0;
    int held = 0;
    for (unsigned char c : bytes) {
        bits = (bits << 8) | c;
        held += 8;
        while (held >= 6) {
            held -= 6;
            out += alphabet[(bits >> held) & 63];
        }
    }
    if (held) out += alphabet[(bits << (6 - held)) & 63];
    return out;  // base64url without padding, as Python strips it
}

std::string sha256_hex(const std::string& data) { return naval::sha256_hex(data); }

double monotonic() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void StopEvent::set() {
    {
        std::lock_guard<std::mutex> guard(mutex_);
        set_ = true;
    }
    changed_.notify_all();
}

bool StopEvent::is_set() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return set_;
}

bool StopEvent::wait(double seconds) const {
    std::unique_lock<std::mutex> guard(mutex_);
    return changed_.wait_for(guard, std::chrono::duration<double>(seconds), [this] { return set_; });
}

void rotate_log(const fs::path& log, std::uintmax_t limit, bool held_open) {
    std::error_code error;
    const std::uintmax_t size = fs::file_size(log, error);
    if (error || size <= limit) return;
    fs::path older = log, moving = log;
    older += ".1";
    moving += ".1.new";
    fs::remove(moving, error);
    if (held_open) {
        // Copied, then emptied in place: its writer appends (O_APPEND,
        // FILE_APPEND_DATA), so it goes on at the start of the emptied file.
        // Both ends share the file for reading and writing, on Windows too.
        bool copied = false;
        {
            std::ifstream in(log, std::ios::binary);
            std::ofstream out(moving, std::ios::binary | std::ios::trunc);
            copied = in && out && (out << in.rdbuf()) && out.flush();
        }
        if (!copied) {
            fs::remove(moving, error);
            return;
        }
    } else {
        // Moved aside first: when that fails (on Windows, a log still open
        // elsewhere), the older .1 is kept.
        fs::rename(log, moving, error);
        if (error) return;
    }
    fs::remove(older, error);  // fs::rename does not replace a file on every platform
    fs::rename(moving, older, error);
    if (error) {
        if (held_open) fs::remove(moving, error);  // the log keeps its lines, and grows
        return;
    }
    if (held_open) fs::resize_file(log, 0, error);
}

#ifdef _WIN32

namespace {

std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &out[0], size);
    return out;
}

// subprocess.list2cmdline: the quoting the C runtime undoes.
std::wstring quote(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
        } else if (c == L'"') {
            out.append(slashes * 2 + 1, L'\\');
            out += c;
            slashes = 0;
        } else {
            out.append(slashes, L'\\');
            out += c;
            slashes = 0;
        }
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

// Every child joins one job that ends them when the lobby ends, however it
// ends: Ctrl+C runs the lobby's own shutdown, but closing the console window,
// Task Manager or a crash give it none, and a battle server left running
// keeps the UDP port, so the next start fails. Linux needs none: Ctrl+C and
// systemd signal the whole process group. The handle is never closed; the
// system closes it with the lobby.
HANDLE children_job() {
    static HANDLE job = [] {
        HANDLE created = CreateJobObjectW(nullptr, nullptr);
        if (!created) return created;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(created, JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
            CloseHandle(created);
            return HANDLE(nullptr);
        }
        return created;
    }();
    return job;
}

}  // namespace

Process::Process(const std::vector<std::string>& command, const fs::path& log, bool) {
    if (command.empty()) throw PromodError("no command to start");
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE out = CreateFileW(log.wstring().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) throw PromodError("cannot open " + log.u8string());
    std::wstring line;
    for (const std::string& arg : command) line += (line.empty() ? L"" : L" ") + quote(widen(arg));
    // The child inherits the log file only (as Popen does), never the
    // lobby's listening socket or database.
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> attributes(size);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    HANDLE inherited[] = {out};
    if (!InitializeProcThreadAttributeList(list, 1, 0, &size) ||
        !UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, nullptr, nullptr)) {
        CloseHandle(out);
        throw PromodError("cannot start " + command[0]);
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = out;
    startup.StartupInfo.hStdError = out;
    startup.lpAttributeList = list;
    PROCESS_INFORMATION info{};
    // Suspended until it is in the job, so it cannot start a child of its own outside.
    const BOOL ok = CreateProcessW(nullptr, &line[0], nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED, nullptr, nullptr,
                                   &startup.StartupInfo, &info);
    const DWORD error = GetLastError();
    DeleteProcThreadAttributeList(list);
    CloseHandle(out);
    if (!ok) throw PromodError("cannot start " + command[0] + " (error " + std::to_string(error) + ")");
    HANDLE job = children_job();
    if (!job || !AssignProcessToJobObject(job, info.hProcess))
        log_info("could not tie " + command[0] + " to this server (error " + std::to_string(GetLastError()) +
                 "): stop the server with Ctrl+C, or it keeps running");
    ResumeThread(info.hThread);
    CloseHandle(info.hThread);
    handle_ = info.hProcess;
}

Process::~Process() {
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
}

std::optional<int> Process::poll() { return wait(0); }

void Process::terminate() {
    if (!code_) TerminateProcess(static_cast<HANDLE>(handle_), 1);
}

void Process::kill() { terminate(); }

std::optional<int> Process::wait(double seconds) {
    if (code_) return code_;
    if (WaitForSingleObject(static_cast<HANDLE>(handle_), static_cast<DWORD>(seconds * 1000)) != WAIT_OBJECT_0)
        return std::nullopt;
    DWORD code = 0;
    GetExitCodeProcess(static_cast<HANDLE>(handle_), &code);
    code_ = static_cast<int>(code);
    return code_;
}

#else

Process::Process(const std::vector<std::string>& command, const fs::path& log, bool own_group) : group_(own_group) {
    if (command.empty()) throw PromodError("no command to start");
    const int out = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (out < 0) throw PromodError("cannot open " + log.string());
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, out, 1);
    posix_spawn_file_actions_adddup2(&actions, out, 2);
    std::vector<char*> argv;
    for (const std::string& arg : command) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    if (own_group) {
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&attributes, 0);
    }
    pid_t pid = -1;
    const int error = posix_spawnp(&pid, argv[0], &actions, &attributes, argv.data(), environ);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    ::close(out);
    if (error) throw PromodError("cannot start " + command[0] + ": " + std::strerror(error));
    pid_ = pid;
}

Process::~Process() {
    if (!code_ && pid_ > 0) wait(0);  // reap it if it already ended
}

std::optional<int> Process::poll() {
    if (code_) return code_;
    int status = 0;
    const pid_t done = ::waitpid(pid_, &status, WNOHANG);
    if (done != pid_) return std::nullopt;
    code_ = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);  // Popen.returncode
    return code_;
}

void Process::terminate() {
    if (!poll()) ::kill(group_ ? -pid_ : pid_, SIGTERM);
}

void Process::kill() {
    if (!poll()) ::kill(group_ ? -pid_ : pid_, SIGKILL);
}

std::optional<int> Process::wait(double seconds) {
    const double until = monotonic() + seconds;
    while (true) {
        if (poll()) return code_;
        if (monotonic() >= until) return std::nullopt;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

#endif

}  // namespace promod
