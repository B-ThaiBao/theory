#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

/* FD-5532: the operator's Skip by Hash list, read here so a listed file is never sent to MD Core.
 *
 * WHY THIS EXISTS AT ALL, given Core already has the list
 *
 * mdd-drive-backend syncs every row to Core's whitelist/blacklist (ReloadHashListIfChanged), and
 * Core does match on it -- but only after MDD has uploaded the file. Core's list stops the SCAN, not
 * the transfer, and for the multi-gigabyte files this list mostly holds, the transfer is the whole
 * cost. Matching here removes it: the file is never opened for upload and never crosses the socket.
 *
 * NOTE: as of FD-5533 the list is no longer pushed to Core at all, so this is the ONLY thing that
 * matches it. A miss here is a file that nothing skips -- it used to be merely a lost optimisation,
 * with Core catching it one upload later, and that is no longer true.
 *
 * SHA256 AND SHA1, MD5 NEVER
 *
 * `hash_list` stores md5, sha1 and sha256 rows. sha256 is free: the scanner already computes it for
 * every file (FileScanWorker::LookupFileHash). sha1 is not -- it costs one more pass over the file
 * -- so it is loaded, but the caller is told whether it is worth computing: see NeedsSha1(). A list
 * with no sha1 row on it pays nothing at all, which is the normal case.
 *
 * md5 is not loaded and cannot be entered (FD-5536 refuses it on both write paths). It would cost a
 * third pass to match, and a 128-bit digest is not something to decide a file's verdict on.
 *
 * PERFORMANCE
 *
 * A snapshot, taken once per job, not a per-file query:
 *
 *  - The common case is a SMALL list (a device in the field holds hundreds) and that case has to be
 *    free. `_active` is null when the list is empty, so a lookup is one relaxed atomic load and a
 *    branch -- no SQLite, no allocation, nothing per scanned file.
 *  - On a hit or a miss against a loaded snapshot it is one hash-map probe against a string the
 *    caller already holds. No hex decode, no allocation.
 *  - Deliberately NOT the per-file b-tree seek the diff-scan baseline uses (HashDbLookup in
 *    database.h). That baseline holds one row per file of a previous scan -- millions -- so it has
 *    no choice. This list is a hand-curated policy list, so it fits in memory and the seek is
 *    avoidable.
 *  - No database handle is held for the length of the scan, so the settings UI writing the list
 *    never contends with scanning.
 *
 * kMaxEntries caps how much of the list is held in memory. It is a safety valve, not a policy --
 * the backend caps the list itself at 1,000 -- and past it the rows that fit are still matched while
 * the rest are not skipped by anything, since FD-5533 stopped pushing the list to Core. The load
 * says so loudly, with both counts.
 *
 * KEYS
 *
 * Lowercase hex, matching what FileScanWorker::LookupFileHash produces, so the hot path probes with
 * a string that already exists. `hash_list` stores lowercase too (Upsert normalises), so no
 * conversion happens on either side.
 *
 * One map holds both kinds. A sha1 key is 40 characters and a sha256 key is 64, so they cannot
 * collide, and one probe per digest is cheaper than choosing between two maps first.
 */
class SkipByHashLookup {
public:
    /* What to report for a file that matched. `action` is `safe` or `unsafe` -- the operator's own
     * classification, which decides whether the file is reported allowed or blocked -- and `reason`
     * is their wording, which the report prints. */
    struct Match {
        std::string action;
        std::string reason;
    };

    // The values `action` can take, mirroring HashListDatabase::kActionSafe / kActionUnsafe. Kept as
    // literals rather than including the backend's header: mdproxy does not build against it.
    static constexpr const char *kActionSafe = "safe";
    static constexpr const char *kActionUnsafe = "unsafe";

    static SkipByHashLookup &Instance();

    SkipByHashLookup(const SkipByHashLookup &) = delete;
    SkipByHashLookup &operator=(const SkipByHashLookup &) = delete;

    /* Replaces the snapshot with the sha256 and sha1 rows currently in `dbPath`.
     *
     * An unreadable database, a missing table or an empty `dbPath` all mean "match nothing" and
     * publish an empty snapshot. Only the first of those is a failure, and it is logged as one --
     * see the note in the implementation on why that distinction matters.
     *
     * Call from job setup only, before any task is queued. */
    void Load(const std::string &dbPath);

    /* Publishes an empty snapshot. A job that must not skip anything has to call this: the cache is
     * a process-wide singleton and would otherwise still hold the PREVIOUS job's list, which is the
     * bug FD-7411 fixed for the diff-scan baseline. */
    void Clear();

    /* The match for this digest, or nullptr when there is none.
     *
     * `hex` must be lowercase hex, 64 characters for a sha256 or 40 for a sha1; anything else
     * (empty, the "N/A" placeholder stored for an unreadable file, uppercase) misses. Call it once
     * per digest the caller holds. Safe to call from every worker thread at once. The returned
     * pointer belongs to the snapshot and stays valid for the life of the process -- snapshots are
     * never freed early, see _retired. */
    const Match *Find(const std::string &hex) const;

    /* Whether the snapshot holds any sha1 row, i.e. whether computing a file's sha1 could possibly
     * match anything.
     *
     * The caller consults this BEFORE hashing, because sha1 is the one part of this feature that is
     * not free: it is a whole extra pass over the file, and the scanner is otherwise reading each
     * file exactly once. A list with no sha1 row -- which is every list until someone adds one --
     * therefore costs nothing, and a list with one costs one extra read per file for as long as it
     * is there. That trade belongs to whoever added the row, so it is theirs to make; this just
     * makes sure nobody else pays for it. */
    bool NeedsSha1() const;

    // Rows in the current snapshot. For log lines only.
    size_t Size() const;

private:
    SkipByHashLookup() = default;

    typedef std::unordered_map<std::string, Match> HashMap;

    void Publish(std::unique_ptr<const HashMap> snapshot);

    /* A raw atomic pointer rather than shared_ptr + atomic_load: libstdc++ backs the shared_ptr
     * atomics with a spinlock table, which up to 20 worker threads would hit once per scanned file.
     * Null means "empty snapshot", which is both the initial state and the common one, so the whole
     * hot path collapses to this one load. */
    std::atomic<const HashMap *> _active{ nullptr };

    /* Whether _active holds a sha1 row. Its own flag rather than a scan of the map, because
     * NeedsSha1 is asked once per file and the answer cannot change while a snapshot is current. */
    std::atomic_bool _hasSha1{ false };

    /* Snapshots replaced by a later Load(). A reader may still be inside Find() holding a pointer
     * into one, and there is no cheap way to know when the last one has left, so they are never
     * freed early -- only at process exit. Bounded by the number of Load() calls, i.e. one per
     * scan. */
    std::vector<std::unique_ptr<const HashMap>> _retired;
    std::mutex _retiredMutex;
};
