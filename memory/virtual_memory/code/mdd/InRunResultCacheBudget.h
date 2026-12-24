#pragma once

#include <cstdint>
#include <string>

/* FD-8503: how much deflated payload mdproxy may keep for its in-run verdict cache, sized by the
 * installed RAM and sent with every scan as the task-description key
 * "in_run_result_cache_budget_mb"; 0 turns the cache off for the scan.
 *
 * The scan already needs more than 16 GB of RAM plus swap before the cache exists: engine
 * definitions on tmpfs and the engine heaps take ~14-16 GB with 8 engines (FD-6381 sizing,
 * FD-8418 runs), and the Core cgroup may take 80 % of RAM (FD-6265). A 16 GB host wedged in a
 * memory stall with Agatha at 11 GB (FD-6323) and an 8 GB host OOM-killed an engine (FD-8169), so
 * on 16 GB and below the cache gets nothing and the hashing it would pay for is skipped too.
 * From 24 GB up the budget is one eighth of the installed RAM: 32 GB -> 4 GiB, 48 GB -> 6 GiB,
 * 64 GB -> 8 GiB. The budget is a ceiling, not a reservation: mdproxy holds ~1.7 KB per distinct
 * file (run 21: 540k distinct files, 893 MB payload, 1.37 GB RSS), so a scan only reaches the
 * ceiling past ~2.5 million distinct files on a 32 GB machine.
 *
 * MemTotal under-reports the installed size by up to a tenth (kernel and firmware reservations, an
 * iGPU aperture), so it is rounded up to the next 4 GiB before the rule is applied. The pin file
 * holds one integer in MiB for a run so the ceiling can be exercised without a 2.5-million-file
 * disk; 0 pins the cache off. */

struct InRunResultCacheBudgetSources {
    std::string meminfo_path = "/proc/meminfo";
    std::string pin_path = "/data/configuration/in_run_result_cache_budget_mb";
};

constexpr std::uint64_t kInRunResultCacheMinInstalledMiB = 24u * 1024u;
constexpr std::uint64_t kInRunResultCacheRamDivisor = 8;
constexpr std::uint64_t kInRunResultCacheInstalledStepMiB = 4u * 1024u;
constexpr std::uint64_t kInRunResultCachePinMaxMiB = 64u * 1024u;

/* The MemTotal line of /proc/meminfo text ("MemTotal:       32768000 kB") in MiB; 0 when absent. */
std::uint64_t ParseMemTotalMiB(const std::string &meminfo_text);

/* MemTotal rounded up to the next kInRunResultCacheInstalledStepMiB. */
std::uint64_t InstalledRamMiB(std::uint64_t mem_total_mib);

/* The rule above on the installed size: 0 below kInRunResultCacheMinInstalledMiB, otherwise
 * installed / kInRunResultCacheRamDivisor. */
std::uint64_t InRunResultCacheBudgetMiBForRam(std::uint64_t installed_mib);

/* The pin file's content: one integer in [0, kInRunResultCachePinMaxMiB] surrounded by at most
 * whitespace. Anything else is -1 = no pin. */
long long ParseInRunResultCacheBudgetPin(const std::string &content);

/* The budget for this machine, or the pinned value. Logs what it chose and why. */
std::uint64_t InRunResultCacheBudgetMiB(const InRunResultCacheBudgetSources &sources = {});
