#include "InRunResultCacheBudget.h"

#include "Utils.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <sstream>

namespace {

std::string ReadWholeFile(const std::string &path, bool &exists) {
    std::ifstream in(path);
    exists = static_cast<bool>(in);
    if (!exists)
        return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string Trimmed(const std::string &content) {
    const auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    const auto begin = std::find_if_not(content.begin(), content.end(), is_space);
    const auto end = std::find_if_not(content.rbegin(), content.rend(), is_space).base();
    return begin < end ? std::string(begin, end) : std::string();
}

}  // namespace

std::uint64_t ParseMemTotalMiB(const std::string &meminfo_text) {
    std::istringstream lines(meminfo_text);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.rfind("MemTotal:", 0) != 0)
            continue;
        std::istringstream fields(line);
        std::string label;
        std::uint64_t kib = 0;
        if (fields >> label >> kib)
            return kib / 1024;
        return 0;
    }
    return 0;
}

std::uint64_t InstalledRamMiB(std::uint64_t mem_total_mib) {
    if (mem_total_mib == 0)
        return 0;
    const std::uint64_t step = kInRunResultCacheInstalledStepMiB;
    return (mem_total_mib + step - 1) / step * step;
}

std::uint64_t InRunResultCacheBudgetMiBForRam(std::uint64_t installed_mib) {
    if (installed_mib < kInRunResultCacheMinInstalledMiB)
        return 0;
    return installed_mib / kInRunResultCacheRamDivisor;
}

long long ParseInRunResultCacheBudgetPin(const std::string &content) {
    const std::string digits = Trimmed(content);
    if (digits.empty() || digits.size() > 9 || !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        return -1;
    const long long value = std::stoll(digits);
    return value <= static_cast<long long>(kInRunResultCachePinMaxMiB) ? value : -1;
}

std::uint64_t InRunResultCacheBudgetMiB(const InRunResultCacheBudgetSources &sources) {
    bool meminfo_exists = false;
    const std::uint64_t mem_total_mib = ParseMemTotalMiB(ReadWholeFile(sources.meminfo_path, meminfo_exists));
    const std::uint64_t installed_mib = InstalledRamMiB(mem_total_mib);
    std::uint64_t budget_mib = InRunResultCacheBudgetMiBForRam(installed_mib);
    std::string source = mem_total_mib > 0 ? "installed RAM / 8, off below 24 GiB" : "MemTotal unreadable, cache off";

    bool pin_exists = false;
    const std::string pin_content = ReadWholeFile(sources.pin_path, pin_exists);
    if (pin_exists) {
        const long long pinned = ParseInRunResultCacheBudgetPin(pin_content);
        if (pinned >= 0) {
            budget_mib = static_cast<std::uint64_t>(pinned);
            source = sources.pin_path;
        } else {
            alwaysLogAsError(simple_format("InRunResultCacheBudget: ignoring % (expected one integer in [0, %], got %)", sources.pin_path, kInRunResultCachePinMaxMiB, json11::Json(pin_content).dump()), 0, {});
        }
    }

    alwaysLogAsInfo(simple_format("InRunResultCacheBudget: budget_mb=% (%, mem_total_mib=%, installed_mib=%)", budget_mib, source, mem_total_mib, installed_mib), 0, {});
    return budget_mib;
}
