#pragma once

#include "../../3rdparty/json11/json11.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

/* FD-8503: verdicts of files already scanned in THIS job, keyed by sha256.
 *
 * A Windows disk repeats content heavily (31 % of the files on the measured Disk4 image were
 * byte-identical copies of a file seen earlier in the same run), and MD Core's cost per file is
 * mostly fixed overhead, so every copy uploaded is engine time spent on a verdict the job already
 * holds. The first copy goes to Core as usual and its final result is stored when it arrives; a
 * later copy takes the stored result instead of the upload, the engine runs and the webhooks.
 *
 * Process-wide singleton like SkipByHashLookup, reset by FileScanJob::StartJob for every job and
 * released by its destructor: a verdict never outlives the engine definitions that produced it,
 * two jobs never share one, and the memory goes back between scans. Two copies in flight at the
 * same time both miss and both scan; nobody waits on an in-flight twin, so the cache can never
 * block a worker.
 *
 * Memory: a result is kept as the zlib-deflated compact JSON text, not as a parsed tree. A json11
 * tree of a typical 2.6 KB result costs 19 KB in the probe and 33 KB in the running process (run
 * 17: 176k entries, 5.6 GB); the deflated text is under 1 KB. The sum of stored bytes is capped by
 * a budget: once reached, new entries are dropped and counted, hits on what is stored continue. */
class InRunResultCache {
public:
    /* 2 GiB of deflated payload, about 1.2 million distinct files at the measured ~1.7 KB per
     * entry. The budget a direct Reset gets when the caller names none; a job takes its budget
     * from the task description (BudgetFromTask), where MDD sizes it per machine (its
     * InRunResultCacheBudget: off at 16 GB and below, installed RAM / 8 above). */
    static constexpr std::size_t kDefaultBudgetBytes = std::size_t{ 2048 } << 20;

    static InRunResultCache &Instance();

    /* Called at job start. Drops every entry and the counters; `enabled` false or a zero budget
     * turns the cache into a no-op for the job (the A/B switch, task-description key
     * "in_run_result_cache", and the machine's budget, "in_run_result_cache_budget_mb"). */
    void Reset(bool enabled, std::size_t budgetBytes = kDefaultBudgetBytes);
    bool Enabled() const;

    /* Called at job end, after the counters were logged: drops every entry, disables the cache
     * until the next Reset and gives the freed heap back to the OS, so mdproxy returns to its idle
     * size between scans instead of holding the last job's verdicts. */
    void Release();

    /* The A/B switch as JobController's flat task description carries it: on unless the caller sent
     * the key as boolean false. Absent, null or any other type means on; the job still needs a
     * budget (BudgetFromTask), so a caller that knows neither key gets no cache. */
    static bool SwitchFromTask(const json11::Json &taskDescription);

    /* The payload budget as the flat task description carries it, "in_run_result_cache_budget_mb":
     * a number of MiB, 0 meaning off. Absent or not a number also means off: the budget is where
     * MDD applies the machine's RAM gate, so a caller that does not send one (an older MDD, a job
     * built without the key) must not get a cache the gate never looked at. */
    static std::size_t BudgetFromTask(const json11::Json &taskDescription);

    /* The stored result for this content, inflated and parsed, or nullptr. Counts a hit. */
    std::shared_ptr<const json11::Json> Find(const std::string &sha256);

    /* Keeps `result` for `sha256` when IsCacheable says the verdict is a property of the content
     * and the budget has room for it. Empty keys and non-cacheable results are ignored; the first
     * stored result for a key wins; a result the budget cannot take is counted in RejectedByBudget. */
    void Store(const std::string &sha256, const json11::Json &result);

    std::size_t Size() const;
    std::size_t Hits() const;
    std::size_t PayloadBytes() const;
    std::size_t RejectedByBudget() const;
    std::size_t BudgetBytes() const;

    /* A final Core result whose verdict depends only on the content: processing finished
     * (scan_results.progress_percentage 100) and scan_all_result_i is one of the content verdicts.
     * Errors, in-progress, cancelled, aborted, timed-out and "not scanned" results are not cached:
     * they describe what happened to that upload, not what the bytes are. Locally answered results
     * (hash_lookup, skip-by-hash, COO-only, operator skip) are not cached either -- their own paths
     * already answer every copy without Core. Nor is an extracted container with a finding: its
     * nested rows come from the upload's post actions, which a cached copy never has. */
    static bool IsCacheable(const json11::Json &result);

    /* The stored result rewritten for another copy of the same content: its own display name, no
     * data_id (there was no upload), and the top-level marker "in_run_cache": true, which survives
     * to the stored row like "hash_lookup" does. */
    static json11::Json ForCopy(const json11::Json &cached, const std::string &displayName);

private:
    struct Packed {
        std::string deflated;
        std::uint32_t rawSize;
    };
    InRunResultCache() = default;
    static Packed Deflate(const std::string &text);
    static std::string Inflate(const Packed &packed);

    mutable std::mutex _mutex;
    bool _enabled = false;
    std::size_t _hits = 0;
    std::size_t _payloadBytes = 0;
    std::size_t _rejectedByBudget = 0;
    std::size_t _budgetBytes = kDefaultBudgetBytes;
    std::unordered_map<std::string, Packed> _results;
};
