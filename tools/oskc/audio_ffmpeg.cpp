// xWMA decode through an external ffmpeg process (never linked).
#include "audio_encode.h"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <mutex>
#ifdef _WIN32
#include <windows.h>

#include <thread>
#else
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
#endif

namespace oskaud {

static const char *const kFfmpegArgs[] = {"-v", "error", "-nostdin", "-f", "xwma", "-i", "pipe:0",
                                          "-f", "s16le", "-acodec", "pcm_s16le", "pipe:1"};

#ifdef _WIN32
// Windows: ffmpeg with both pipes; a thread feeds its input while this one reads its output (one thread doing both
// would deadlock once either pipe is full).
static std::string quote_arg(const std::string &a) {
    if (!a.empty() && a.find_first_of(" \t\"") == std::string::npos) return a;
    std::string q = "\"";
    size_t bs = 0;
    for (char c : a) {
        if (c == '\\') { bs++; continue; }
        if (c == '"') q.append(bs * 2 + 1, '\\');
        else q.append(bs, '\\');
        bs = 0;
        q.push_back(c);
    }
    q.append(bs * 2, '\\');
    q.push_back('"');
    return q;
}

static bool run_ffmpeg(const std::string &ffmpeg, const u8 *data, size_t size, std::vector<u8> &bytes, std::string *err) {
    HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr;
    PROCESS_INFORMATION pi = {};
    {
        // Pipe creation and spawn are serialised so no child inherits another child's pipe ends.
        static std::mutex spawn_mutex;
        std::lock_guard<std::mutex> lock(spawn_mutex);
        SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
        if (!CreatePipe(&in_r, &in_w, &sa, 1 << 16)) return false;
        if (!CreatePipe(&out_r, &out_w, &sa, 1 << 16)) {
            CloseHandle(in_r);
            CloseHandle(in_w);
            return false;
        }
        SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
        std::string cmd = quote_arg(ffmpeg);
        for (const char *a : kFfmpegArgs) cmd += std::string(" ") + a;
        STARTUPINFOA si = {};
        si.cb = sizeof si;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in_r;
        si.hStdOutput = out_w;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        std::vector<char> line(cmd.begin(), cmd.end());
        line.push_back(0);
        BOOL ok = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        DWORD e = GetLastError();
        CloseHandle(in_r);
        CloseHandle(out_w);
        if (!ok) {
            CloseHandle(in_w);
            CloseHandle(out_r);
            if (err) *err = "cannot run " + ffmpeg + " (Windows error " + std::to_string((unsigned)e) + ")";
            return false;
        }
    }
    std::thread feeder([&] {
        size_t sent = 0;
        while (sent < size) {
            DWORD n = (DWORD)std::min<size_t>(size - sent, 1 << 20), w = 0;
            if (!WriteFile(in_w, data + sent, n, &w, nullptr) || w == 0) break;  // ffmpeg stopped reading
            sent += w;
        }
        CloseHandle(in_w);
    });
    u8 buf[65536];
    for (;;) {
        DWORD r = 0;
        if (!ReadFile(out_r, buf, sizeof buf, &r, nullptr) || r == 0) break;
        bytes.insert(bytes.end(), buf, buf + r);
    }
    CloseHandle(out_r);
    feeder.join();
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code == 0;
}
#else
static bool run_ffmpeg(const std::string &ffmpeg, const u8 *data, size_t size, std::vector<u8> &bytes, std::string *err) {
    static std::once_flag once;
    std::call_once(once, [] { std::signal(SIGPIPE, SIG_IGN); });

    int in[2], po[2];
    pid_t pid = 0;
    {
        // Pipe creation and spawn are serialised so no child inherits another child's pipe ends.
        static std::mutex spawn_mutex;
        std::lock_guard<std::mutex> lock(spawn_mutex);
        if (pipe(in)) return false;
        if (pipe(po)) {
            close(in[0]);
            close(in[1]);
            return false;
        }
        for (int fd : {in[0], in[1], po[0], po[1]}) fcntl(fd, F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, in[0], 0);
        posix_spawn_file_actions_adddup2(&fa, po[1], 1);
        const char *argv[2 + sizeof kFfmpegArgs / sizeof kFfmpegArgs[0]] = {ffmpeg.c_str()};
        for (size_t i = 0; i < sizeof kFfmpegArgs / sizeof kFfmpegArgs[0]; i++) argv[1 + i] = kFfmpegArgs[i];
        // -nostdin only disables interactive key handling; the input pipe is still read.
        int rc = posix_spawnp(&pid, ffmpeg.c_str(), &fa, nullptr, const_cast<char **>(argv), environ);
        posix_spawn_file_actions_destroy(&fa);
        close(in[0]);
        close(po[1]);
        if (rc) {
            close(in[1]);
            close(po[0]);
            if (err) *err = std::string("cannot run ") + ffmpeg + ": " + std::strerror(rc);
            return false;
        }
    }
    fcntl(in[1], F_SETFL, O_NONBLOCK);
    size_t sent = 0;
    u8 buf[65536];
    bool writing = true, reading = true;
    while (reading) {
        pollfd fds[2] = {{po[0], POLLIN, 0}, {writing ? in[1] : -1, POLLOUT, 0}};
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (writing && (fds[1].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t w = write(in[1], data + sent, size - sent);
            if (w > 0) sent += (size_t)w;
            if ((w < 0 && errno != EAGAIN && errno != EINTR) || sent == size) {
                close(in[1]);
                writing = false;
            }
        }
        if (fds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
            ssize_t r = read(po[0], buf, sizeof buf);
            if (r > 0) bytes.insert(bytes.end(), buf, buf + r);
            else if (r == 0 || (errno != EAGAIN && errno != EINTR)) reading = false;
        }
    }
    if (writing) close(in[1]);
    close(po[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

bool ffmpeg_decode_xwm(const std::string &ffmpeg, const u8 *data, size_t size, Pcm &out, std::string *err) {
    XwmInfo info;
    if (!parse_xwm(data, size, info, err)) return false;
    if (info.channels > 2) {
        if (err) *err = "more than two channels";
        return false;
    }
    std::vector<u8> bytes;
    std::string spawn_err;
    bool ran = run_ffmpeg(ffmpeg, data, size, bytes, &spawn_err);
    if (!ran && !spawn_err.empty()) {
        if (err) *err = spawn_err;
        return false;
    }
    if (!ran || bytes.size() < 2 * info.channels) {
        if (err) *err = "ffmpeg failed to decode xWMA";
        return false;
    }
    out = Pcm();
    out.rate = info.rate;
    out.channels = info.channels;
    size_t frames = bytes.size() / (2 * info.channels);
    if (info.frames && info.frames < frames) frames = info.frames;  // drop decoder padding
    out.samples.resize(frames * info.channels);
    std::memcpy(out.samples.data(), bytes.data(), out.samples.size() * 2);
    return true;
}

}  // namespace oskaud
