#pragma once
#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace lc {
struct Language { const char* name; const char* key; const char* suffix; };
inline constexpr Language languages[] = {
    {"C++", "cpp", ".lc.cpp"}, {"Python 3", "python3", ".lc.py"}, {"Java", "java", ".lc.java"}};
struct Problem {
    int id;
    std::string title, difficulty, rate, state;
};
struct Solution {
    int id;
    size_t language;
    std::string name() const;
    bool matches(std::string_view text) const;
};
std::optional<Solution> parseName(std::string_view filename);
std::vector<Problem> parseList(const std::string& text);
bool matchesQuery(const Problem& problem, std::string query);
std::vector<Problem> examples(bool zh);
std::string description(int id, bool zh);
std::string starter(Solution solution);
void createSource(const std::filesystem::path& root, Solution solution, const std::string& text);
} // namespace lc
