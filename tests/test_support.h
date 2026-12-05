#pragma once

#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace test
{
using namespace std::chrono_literals;
namespace fs = std::filesystem;

inline void require(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

inline std::string env(const char* key, std::string fallback = {})
{
    const auto* value = std::getenv(key);
    return value ? value : std::move(fallback);
}

inline std::string trim(std::string value)
{
    const auto end = value.find_last_not_of(" \t\r\n");
    if (end == std::string::npos) return {};
    value.erase(end + 1);
    return value.substr(value.find_first_not_of(" \t\r\n"));
}

inline void check(int error, const char* message)
{
    if (error) throw std::system_error(error, std::generic_category(), message);
}

class TempDir
{
public:
    explicit TempDir(std::string_view prefix)
    {
        std::string name = (fs::temp_directory_path() / (std::string(prefix) + "-XXXXXX")).string();
        if (!mkdtemp(name.data())) check(errno, "mkdtemp");
        path = std::move(name);
    }
    ~TempDir() { std::error_code error; fs::remove_all(path, error); }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    fs::path path;
};

struct CloseFile
{
    void operator()(FILE* file) const { std::fclose(file); }
};

class Process
{
public:
    Process(std::vector<std::string> command, std::map<std::string, std::string> overrides = {},
            int output = -1, bool quiet = false)
    {
        struct Actions
        {
            posix_spawn_file_actions_t value;
            Actions() { check(posix_spawn_file_actions_init(&value), "posix_spawn_file_actions_init"); }
            ~Actions() { posix_spawn_file_actions_destroy(&value); }
        } actions;
        if (output != -1) check(posix_spawn_file_actions_adddup2(&actions.value, output, STDOUT_FILENO), "redirect stdout");
        if (quiet)
        {
            FILE* sink = std::fopen("/dev/null", "w");
            if (!sink) check(errno, "open /dev/null");
            std::unique_ptr<FILE, CloseFile> guard(sink);
            check(posix_spawn_file_actions_adddup2(&actions.value, fileno(sink), STDERR_FILENO), "redirect stderr");
            if (output == -1)
                check(posix_spawn_file_actions_adddup2(&actions.value, fileno(sink), STDOUT_FILENO), "redirect stdout");
            spawn(command, overrides, actions.value);
        }
        else spawn(command, overrides, actions.value);
    }

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    ~Process()
    {
        if (pid_ <= 0) return;
        kill(pid_, SIGTERM);
        try { if (wait(2s)) return; } catch (...) {}
        kill(pid_, SIGKILL);
        while (waitpid(pid_, nullptr, 0) == -1 && errno == EINTR) {}
    }

    std::optional<int> wait(std::chrono::milliseconds timeout = 0ms)
    {
        if (status_) return status_;
        const auto end = std::chrono::steady_clock::now() + timeout;
        do
        {
            int result = 0;
            const auto pid = waitpid(pid_, &result, WNOHANG);
            if (pid == pid_)
            {
                pid_ = -1;
                status_ = WIFEXITED(result) ? WEXITSTATUS(result) : 128 + WTERMSIG(result);
                return status_;
            }
            if (pid == -1 && errno != EINTR) check(errno, "waitpid");
            if (std::chrono::steady_clock::now() >= end) break;
            std::this_thread::sleep_for(20ms);
        } while (true);
        return std::nullopt;
    }

    void terminate() { if (pid_ > 0) check(kill(pid_, SIGTERM) == -1 ? errno : 0, "terminate child"); }

private:
    void spawn(std::vector<std::string>& command, const std::map<std::string, std::string>& overrides,
               const posix_spawn_file_actions_t& actions)
    {
        std::vector<char*> args;
        for (auto& arg : command) args.push_back(arg.data());
        args.push_back(nullptr);
        std::vector<std::string> bindings;
        for (const auto& [key, value] : overrides) bindings.push_back(key + "=" + value);
        std::vector<char*> environment;
        for (auto** item = environ; *item; ++item)
        {
            const std::string_view binding(*item);
            if (!overrides.contains(std::string(binding.substr(0, binding.find('=')))))
                environment.push_back(*item);
        }
        for (auto& binding : bindings) environment.push_back(binding.data());
        environment.push_back(nullptr);
        check(posix_spawnp(&pid_, args.front(), &actions, nullptr, args.data(), environment.data()),
              command.front().c_str());
    }

    pid_t pid_ = -1;
    std::optional<int> status_;
};

inline std::string runCommand(std::vector<std::string> command, std::chrono::milliseconds timeout = 100s)
{
    const auto name = command.front();
    std::unique_ptr<FILE, CloseFile> output(std::tmpfile());
    if (!output) check(errno, "tmpfile");
    Process child(std::move(command), {}, fileno(output.get()));
    const auto status = child.wait(timeout);
    require(status && *status == 0, name + (status ? " exited with " + std::to_string(*status) : " timed out"));
    std::rewind(output.get());
    std::string text;
    char chunk[4096];
    while (const auto size = std::fread(chunk, 1, sizeof(chunk), output.get())) text.append(chunk, size);
    require(!std::ferror(output.get()), "Could not read child output");
    return text;
}

inline auto options(int argc, char** argv) -> std::map<std::string, std::string>
{
    std::map<std::string, std::string> values;
    for (int i = 1; i < argc; i += 2)
    {
        require(std::string_view(argv[i]).starts_with("--") && i + 1 < argc, "Expected --option value pairs");
        values.emplace(argv[i] + 2, argv[i + 1]);
    }
    return values;
}
}
