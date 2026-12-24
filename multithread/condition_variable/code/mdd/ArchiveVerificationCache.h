#pragma once

/* FD-7959 -- verify an in-session engine archive ONCE, and never on the caller's thread.
 *
 * DlOpswatEngineDownloader::GetEngineStatus() answers the Engines page's 2 s EngineStatus poll, and
 * it used to SHA-256 every archive in /data/updates/wins_defs whose verdict it had not cached yet.
 * The cache starts empty at every boot, and the lock guarding it was released across the hash, so
 * every poll that arrived meanwhile missed and hashed the SAME files again.
 *
 * Measured on 4.4.10.14175, booted from a Smart Touch whose copy had filled wins_defs with the
 * Windows definitions: 136 polls piled up between 03:14:07 and 03:20:03, CPU at 100%, and the
 * first EngineStatus reply reached the UI after ~6 minutes. Until then the page had no engine list
 * at all, so every tab read "Waiting on ... engines" instead of "Licensed". A dev drive with an
 * empty wins_defs never reproduces it, which is why it looked SMC-only.
 *
 * Now a caller only ever READS a verdict. The first to find an archive unknown queues it, and one
 * worker hashes the queue one file at a time -- parallel reads of the same stick are what made the
 * pile-up slow, so they are not reintroduced here. Until the verdict lands the archive reads as
 * Pending, which the caller treats like a file still being written: no row, so the licence fills
 * that engine in as "Licensed" (LicensedInSessionRows) instead of the page going blank.
 *
 * PURE apart from the injected functions, so the whole contract is testable without a drive:
 * `hasher` is the hash (returns "" on failure), `launcher` starts the worker (a detached thread in
 * production, inline in tests), and `on_mismatch` hears about each bad archive once per version of
 * the file -- the poll that used to log it would now log it every 2 s. */

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>

class ArchiveVerificationCache {
public:
    enum class Verdict { Pending,
        Ok,
        Bad };

    using Hasher = std::function<std::string(const std::string &path)>;
    using Launcher = std::function<void(std::function<void()>)>;
    using MismatchReporter = std::function<void(const std::string &path, const std::string &expected, const std::string &actual)>;

    ArchiveVerificationCache(Hasher hasher, Launcher launcher, MismatchReporter on_mismatch = {}) :
            _hasher(std::move(hasher)), _launcher(std::move(launcher)), _on_mismatch(std::move(on_mismatch)) {}

    /* Never blocks on a hash. `expected_hash` must already be lower case.
     *
     * The key is (size, mtime, expected hash): a file rewritten in place, or a descriptor that now
     * names a different package, is a different question and gets asked again. */
    Verdict Lookup(const std::string &path, std::uintmax_t size, std::int64_t mtime, const std::string &expected_hash) {
        bool start_worker = false;
        {
            std::lock_guard<std::mutex> lock(_mtx);
            auto &entry = _entries[path];
            if (entry.queued_or_known && entry.size == size && entry.mtime == mtime && entry.expected_hash == expected_hash) {
                return entry.verdict;
            }
            entry = Entry{ size, mtime, expected_hash, Verdict::Pending, true };
            _queue.push_back(path);
            if (!_worker_running) {
                _worker_running = true;
                start_worker = true;
            }
        }
        if (start_worker) {
            _launcher([this] { DrainQueue(); });
        }
        return Verdict::Pending;
    }

    /* FD-7963 -- the downloader's question: the same verdict, waited for.
     *
     * The downloader has to know whether an archive is intact before it drops the package it
     * replaces, so unlike the poll it cannot move on while the answer is Pending. It asks through
     * the SAME queue and the SAME single worker as Lookup(), so an archive a poll already queued is
     * not hashed a second time. Two hashers side by side -- the downloader's own and the poll's --
     * are what held OPSWAT Predictive Alin AI in "Prepared" for minutes after its download.
     *
     * Returns Ok or Bad, or Pending when there is no verdict to give: the file could not be read,
     * or it changed while this caller waited. */
    Verdict Await(const std::string &path, std::uintmax_t size, std::int64_t mtime, const std::string &expected_hash) {
        if (const auto first = Lookup(path, size, mtime, expected_hash); first != Verdict::Pending) {
            return first;
        }
        std::unique_lock<std::mutex> lock(_mtx);
        const auto same_version = [&](const Entry &entry) {
            return entry.size == size && entry.mtime == mtime && entry.expected_hash == expected_hash;
        };
        _settled.wait(lock, [&] {
            const auto &entry = _entries[path];
            return !same_version(entry) || !entry.queued_or_known || entry.verdict != Verdict::Pending;
        });
        const auto &entry = _entries[path];
        return same_version(entry) && entry.queued_or_known ? entry.verdict : Verdict::Pending;
    }

private:
    struct Entry {
        std::uintmax_t size = 0;
        std::int64_t mtime = 0;
        std::string expected_hash;
        Verdict verdict = Verdict::Pending;
        bool queued_or_known = false;
    };

    void DrainQueue() {
        for (;;) {
            std::string path;
            Entry wanted;
            {
                std::lock_guard<std::mutex> lock(_mtx);
                if (_queue.empty()) {
                    _worker_running = false;
                    return;
                }
                path = _queue.front();
                _queue.pop_front();
                wanted = _entries[path];
            }

            // The lock is NOT held across the hash: a poll must never wait on one.
            const auto actual = _hasher(path);

            std::unique_lock<std::mutex> lock(_mtx);
            auto &entry = _entries[path];
            /* Every pass settles something an Await() may be waiting on. */
            _settled.notify_all();
            if (entry.size != wanted.size || entry.mtime != wanted.mtime || entry.expected_hash != wanted.expected_hash) {
                continue; // re-queued for a newer version of the file meanwhile; that pass decides
            }
            if (actual.empty()) {
                /* Could not read it: unknown rather than bad, so the next poll asks again instead
                 * of the engine staying hidden until the file changes. */
                entry.queued_or_known = false;
                continue;
            }
            entry.verdict = (actual == entry.expected_hash) ? Verdict::Ok : Verdict::Bad;
            if (entry.verdict == Verdict::Bad && _on_mismatch) {
                const auto expected = entry.expected_hash;
                lock.unlock();
                _on_mismatch(path, expected, actual);
            }
        }
    }

    Hasher _hasher;
    Launcher _launcher;
    MismatchReporter _on_mismatch;
    std::mutex _mtx;
    std::condition_variable _settled;
    std::map<std::string, Entry> _entries;
    std::deque<std::string> _queue;
    bool _worker_running = false;
};
