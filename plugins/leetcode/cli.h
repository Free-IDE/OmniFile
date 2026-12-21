#pragma once
#include "problems.h"
#include <chrono>
#include <stop_token>

namespace lc {
class Cli {
public:
    explicit Cli(std::stop_token stop, std::chrono::milliseconds timeout = std::chrono::seconds(60));
    std::string user() const;
    std::vector<Problem> list() const;
    std::string show(int id) const;
    std::string code(Solution solution) const;
    std::string judge(Solution solution, const std::string& snapshot, bool submit,
                      const std::string& testcase = {}) const;
private:
    std::string run(std::vector<std::string> arguments, bool verdict = false) const;
    std::stop_token stop_;
    std::chrono::milliseconds timeout_;
    std::string executable_;
};
} // namespace lc
