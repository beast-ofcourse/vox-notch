#pragma once

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

struct ProcResult {
    bool spawn_ok = false;
    int exit_code = -1;
    std::string out;
    std::string err;
    bool timed_out = false;
};

inline ProcResult run_capture(const std::vector<std::string>& args, const std::string& input,
                              int timeout_ms = 0) {
    ProcResult r;
    int in_p[2], out_p[2], err_p[2];
    if (pipe2(in_p, O_CLOEXEC) || pipe2(out_p, O_CLOEXEC) || pipe2(err_p, O_CLOEXEC)) {
        r.err = std::strerror(errno);
        return r;
    }
    pid_t pid = fork();
    if (pid < 0) {
        r.err = std::strerror(errno);
        for (int fd : {in_p[0], in_p[1], out_p[0], out_p[1], err_p[0], err_p[1]}) close(fd);
        return r;
    }
    if (pid == 0) {
        dup2(in_p[0], STDIN_FILENO);
        dup2(out_p[1], STDOUT_FILENO);
        dup2(err_p[1], STDERR_FILENO);
        for (int fd : {in_p[0], in_p[1], out_p[0], out_p[1], err_p[0], err_p[1]}) close(fd);
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    r.spawn_ok = true;
    close(in_p[0]);
    close(out_p[1]);
    close(err_p[1]);

    int in_w = in_p[1], out_r = out_p[0], err_r = err_p[0];
    if (input.empty()) {
        close(in_w);
        in_w = -1;
    }
    size_t written = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    char buf[65536];
    while (out_r >= 0 || err_r >= 0) {
        struct pollfd fds[3];
        int n = 0;
        int idx_in = -1, idx_out = -1, idx_err = -1;
        if (in_w >= 0) { idx_in = n; fds[n++] = {in_w, POLLOUT, 0}; }
        if (out_r >= 0) { idx_out = n; fds[n++] = {out_r, POLLIN, 0}; }
        if (err_r >= 0) { idx_err = n; fds[n++] = {err_r, POLLIN, 0}; }
        int pr = poll(fds, n, timeout_ms > 0 ? 50 : -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0 && timeout_ms > 0 && std::chrono::steady_clock::now() > deadline) {
            kill(pid, SIGKILL);
            r.timed_out = true;
            break;
        }
        if (idx_in >= 0 && (fds[idx_in].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t w = write(in_w, input.data() + written, input.size() - written);
            if (w > 0) {
                written += static_cast<size_t>(w);
                if (written >= input.size()) { close(in_w); in_w = -1; }
            } else if (w < 0 && errno != EINTR && errno != EAGAIN) {
                close(in_w);
                in_w = -1;
            }
        }
        if (idx_out >= 0 && (fds[idx_out].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t got = read(out_r, buf, sizeof buf);
            if (got > 0) r.out.append(buf, static_cast<size_t>(got));
            else if (got == 0 || (got < 0 && errno != EINTR && errno != EAGAIN)) { close(out_r); out_r = -1; }
        }
        if (idx_err >= 0 && (fds[idx_err].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t got = read(err_r, buf, sizeof buf);
            if (got > 0) r.err.append(buf, static_cast<size_t>(got));
            else if (got == 0 || (got < 0 && errno != EINTR && errno != EAGAIN)) { close(err_r); err_r = -1; }
        }
    }
    if (in_w >= 0) close(in_w);
    if (out_r >= 0) close(out_r);
    if (err_r >= 0) close(err_r);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) r.exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) r.exit_code = 128 + WTERMSIG(status);
    return r;
}
