#include "SkipByHashLookup.h"

#include "../../utils/Logging.h"
#include "SQLiteCpp/SQLiteCpp.h"

namespace {

/* A safety valve on how much of the list is held in memory, not a policy.
 *
 * The policy lives in mdd-drive-backend: HashListDatabase::kMaxEntries, which the operator is shown
 * and counted toward. This tracks it so that a list built under that ceiling always fits here --
 * anything less would mean the product accepts rows it then refuses to match.
 *
 * FD-7627 moved both from their FD-7632 values (1,000 there, 50,000 here). The list is now fed from
 * Central Management, imported from a CSV, and arrives by the tens of thousands rather than being
 * typed in, so the old headroom stopped being headroom.
 *
 * WHAT IT COSTS AT THIS SIZE. One entry is a hex key -- 64 bytes for a sha256, heap-allocated --
 * plus a Match holding `action` (short, stays in the small-string buffer) and `reason`, which the
 * store caps at 255 characters. So a full 100,000-row list is roughly 10 MB of keys, up to ~25 MB
 * of reasons if every one of them is at the cap, and ~6 MB of map overhead: tens of megabytes,
 * against a low-hardware target of 4 GB, and only for rows that actually exist. That is the same
 * reasoning FD-7411 used to reject `mmap_size`, which cost 363 MB of RSS -- an order of magnitude
 * more, for a lookup that had somewhere else to go.
 *
 * It stays a valve anyway, for the device upgraded from a build whose ceiling was 5,000,000: a new
 * ceiling refuses ADDITIONS, it does not remove what is already stored.
 *
 * What exceeding it costs has CHANGED, and this is the part worth knowing. It used to be nothing
 * much: MDD still pushed the whole list to MD Core, so a file not skipped here was skipped there,
 * one upload later. FD-5533 removed that push. Core no longer has the list, so a row that does not
 * make it into this snapshot is not skipped by anything at all. */
constexpr size_t kMaxEntries = 100000;

} // namespace

SkipByHashLookup &SkipByHashLookup::Instance() {
    // Thread-safe since C++11 (magic static).
    static SkipByHashLookup instance;
    return instance;
}

void SkipByHashLookup::Publish(std::unique_ptr<const HashMap> snapshot) {
    const HashMap *raw = snapshot ? snapshot.get() : nullptr;
    if (raw != nullptr && raw->empty()) {
        // An empty map and no map mean the same thing to Find(), and null is the cheaper of the two
        // to test -- so normalise here and let the hot path have its single load.
        raw = nullptr;
    }

    /* Whether any sha1 row is present, computed once here instead of per file. Set BEFORE the
     * pointer is published, so a reader that sees the new snapshot never sees a stale answer for
     * it -- the release store below is what orders the two. */
    bool hasSha1 = false;
    if (raw != nullptr) {
        for (const auto &entry : *raw) {
            if (entry.first.size() == 40) {
                hasSha1 = true;
                break;
            }
        }
    }
    _hasSha1.store(hasSha1, std::memory_order_relaxed);

    if (snapshot) {
        std::lock_guard<std::mutex> lock(_retiredMutex);
        _retired.push_back(std::move(snapshot));
    }

    _active.store(raw, std::memory_order_release);
}

void SkipByHashLookup::Load(const std::string &dbPath) {
    if (dbPath.empty()) {
        // MDD sent no path: an older backend, or a build with the feature off.
        Clear();
        return;
    }

    auto snapshot = std::make_unique<HashMap>();
    bool truncated = false;
    try {
        /* OPEN_READONLY, and it needs nothing from the filesystem but read permission on this one
         * file: MDD keeps hashes.db3 in journal_mode=DELETE (HashListDatabase::UseRollbackJournal)
         * precisely so that holds. It was WAL, and a WAL reader must ATTACH the -shm, i.e. write
         * next to a database it only reads -- which this process, running unprivileged, cannot
         * always do. When it could not, the open threw and every listed file went to MD Core again,
         * looking from the outside exactly like a device with an empty list. Same shape of failure
         * mdd-drive-backend hit on the diff-scan baseline, and it settled on the same fix.
         *
         * The busy timeout is what is left to guard: a rollback-journal writer holds an EXCLUSIVE
         * lock for the length of a commit, so an operator editing the list at the instant a job
         * starts could otherwise turn this into SQLITE_BUSY. Waiting a few seconds is free here --
         * this runs once per job, not per file. */
        SQLite::Database db(dbPath, SQLite::OPEN_READONLY);
        db.setBusyTimeout(5000);

        /* Asked directly instead of letting the SELECT fail, because the two failures mean opposite
         * things. A device whose settings database has no hash_list yet is a normal, empty state; a
         * SELECT that fails for any OTHER reason means the list is there and we could not read it,
         * which silently sends every listed file to Core. Only the second is worth an error. */
        {
            SQLite::Statement exists(db,
                    "SELECT 1 FROM sqlite_master WHERE type='table' AND name='hash_list'");
            if (!exists.executeStep()) {
                logWrite(LogLevel::info, 0,
                        "SkipByHashLookup::Load: no skip-by-hash list on this device yet", dbPath);
                Clear();
                return;
            }
        }

        /* sha256 and sha1 -- see the header. md5 is filtered out in SQL rather than in the loop so
         * an md5-heavy list does not count towards the cap with rows that could never match. */
        SQLite::Statement query(db,
                "SELECT hash, action, reason FROM hash_list "
                "WHERE hash_type IN ('sha256', 'sha1')");
        while (query.executeStep()) {
            if (snapshot->size() >= kMaxEntries) {
                truncated = true;
                break;
            }
            auto hash = query.getColumn(0).getString();
            if (hash.size() != 64 && hash.size() != 40) {
                // The table's CHECK constraint makes this unreachable; skip rather than trust it.
                continue;
            }
            Match match;
            match.action = query.getColumn(1).getString();
            match.reason = query.getColumn(2).getString();
            /* An action this build does not recognise is dropped, not guessed at. Pushing such a
             * hash down either branch would report a matching file with the opposite verdict, which
             * is the worst outcome available here -- and Core, which holds the same row, will still
             * handle it correctly. */
            if (match.action != kActionSafe && match.action != kActionUnsafe) {
                logWrite(LogLevel::error, 0,
                        "SkipByHashLookup::Load: ignoring a row with an unrecognised action",
                        match.action);
                continue;
            }
            snapshot->emplace(std::move(hash), std::move(match));
        }
    } catch (const std::exception &e) {
        /* A real failure, and the consequence is worth spelling out: every listed file is uploaded
         * to Core again, so the scan still reports the right verdicts but loses the transfer saving
         * entirely -- and from the outside that looks exactly like a device with an empty list.
         *
         * "unable to open database file" / "database is locked" on a file that exists means the
         * file is not in the mode described above -- an orphaned <db>-shm next to it (this process
         * cannot attach one it cannot write), or a hot <db>-journal left by a writer that died
         * mid-commit, which a read-only connection is not allowed to roll back. */
        logWrite(LogLevel::error, 0,
                std::string("SkipByHashLookup::Load FAILED, listed files will be uploaded to MD Core "
                            "again -- check read permission on the file and that no -shm / -journal "
                            "sidecar is stranded beside it: ") +
                        e.what(),
                dbPath);
        Clear();
        return;
    }

    if (truncated) {
        /* KEPT, not discarded -- the reverse of what this did before.
         *
         * It used to refuse the whole snapshot, on the grounds that MD Core held the same list and
         * would skip every one of those files anyway, one upload later, so a partial snapshot was
         * just an inconsistent version of an outcome that was already correct. FD-5533 removed that
         * push. Discarding now means NOTHING skips any of them, i.e. one row too many silently turns
         * the entire feature off. Keeping what fits skips most of them instead, which is strictly
         * better than skipping none.
         *
         * Loud, and with both numbers, because the rows past the cap are genuinely not skipped and
         * that is not visible anywhere else -- a scan that reads them looks exactly like a scan of
         * files nobody listed. */
        logWrite(LogLevel::error, 0,
                simple_format("SkipByHashLookup::Load: skip-by-hash list is larger than the "
                              "in-memory cap of %; the first % rows are matched and the rest are "
                              "NOT skipped by anything -- remove some entries",
                        static_cast<double>(kMaxEntries), static_cast<double>(snapshot->size())),
                {});
    }

    const auto loaded = snapshot->size();
    Publish(std::move(snapshot));
    logWrite(LogLevel::info, 0, "SkipByHashLookup::Load loaded skip-by-hash entries",
            static_cast<double>(loaded));
}

void SkipByHashLookup::Clear() {
    Publish(nullptr);
}

const SkipByHashLookup::Match *SkipByHashLookup::Find(const std::string &hex) const {
    // The whole cost of this feature on a device with an empty list.
    const HashMap *snapshot = _active.load(std::memory_order_acquire);
    if (snapshot == nullptr) {
        return nullptr;
    }

    /* Guards the "N/A" placeholder, an md5 (which is never loaded, so a probe with one could only
     * ever miss), and any caller that has not lowercased -- see the header's note on the keys. */
    if (hex.size() != 64 && hex.size() != 40) {
        return nullptr;
    }

    const auto found = snapshot->find(hex);
    return found == snapshot->end() ? nullptr : &found->second;
}

bool SkipByHashLookup::NeedsSha1() const {
    /* Reads the pointer too, so an empty snapshot answers false without consulting the flag: Clear()
     * sets the flag first and the pointer second, and this is the ordering that makes the pair
     * consistent for a reader. */
    if (_active.load(std::memory_order_acquire) == nullptr) {
        return false;
    }
    return _hasSha1.load(std::memory_order_relaxed);
}

size_t SkipByHashLookup::Size() const {
    const HashMap *snapshot = _active.load(std::memory_order_acquire);
    return snapshot == nullptr ? 0 : snapshot->size();
}
