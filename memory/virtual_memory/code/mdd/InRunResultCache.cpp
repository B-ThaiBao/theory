#include "InRunResultCache.h"

#include <zlib.h>

#include <limits>
#include <utility>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

InRunResultCache &InRunResultCache::Instance() {
    static InRunResultCache instance;
    return instance;
}

void InRunResultCache::Reset(bool enabled, std::size_t budgetBytes) {
    std::lock_guard<std::mutex> lock(_mutex);
    _results.clear();
    _hits = 0;
    _payloadBytes = 0;
    _rejectedByBudget = 0;
    _budgetBytes = budgetBytes;
    _enabled = enabled && budgetBytes > 0;
}

void InRunResultCache::Release() {
    {
        std::lock_guard<std::mutex> lock(_mutex);
        std::unordered_map<std::string, Packed>().swap(_results);
        _hits = 0;
        _payloadBytes = 0;
        _rejectedByBudget = 0;
        _enabled = false;
    }
#if defined(__GLIBC__)
    /* The entries are sub-kilobyte strings on the main arena; glibc keeps that heap after free
     * unless asked, and RSS would stay at the scan's peak until the process exits. */
    malloc_trim(0);
#endif
}

InRunResultCache::Packed InRunResultCache::Deflate(const std::string &text) {
    Packed packed;
    packed.rawSize = static_cast<std::uint32_t>(text.size());
    uLongf deflatedSize = compressBound(static_cast<uLong>(text.size()));
    packed.deflated.resize(deflatedSize);
    if (compress2(reinterpret_cast<Bytef *>(&packed.deflated[0]), &deflatedSize, reinterpret_cast<const Bytef *>(text.data()), static_cast<uLong>(text.size()), Z_BEST_SPEED) != Z_OK) {
        packed.deflated.clear();
        packed.rawSize = 0;
        return packed;
    }
    packed.deflated.resize(deflatedSize);
    packed.deflated.shrink_to_fit();
    return packed;
}

std::string InRunResultCache::Inflate(const Packed &packed) {
    std::string text(packed.rawSize, '\0');
    uLongf inflatedSize = packed.rawSize;
    if (packed.rawSize == 0 || uncompress(reinterpret_cast<Bytef *>(&text[0]), &inflatedSize, reinterpret_cast<const Bytef *>(packed.deflated.data()), static_cast<uLong>(packed.deflated.size())) != Z_OK || inflatedSize != packed.rawSize)
        return std::string();
    return text;
}

bool InRunResultCache::SwitchFromTask(const json11::Json &taskDescription) {
    const auto &cacheSwitch = taskDescription["in_run_result_cache"];
    return !(cacheSwitch.is_bool() && !cacheSwitch.bool_value());
}

std::size_t InRunResultCache::BudgetFromTask(const json11::Json &taskDescription) {
    const auto &budget = taskDescription["in_run_result_cache_budget_mb"];
    if (!budget.is_number())
        return 0;
    const double mib = budget.number_value();
    if (mib <= 0)
        return 0;
    constexpr double kMaxMiB = static_cast<double>(std::numeric_limits<std::size_t>::max() >> 20);
    return static_cast<std::size_t>(mib < kMaxMiB ? mib : kMaxMiB) << 20;
}

bool InRunResultCache::Enabled() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _enabled;
}

std::shared_ptr<const json11::Json> InRunResultCache::Find(const std::string &sha256) {
    Packed packed;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_enabled || sha256.empty())
            return nullptr;
        const auto it = _results.find(sha256);
        if (it == _results.end())
            return nullptr;
        ++_hits;
        packed = it->second;
    }
    std::string err;
    auto parsed = json11::Json::parse(Inflate(packed), err);
    if (!err.empty())
        return nullptr;
    return std::make_shared<const json11::Json>(std::move(parsed));
}

void InRunResultCache::Store(const std::string &sha256, const json11::Json &result) {
    if (sha256.empty() || !IsCacheable(result))
        return;
    const std::string text = result.dump();
    if (text.size() > std::numeric_limits<std::uint32_t>::max())
        return;
    Packed packed = Deflate(text);
    if (packed.deflated.empty())
        return;
    const std::size_t cost = packed.deflated.size() + sha256.size();
    std::lock_guard<std::mutex> lock(_mutex);
    if (!_enabled || _results.count(sha256) != 0)
        return;
    if (_payloadBytes + cost > _budgetBytes) {
        ++_rejectedByBudget;
        return;
    }
    _results.emplace(sha256, std::move(packed));
    _payloadBytes += cost;
}

std::size_t InRunResultCache::Size() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _results.size();
}

std::size_t InRunResultCache::Hits() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _hits;
}

std::size_t InRunResultCache::PayloadBytes() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _payloadBytes;
}

std::size_t InRunResultCache::RejectedByBudget() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _rejectedByBudget;
}

std::size_t InRunResultCache::BudgetBytes() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _budgetBytes;
}

bool InRunResultCache::IsCacheable(const json11::Json &result) {
    if (!result.is_object())
        return false;
    if (!result["err"].is_null() || !result["infect_error"].is_null())
        return false;
    if (!result["hash_lookup"].is_null() || !result["in_run_cache"].is_null())
        return false;
    const auto &scan = result["scan_results"];
    if (!scan.is_object() || scan["progress_percentage"].int_value() != 100)
        return false;
    /* A container's verdict is the sum of its children's, and MD Core reports the children
     * one by one through the post-action webhook of the upload that extracted them (xplat
     * FileResultQuery::HandlePostAction, keyed by data_id; MDD nests the findings under the
     * archive, FD-7339). A copy answered from the cache has no upload and no children, so an
     * archive with a finding would be reported without the rows that say what was found inside
     * it. Core marks an extracted container with a top-level "extracted_files" object (null for
     * everything else); such a result is cached only when it is clean, since a clean archive has
     * no finding rows to lose. */
    const int verdict = scan["scan_all_result_i"].int_value();
    if (verdict != 0 && !result["extracted_files"].is_null())
        return false;
    /* scan_all_result_i values that are a property of the content (MddCoreScanResult in the
     * backend's Utils.h): No_Threat_Detected 0, Infected 1, Suspicious 2, Whitelisted 7,
     * Blacklisted 8, Exceeded_Archive_Depth 9, Encrypted_Archive 12, Exceeded_Archive_Size 13,
     * Exceeded_Archive_File_Number 14, Password_Protected_Document 15,
     * Potentially_Vulnerable_File 18, Sensitive_Data_Found 20, Yara_Rule_Matched 21,
     * Potentially_Unwanted 22, Unsupported_File_Type 23. Not cached: Failed 3, Not_Scanned 10,
     * Exceeded_Archive_Timeout 16, Mismatch 17, Cancelled 19, Extraction_Failed 24, Scan_Failed
     * 25, Global_Timeout_Exceeded 31 and anything this build does not know. */
    switch (verdict) {
        case 0:
        case 1:
        case 2:
        case 7:
        case 8:
        case 9:
        case 12:
        case 13:
        case 14:
        case 15:
        case 18:
        case 20:
        case 21:
        case 22:
        case 23:
            return true;
        default:
            return false;
    }
}

json11::Json InRunResultCache::ForCopy(const json11::Json &cached, const std::string &displayName) {
    auto result = cached.object_items();
    auto fileInfo = result["file_info"].object_items();
    fileInfo["display_name"] = displayName;
    result["file_info"] = fileInfo;
    result.erase("data_id");
    result["in_run_cache"] = true;
    return result;
}
