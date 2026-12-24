#pragma once

/* The three places packages come from. Each makes packages available and stops. */

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../domain/EngineFamily.h"
#include "../domain/PackageDescriptor.h"
#include "../ports/CoreEngineStatusPort.h"
#include "../ports/FileSystemPort.h"
#include "../ports/IEnginePackageCatalog.h"
#include "../ports/IEngineUpdateSessionPort.h"
#include "../ports/IFileDownloadPort.h"
#include "../ports/IPackageDescriptorParser.h"
#include "../ports/IUpdateSource.h"
#include "CentralManagementCache.h"
#include "CentralManagementDownloadPlanner.h"

namespace mdd::update {

/* Packages already on the drive, written there by Smart Touch. The directory is the operator's: MDD
 * reads from it, and removes only the files of a package MD Core durably holds. */
class OfflineUpdateSource final : public IUpdateSource {
public:
    OfflineUpdateSource(FileSystemPort &filesystem, IPackageDescriptorParser &parser,
            DirectoryPath directory = EnginePackageDirectory(),
            UpdateSourceKind kind = UpdateSourceKind::Offline) :
            _filesystem(filesystem), _parser(parser), _directory(std::move(directory)), _kind(kind) {}
    UpdateSourceKind Kind() const override { return _kind; }
    bool HasMore() const override { return _next < _units.size(); }
    std::size_t ConsumedUnits() const override { return _next; }
    std::vector<EngineId> UnattemptedEngines() const override;
    Result<PreparedSource, UpdateFailure> Prepare(const CancellationToken &, const UpdateSourcePrepareContext &) override;

private:
    FileSystemPort &_filesystem;
    IPackageDescriptorParser &_parser;
    DirectoryPath _directory;
    UpdateSourceKind _kind;
    bool _discovered = false;
    std::vector<EngineId> _units;
    std::size_t _next = 0;
};

/* Is there anything in this directory for an offline update to install? Two listings, no parsing:
 * this answers whether to ASK for an update -- without it an automatic update took the update lock
 * on every UI session only to find nothing to do. PackageDiscovery still decides what is
 * installable. Err(PackageDirectoryUnreadable) when the directory exists and cannot be read
 * (FD-8669); an absent directory is Ok(false). */
Result<bool, UpdateFailure> OfflinePackagesArePresent(FileSystemPort &filesystem, const DirectoryPath &directory);

/* FD-8614 -- free space shared by downloads running at the same time into one directory. An
 * archive download starts only when the free space, less what the other downloads in flight have
 * claimed, holds the whole archive. A claim is released when its download ends; the bytes it wrote
 * are then counted by the filesystem itself. Claims count an in-flight archive whole, including
 * what it has already written, so the check can refuse early but never admits more than fits. */
class DownloadSpaceLedger {
public:
    class Claim {
    public:
        Claim() = default;
        Claim(DownloadSpaceLedger *ledger, std::uint64_t bytes) :
                _ledger(ledger), _bytes(bytes) {}
        Claim(Claim &&other) noexcept :
                _ledger(other._ledger), _bytes(other._bytes) { other._ledger = nullptr; }
        Claim &operator=(Claim &&other) noexcept;
        Claim(const Claim &) = delete;
        Claim &operator=(const Claim &) = delete;
        ~Claim() { Release(); }

    private:
        void Release();
        DownloadSpaceLedger *_ledger = nullptr;
        std::uint64_t _bytes = 0;
    };

    /* Without `wait`, a refusal is immediate. With it, a download that does not fit while others
     * hold claims waits for them to end (each release wakes it), and is refused only once no
     * other claim is left -- or the token is cancelled, which ends the others too. */
    Result<Claim, UpdateFailure> Reserve(FileSystemPort &filesystem, const DirectoryPath &directory, std::uint64_t bytes,
            const CancellationToken *wait = nullptr);
    std::uint64_t Claimed() const;
    // Ends every waiting and future waiting reservation (the source is closing).
    void Interrupt();

private:
    mutable std::mutex _mtx;
    std::condition_variable _released;
    std::uint64_t _claimed = 0;
    bool _interrupted = false;
};

/* FD-8614 -- the deployment policy's cap on simultaneous package fetches (FD-7803), shared by every
 * install batch of one operation. With a bounded cap the waiting fetch of the earliest install
 * batch goes first, so the batch the workflow installs next is never queued behind a later one.
 * An unbounded cap admits everything at once. */
class TransferGate {
public:
    explicit TransferGate(ConcurrencyLimit limit) :
            _limit(limit) {}

    class Slot {
    public:
        Slot() = default;
        explicit Slot(TransferGate *gate) :
                _gate(gate) {}
        Slot(Slot &&other) noexcept :
                _gate(other._gate) { other._gate = nullptr; }
        Slot(const Slot &) = delete;
        Slot &operator=(const Slot &) = delete;
        Slot &operator=(Slot &&) = delete;
        ~Slot();

    private:
        TransferGate *_gate = nullptr;
    };

    /* Waits for a free transfer slot; lower `priority` is served first, then arrival order. Each
     * release wakes the waiters. Cancelled, or interrupted by Interrupt(): Err(Cancelled). */
    Result<Slot, UpdateFailure> Enter(std::size_t priority, const CancellationToken &cancellation);
    void Interrupt();
    // Fetches holding a slot right now, and the most that ever held one together.
    std::size_t InUse() const;
    std::size_t Peak() const;
    // Fetches waiting for a slot.
    std::size_t Waiting() const;

private:
    void Leave();

    ConcurrencyLimit _limit;
    mutable std::mutex _mtx;
    std::condition_variable _changed;
    std::size_t _in_use = 0;
    std::size_t _peak = 0;
    std::uint64_t _next_ticket = 0;
    std::vector<std::pair<std::size_t, std::uint64_t>> _waiting; // (priority, ticket)
    bool _interrupted = false;
};

/* Downloads selected packages into the same flat directory used by offline updates.
 * Completed files remain there for the common discovery/import/reclamation workflow.
 * It owns the engines' transfer record for its files (IEngineUpdateSessionPort, FD-8614). */
class PackageDownloadSource final : public IUpdateSource {
public:
    PackageDownloadSource(IFileDownloadPort &downloader, IPackageDescriptorParser &parser,
            FileSystemPort &filesystem, CoreEngineStatusPort &status, IEngineUpdateSessionPort &session,
            std::string base_url, std::string tracking_id, std::vector<EnginePackageOffer> offers,
            UpdateSourceKind kind = UpdateSourceKind::CentralManagement, DownloadSpaceLedger *space = nullptr,
            TransferGate *gate = nullptr, std::size_t priority = 0) :
            _downloader(&downloader), _parser(&parser), _filesystem(&filesystem), _status(&status), _session(&session), _base_url(std::move(base_url)), _tracking_id(std::move(tracking_id)), _offers(std::move(offers)), _kind(kind), _space(space), _gate(gate), _priority(priority) {}

    UpdateSourceKind Kind() const override { return _kind; }

    Result<PreparedSource, UpdateFailure> Prepare(const CancellationToken &, const UpdateSourcePrepareContext &) override;

    /* The batch is being downloaded in its own turn: a space refusal now is final. */
    void MarkFinalAttempt() { _final_attempt = true; }

private:
    /* `attribution` is FD-7613's: the engine this URL belongs to, so the download can be reported
     * while it runs. Only the archive fetch carries it -- a descriptor is a few kilobytes and
     * reporting speed for it would flicker the Engines page. */
    Result<void, UpdateFailure> Fetch(const std::string &relative_url, const CancellationToken &,
            const IFileDownloadPort::DownloadAttribution &attribution = {});
    Result<void, UpdateFailure> FetchFiles(const std::string &relative_url, const CancellationToken &,
            const IFileDownloadPort::DownloadAttribution &attribution);

    IFileDownloadPort *_downloader;
    IPackageDescriptorParser *_parser;
    FileSystemPort *_filesystem;
    /* Read once at Prepare, to plan the downloads against what Core actually RUNS. The same status
     * port as the rest of the workflow -- not a second reader hidden in the catalogue adapter. */
    CoreEngineStatusPort *_status;
    IEngineUpdateSessionPort *_session;
    std::string _base_url;
    std::string _tracking_id;
    std::vector<EnginePackageOffer> _offers;
    UpdateSourceKind _kind;
    DownloadSpaceLedger *_space;
    // Shared with the operation's other batches; without one, the context's limit applies here.
    TransferGate *_gate;
    std::size_t _priority;
    bool _final_attempt = false;
    DirectoryPath _candidate_directory;

    /* Created per Prepare() for the shared package directory. */
    std::unique_ptr<CentralManagementCache> _cache;
};

/* A network catalogue (OPSWAT online, Central Management). FD-8614: the first preparation plans
 * the whole update and starts downloading every install batch at once, all fetches sharing the
 * policy's transfer cap (TransferGate); each preparation then waits only for its own batch. No
 * engine waits for another to be INSTALLED before it downloads. Install batches keep the
 * deployment phases and the delivery policy's size, so installation is unchanged. A batch whose download is refused for space while
 * other batches hold it is downloaded again in its turn, once earlier batches have been installed
 * and reclaimed; a failure in one batch does not cancel the others. */
class CatalogUpdateSource final : public IUpdateSource {
public:
    CatalogUpdateSource(UpdateSourceKind kind, IEnginePackageCatalog &catalog,
            IFileDownloadPort &downloader, IPackageDescriptorParser &parser, FileSystemPort &filesystem,
            CoreEngineStatusPort &status, IEngineUpdateSessionPort &session,
            DirectoryPath cache_root = EnginePackageDirectory()) :
            _kind(kind), _catalog(catalog), _downloader(downloader), _parser(parser), _filesystem(filesystem), _status(status), _session(session), _cache_root(std::move(cache_root)) {}
    UpdateSourceKind Kind() const override { return _kind; }
    bool HasMore() const override { return _offered && _next < _units.size(); }
    std::size_t ConsumedUnits() const override { return _next; }
    std::vector<EngineId> UnattemptedEngines() const override;
    Result<PreparedSource, UpdateFailure> Prepare(const CancellationToken &cancellation,
            const UpdateSourcePrepareContext &context) override;
    void Close() override;
    ~CatalogUpdateSource() override { Close(); }

private:
    /* The operation's token, plus Close(): background downloads outlive one Prepare call. */
    class AcquisitionCancellation final : public CancellationToken {
    public:
        explicit AcquisitionCancellation(const CancellationToken &operation) :
                _operation(operation) {}
        bool IsCancelled() const override { return _closed.load() || _operation.IsCancelled(); }
        void Close() { _closed.store(true); }

    private:
        const CancellationToken &_operation;
        std::atomic<bool> _closed{ false };
    };

    struct Batch {
        std::size_t first = 0;
        std::size_t count = 0;
        std::unique_ptr<PackageDownloadSource> source;
        std::future<Result<PreparedSource, UpdateFailure>> download;
    };

    void StartDownloads(const CancellationToken &cancellation, const UpdateSourcePrepareContext &context);

    UpdateSourceKind _kind;
    IEnginePackageCatalog &_catalog;
    IFileDownloadPort &_downloader;
    IPackageDescriptorParser &_parser;
    FileSystemPort &_filesystem;
    CoreEngineStatusPort &_status;
    IEngineUpdateSessionPort &_session;
    DirectoryPath _cache_root;
    std::optional<EnginePackageCatalog> _offered;
    std::vector<std::vector<EnginePackageOffer>> _units;
    std::size_t _next = 0;
    DownloadSpaceLedger _space;
    std::unique_ptr<TransferGate> _gate;
    std::unique_ptr<AcquisitionCancellation> _acquisition;
    std::vector<Batch> _batches;
    std::size_t _next_batch = 0;
    UpdateSourcePrepareContext _download_context;
};

} // namespace mdd::update
