#include "cli.h"
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#define environ (*_NSGetEnviron())
#else
extern char** environ;
#endif

namespace lc {
namespace fs = std::filesystem;
namespace {
std::string executable() {
    if (auto path = std::getenv("OMNIFILE_LEETCODE_CLI"); path && *path) {
        if (fs::path(path).is_absolute() && access(path, X_OK) == 0) return path;
        throw std::runtime_error("Check OMNIFILE_LEETCODE_CLI");
    }
    if (auto path = std::getenv("PATH")) {
        std::istringstream paths(path);
        for (std::string dir; std::getline(paths, dir, ':');) {
            auto file = fs::path(dir) / "leetcode";
            if (file.is_absolute() && access(file.c_str(), X_OK) == 0) return file.string();
        }
    }
    throw std::runtime_error("Missing leetcode executable. Check OMNIFILE_LEETCODE_CLI.");
}
struct Pipe {
    int ends[2];
    Pipe() {
        if (pipe(ends)) throw std::system_error(errno, std::generic_category());
        for (int fd : ends) fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    void closeWriter() { close(ends[1]); ends[1] = -1; }
    ~Pipe() { close(ends[0]); if (ends[1] >= 0) closeWriter(); }
};
struct Child {
    pid_t pid = -1;
    ~Child() {
        if (pid <= 0) return;
        kill(pid, SIGKILL);
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
};
struct Snapshot {
    fs::path directory;
    Snapshot() {
        auto pattern = (fs::temp_directory_path() / "omnifile-lc-XXXXXX").string();
        if (!mkdtemp(pattern.data())) throw std::system_error(errno, std::generic_category());
        directory = pattern;
    }
    ~Snapshot() { std::error_code ec; fs::remove_all(directory, ec); }
};
std::string plain(std::string_view output) {
    std::string result;
    for (size_t i = 0; i < output.size(); ++i) {
        const auto c = static_cast<unsigned char>(output[i]);
        if (c == 27 && i + 1 < output.size() && output[i + 1] == '[') {
            i += 2;
            while (i < output.size() && (output[i] < '@' || output[i] > '~')) ++i;
        } else if (c >= 32 || c == '\n' || c == '\t') result += output[i];
    }
    return result;
}
} // namespace

Cli::Cli(std::stop_token stop, std::chrono::milliseconds timeout)
    : stop_(stop), timeout_(timeout), executable_(executable()) {}

std::string Cli::run(std::vector<std::string> arguments, bool verdict) const {
    if (stop_.stop_requested()) throw std::runtime_error("Cancelled");
    std::vector<char*> argv{const_cast<char*>(executable_.c_str())};
    for (auto& arg : arguments) argv.push_back(arg.data());
    argv.push_back(nullptr);
    Pipe capture;
    posix_spawn_file_actions_t actions;
    int rc = posix_spawn_file_actions_init(&actions);
    if (rc) throw std::system_error(rc, std::generic_category());
    // Only stdout is part of the CLI protocol. Do not put prompts or debug logs in the editor.
    rc = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    if (!rc) rc = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, capture.ends[1], STDOUT_FILENO);
    pid_t pid = -1;
    if (!rc) rc = posix_spawn(&pid, executable_.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (rc) throw std::system_error(rc, std::generic_category(), "Start leetcode");
    Child process{pid};
    capture.closeWriter();
    std::string output;
    const auto deadline = std::chrono::steady_clock::now() + timeout_;
    int status = 0;
    bool eof = false;
    while (!eof || process.pid > 0) {
        if (stop_.stop_requested()) throw std::runtime_error("Cancelled");
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("LeetCode CLI timed out");
        pollfd channel{eof ? -1 : capture.ends[0], POLLIN, 0};
        int ready = poll(&channel, 1, 30);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) throw std::system_error(errno, std::generic_category());
        if (ready) {
            char buffer[8192];
            auto n = read(channel.fd, buffer, sizeof(buffer));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) throw std::system_error(errno, std::generic_category());
            eof = n == 0;
            output.append(buffer, n);
            if (output.size() > 4 * 1024 * 1024) throw std::runtime_error("CLI output exceeds 4 MiB");
        }
        if (process.pid > 0) {
            auto done = waitpid(pid, &status, WNOHANG);
            if (done < 0 && errno == EINTR) continue;
            if (done < 0) {
                process.pid = -1;
                throw std::system_error(errno, std::generic_category());
            }
            if (done > 0) process.pid = -1;
        }
    }
    auto result = plain(output);
    if (result.empty() || !WIFEXITED(status) || (WEXITSTATUS(status) != 0 && !verdict))
        throw std::runtime_error("Check `leetcode user` and the CLI connection");
    return result;
}
std::vector<Problem> Cli::list() const {
    auto problems = parseList(run({"list", "-q", "L"}));
    if (problems.empty()) throw std::runtime_error("No problems. Check `leetcode list -q L`");
    return problems;
}
std::string Cli::show(int id) const { return run({"show", std::to_string(id), "-x"}); }
std::string Cli::code(Solution solution) const {
    auto text = run({"show", std::to_string(solution.id), "-c", "-l", languages[solution.language].key});
    if (!solution.matches(text)) throw std::runtime_error("Unexpected CLI template. Check language and login");
    return text;
}
std::string Cli::judge(Solution solution, const std::string& snapshot, bool submit, const std::string& testcase) const {
    if (snapshot.size() > 1024 * 1024 || !solution.matches(snapshot))
        throw std::invalid_argument("Check @lc markers, id, language and size (1 MiB max)");
    if (!submit && (testcase.size() > 8192 || testcase.find('\0') != testcase.npos))
        throw std::invalid_argument("Invalid testcase (8 KiB max)");
    Snapshot copy;
    createSource(copy.directory, solution, snapshot);
    std::vector<std::string> args{submit ? "submit" : "test", (copy.directory / solution.name()).string()};
    if (!submit && !testcase.empty()) args.push_back("--testcase=" + testcase);
    return run(std::move(args), true);
}

std::string Cli::user() const {
    std::istringstream rows(run({"user"}));
    for (std::string row; std::getline(rows, row);) {
        const auto site = row.find("https://leetcode");
        if (site == std::string::npos) continue;
        std::string_view url(row.data() + site, row.size() - site);
        const auto slash = url.find('/', 8);
        const auto host = url.substr(0, slash);
        if (host != "https://leetcode.com" && host != "https://leetcode.cn" && host != "https://leetcode-cn.com") continue;
        if (slash == url.npos) continue;
        auto path = url.substr(slash + 1);
        if (path.starts_with("u/")) path.remove_prefix(2);
        const auto name = path.substr(0, path.find_first_of("/ ?#)\t"));
        if (!name.empty() && name.size() <= 100 && name != "accounts" && name != "problems") return std::string(name);
    }
    throw std::runtime_error("Sign in using `leetcode user -l`");
}
} // namespace lc
