#include "problems.h"
#include <algorithm>
#include <charconv>
#include <fcntl.h>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace lc {
namespace {
struct Example {
    int id;
    const char *title, *zhTitle, *level, *statement, *zhStatement;
    std::array<const char*, 3> signatures;
};
constexpr Example samples[] = {
    {1, "Two Sum", "两数之和", "Easy",
     "Find two distinct indices whose values sum to target. Exactly one pair exists. Either order works.\n\nnums = [4, 8, 1, 6], target = 7\n→ [2, 3]",
     "在整数数组中找出两个不同下标，使对应元素之和等于目标值。答案唯一，下标顺序不限。\n\nnums = [4, 8, 1, 6]，target = 7\n→ [2, 3]",
     {"vector<int> twoSum(vector<int>& nums, int target)", "twoSum(self, nums, target)", "int[] twoSum(int[] nums, int target)"}},
    {3, "Longest Substring Without Repeating Characters", "无重复字符的最长子串", "Medium",
     "Return the length of the longest contiguous part of s with no repeated character.\n\ns = \"aabca\"\n→ 3 (abc)",
     "在字符串 s 中找出不含重复字符的最长连续子串，返回它的长度。\n\ns = \"aabca\"\n→ 3（abc）",
     {"int lengthOfLongestSubstring(string s)", "lengthOfLongestSubstring(self, s)", "int lengthOfLongestSubstring(String s)"}},
    {42, "Trapping Rain Water", "接雨水", "Hard",
     "Each nonnegative height describes one column of width 1. How much water stays between columns after rain?\n\nheight = [3, 0, 2, 0, 4]\n→ 7",
     "数组中的非负整数表示一排宽度为 1 的柱子的高度。求下雨后柱子之间能储存的水量。\n\nheight = [3, 0, 2, 0, 4]\n→ 7",
     {"int trap(vector<int>& height)", "trap(self, height)", "int trap(int[] height)"}}
};
std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    return first == s.npos ? std::string_view{} : s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}
int number(std::string_view s) {
    if (s.empty()) return 0;
    int n = 0;
    auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    return ec == std::errc{} && end == s.data() + s.size() && n > 0 ? n : 0;
}
} // namespace

std::vector<Problem> examples(bool zh) {
    std::vector<Problem> result;
    for (const auto& p : samples) result.push_back({p.id, zh ? p.zhTitle : p.title, p.level, {}, {}});
    return result;
}
std::string description(int id, bool zh) {
    for (const auto& p : samples) if (p.id == id) return zh ? p.zhStatement : p.statement;
    return {};
}
std::string Solution::name() const { return std::to_string(id) + languages[language].suffix; }
std::optional<Solution> parseName(std::string_view filename) {
    int id = number(filename.substr(0, filename.find('.')));
    if (id) for (size_t i = 0; i < std::size(languages); ++i) {
        Solution solution{id, i};
        if (solution.name() == filename) return solution;
    }
    return {};
}
bool Solution::matches(std::string_view text) const {
    const auto meta = text.find(" @lc app=");
    const auto start = text.find("@lc code=start"), end = text.find("@lc code=end");
    if (meta == text.npos || start == text.npos || end == text.npos || meta >= start || start >= end ||
        text.find('\0') != text.npos || text.find(" @lc app=", meta + 1) != text.npos ||
        text.find("@lc code=start", start + 1) != text.npos || text.find("@lc code=end", end + 1) != text.npos) return false;
    const auto header = text.substr(meta, text.find('\n', meta) - meta);
    const auto fields = " id=" + std::to_string(id) + " lang=" + languages[language].key;
    return trim(header).ends_with(fields) && header.find(" id=") == header.rfind(" id=") &&
           text.find('\n', start) < end;
}
std::string starter(Solution solution) {
    const auto [id, language] = solution;
    for (const auto& p : samples) if (p.id == id) {
        std::string comment = language == 1 ? "# " : "// ";
        auto source = comment + "@lc app=leetcode id=" + std::to_string(id) + " lang=" + languages[language].key + "\n";
        if (language == 0) {
            source += id == 3 ? "#include <string>\n" : "#include <vector>\n";
            source += "using namespace std;\n";
        }
        source += "\n" + comment + "@lc code=start\n";
        const std::string signature = p.signatures[language];
        if (language == 1) source += "class Solution:\n    def " + signature + ":\n        pass\n";
        else if (language == 0) source += "class Solution {\npublic:\n    " + signature + " {\n        // TODO\n        return {};\n    }\n};\n";
        else source += "class Solution {\n    public " + signature + " {\n        // TODO\n        return " + (id == 1 ? "new int[0]" : "0") + ";\n    }\n}\n";
        return source + comment + "@lc code=end\n";
    }
    throw std::invalid_argument("Unknown example");
}

std::vector<Problem> parseList(const std::string& text) {
    std::vector<Problem> result;
    std::istringstream stream(text);
    for (std::string line; std::getline(stream, line);) {
        const std::string_view row(line);
        const auto left = row.find('['), right = row.find(']');
        if (left >= right || right == row.npos) continue;
        const int id = number(trim(row.substr(left + 1, right - left - 1)));
        if (!id) continue;
        auto body = trim(row.substr(right + 1));
        if (body.ends_with(')')) body = trim(body.substr(0, body.size() - 1));
        if (!body.ends_with('%')) continue;
        const auto digits = trim(body.substr(0, body.size() - 1));
        const auto boundary = digits.find_last_not_of("0123456789.");
        if (boundary == digits.npos || boundary + 1 == digits.size()) continue;
        const auto percent = body.substr(boundary + 1);
        body = trim(digits.substr(0, boundary + 1));
        if (body.ends_with('(')) body = trim(body.substr(0, body.size() - 1));
        const auto split = body.find_last_of(" \t");
        if (split == body.npos) continue;
        const auto difficulty = body.substr(split + 1);
        if (difficulty != "Easy" && difficulty != "Medium" && difficulty != "Hard") continue;
        const auto title = trim(body.substr(0, split));
        if (title.empty()) continue;
        result.push_back({id, std::string(title), std::string(difficulty), std::string(percent), std::string(trim(row.substr(0, left)))});
    }
    std::ranges::sort(result, {}, &Problem::id);
    return result;
}
bool matchesQuery(const Problem& problem, std::string query) {
    auto lower = [](std::string value) {
        for (auto& c : value) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return value;
    };
    return query.empty() || std::to_string(problem.id).starts_with(query) ||
           lower(problem.title).find(lower(query)) != std::string::npos;
}

void createSource(const std::filesystem::path& root, Solution solution, const std::string& text) {
    if (!root.is_absolute() || !solution.matches(text)) throw std::invalid_argument("Invalid solution template");
    const auto path = root / solution.name();
    const int fd = open(path.c_str(), O_CREAT | O_WRONLY | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "Create solution");
    size_t offset = 0;
    while (offset < text.size()) {
        auto n = write(fd, text.data() + offset, text.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            auto error = n < 0 ? errno : EIO;
            close(fd);
            throw std::system_error(error, std::generic_category(), "Write solution");
        }
        offset += n;
    }
    if (close(fd) != 0) throw std::system_error(errno, std::generic_category(), "Close solution");
}
} // namespace lc
