#include "UpdateSources.h"
#include "PackageDiscovery.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <optional>
#include <vector>

#include "../../../xplat/utils/Logging.h"
#include "../domain/BootstrapEngines.h"
#include "../domain/EngineCatalog.h"
#include "CentralManagementDownloadPlanner.h"

namespace mdd::update {

namespace {

// Source-independent phase order: transfers are queued in it, and where delivery is
// bounded a batch never crosses a phase boundary (DeploymentBatchSize).
template <typename Unit, typename Identity>
void OrderDeploymentUnits(std::vector<Unit> &units, Identity identity) {
    std::stable_sort(units.begin(), units.end(), [&](const auto &left, const auto &right) {
        return DeploymentPhaseFor(identity(left)) < DeploymentPhaseFor(identity(right));
    });
}

/* FD-8658 -- PHASES SEPARATE INSTALLATIONS ONLY WHERE DELIVERY IS BOUNDED. A bounded host admits a
 * limited number of engines at a time, and there the phases keep a heavy specialty engine from starting
 * while the antivirus engines before it settle. An unbounded host (hardware tier 4 and 5) admits every
 * engine at once, so one batch holds them all: QA's tier-4 drive installed the antivirus engines, then
 * Bitdefender, then DLP, then Vulnerability, each in its own run after the previous one -- Vulnerability,
 * downloaded first, became Active among the last. */
template <typename Unit, typename Identity>
std::size_t DeploymentBatchSize(const std::vector<Unit> &units, std::size_t next,
        const UpdateSourcePrepareContext &context, Identity identity) {
    if (context.units.IsUnbounded())
        return units.size() - next;
    const auto phase = DeploymentPhaseFor(identity(units[next]));
    auto end = next;
    while (end < units.size() && DeploymentPhaseFor(identity(units[end])) == phase)
        ++end;
    return context.units.For(end - next);
}

} // namespace

Result<PreparedSource, UpdateFailure> OfflineUpdateSource::Prepare(
        const CancellationToken &cancel, const UpdateSourcePrepareContext &context) {
    using Answer = Result<PreparedSource, UpdateFailure>;
    if (cancel.IsCancelled())
        return Answer::Err(UpdateFailure::Cancelled);
    PreparedSource prepared;
    prepared.package_directory = _directory;
    if (!_discovered) {
        // Parsed descriptor identities own the unit scope, including renamed local files.
        // Archive filenames only identify orphan candidates for the common discovery report.
        const auto descriptors = _filesystem.List(_directory, ".yml");
        if (descriptors.IsErr())
            return Answer::Err(descriptors.Error());
        auto paths = descriptors.Value();
        const auto archives = _filesystem.List(_directory, ".zip");
        if (archives.IsOk())
            paths.insert(paths.end(), archives.Value().begin(), archives.Value().end());
        for (const auto &path : paths) {
            const auto family = EngineFamily::OfPackageFileName(path.FileName());
            EngineId engine;
            if (path.Extension() == ".yml") {
                const auto parsed = _parser.Parse(path);
                engine = parsed.IsOk() ? parsed.Value().Id()
                                       : EngineId(family ? path.FileName().substr(0, path.FileName().find('-')) : path.FileName());
            } else if (family) {
                /* A batch discovers its whole family, so an archive whose family already has a unit is
                 * swept by that unit. A unit of its own would find nothing and fail the update (FD-8838).
                 * Descriptors are listed first, so their units are already here. */
                if (std::any_of(_units.begin(), _units.end(), [&](const EngineId &unit) { return family->Includes(unit); }))
                    continue;
                engine = EngineId(path.FileName().substr(0, path.FileName().find('-')));
            } else
                continue;
            if (IsBootstrapEngine(engine))
                continue;
            if (std::find(_units.begin(), _units.end(), engine) == _units.end())
                _units.push_back(engine);
        }
        OrderDeploymentUnits(_units, [](const EngineId &id) { return id; });
        _discovered = true;
    }
    if (!HasMore())
        return Answer::Err(UpdateFailure::NoPackagesAvailable);
    const auto count = DeploymentBatchSize(_units, _next, context, [](const EngineId &id) { return id; });
    for (unsigned i = 0; i < count; ++i) {
        const auto engine = _units[_next++];
        prepared.engine_scope.push_back(engine);
    }
    return Answer::Ok(std::move(prepared));
}

namespace {

std::string FileNameOf(const std::string &url) {
    const auto slash = url.find_last_of('/');
    return slash == std::string::npos ? url : url.substr(slash + 1);
}

} // namespace

Result<bool, UpdateFailure> OfflinePackagesArePresent(FileSystemPort &filesystem, const DirectoryPath &directory) {
    auto descriptors = filesystem.List(directory, ".yml");
    auto archives = filesystem.List(directory, ".zip");
    /* FD-8669: a directory that exists and cannot be read is a damaged drive, and is said so. Treated
     * as "nothing to offer", the Gilead drive's unreadable /data/updates/defs told the operator
     * "Local updates are not available" while every engine stayed uninstalled. */
    for (const auto *listed : { &descriptors, &archives }) {
        if (listed->IsErr() && listed->Error() == UpdateFailure::PackageDirectoryUnreadable) {
            return Result<bool, UpdateFailure>::Err(UpdateFailure::PackageDirectoryUnreadable);
        }
    }
    /* An absent directory has nothing to offer. It is not an error to report: a drive with no local
     * packages is the ordinary state of a drive that has never been near a Smart Touch. */
    if (descriptors.IsErr() || archives.IsErr()) {
        return Result<bool, UpdateFailure>::Ok(false);
    }
    return Result<bool, UpdateFailure>::Ok(!descriptors.Value().empty() && !archives.Value().empty());
}

DownloadSpaceLedger::Claim &DownloadSpaceLedger::Claim::operator=(Claim &&other) noexcept {
    if (this != &other) {
        Release();
        _ledger = other._ledger;
        _bytes = other._bytes;
        other._ledger = nullptr;
    }
    return *this;
}

void DownloadSpaceLedger::Claim::Release() {
    if (_ledger == nullptr)
        return;
    {
        std::lock_guard<std::mutex> lock(_ledger->_mtx);
        _ledger->_claimed -= _bytes;
    }
    _ledger->_released.notify_all();
    _ledger = nullptr;
}

Result<DownloadSpaceLedger::Claim, UpdateFailure> DownloadSpaceLedger::Reserve(
        FileSystemPort &filesystem, const DirectoryPath &directory, std::uint64_t bytes, const CancellationToken *wait) {
    using Answer = Result<Claim, UpdateFailure>;
    std::unique_lock<std::mutex> lock(_mtx);
    for (;;) {
        if (wait != nullptr && wait->IsCancelled())
            return Answer::Err(UpdateFailure::Cancelled);
        const auto available = filesystem.AvailableSpace(directory);
        if (available.IsErr())
            return Answer::Err(available.Error());
        if (available.Value() >= _claimed && available.Value() - _claimed >= bytes) {
            _claimed += bytes;
            return Answer::Ok(Claim(this, bytes));
        }
        if (wait == nullptr || _claimed == 0)
            return Answer::Err(UpdateFailure::InsufficientDiskSpace);
        const auto claimed = _claimed;
        _released.wait(lock, [&] { return _claimed != claimed || wait->IsCancelled() || _interrupted; });
        if (_interrupted)
            return Answer::Err(UpdateFailure::Cancelled);
    }
}

void DownloadSpaceLedger::Interrupt() {
    {
        std::lock_guard<std::mutex> lock(_mtx);
        _interrupted = true;
    }
    _released.notify_all();
}

std::uint64_t DownloadSpaceLedger::Claimed() const {
    std::lock_guard<std::mutex> lock(_mtx);
    return _claimed;
}

TransferGate::Slot::~Slot() {
    if (_gate != nullptr)
        _gate->Leave();
}

Result<TransferGate::Slot, UpdateFailure> TransferGate::Enter(std::size_t priority, const CancellationToken &cancellation) {
    using Answer = Result<Slot, UpdateFailure>;
    std::unique_lock<std::mutex> lock(_mtx);
    const auto ticket = _next_ticket++;
    const std::pair<std::size_t, std::uint64_t> me{ priority, ticket };
    _waiting.push_back(me);
    const auto cap = _limit.For(static_cast<std::size_t>(-1));
    const auto first = [&] { return *std::min_element(_waiting.begin(), _waiting.end()) == me; };
    _changed.wait(lock, [&] { return _interrupted || cancellation.IsCancelled() || (_in_use < cap && first()); });
    _waiting.erase(std::find(_waiting.begin(), _waiting.end(), me));
    if (_interrupted || cancellation.IsCancelled()) {
        _changed.notify_all();
        return Answer::Err(UpdateFailure::Cancelled);
    }
    ++_in_use;
    _peak = std::max(_peak, _in_use);
    // With a cap above one, the next waiter may also have a slot.
    _changed.notify_all();
    return Answer::Ok(Slot(this));
}

void TransferGate::Leave() {
    {
        std::lock_guard<std::mutex> lock(_mtx);
        --_in_use;
    }
    _changed.notify_all();
}

void TransferGate::Interrupt() {
    {
        std::lock_guard<std::mutex> lock(_mtx);
        _interrupted = true;
    }
    _changed.notify_all();
}

std::size_t TransferGate::InUse() const {
    std::lock_guard<std::mutex> lock(_mtx);
    return _in_use;
}

std::size_t TransferGate::Waiting() const {
    std::lock_guard<std::mutex> lock(_mtx);
    return _waiting.size();
}

std::size_t TransferGate::Peak() const {
    std::lock_guard<std::mutex> lock(_mtx);
    return _peak;
}

Result<void, UpdateFailure> PackageDownloadSource::Fetch(const std::string &relative_url,
        const CancellationToken &cancellation, const IFileDownloadPort::DownloadAttribution &attribution) {
    if (relative_url.empty()) {
        return Result<void, UpdateFailure>::Ok();
    }
    const bool tracked = !attribution.engine_id.empty();
    const auto artifact = attribution.content_type == "database" ? PackageArtifact::Database : PackageArtifact::Engine;
    auto fetched = FetchFiles(relative_url, cancellation, attribution);
    if (tracked) {
        if (fetched.IsOk())
            _session->OnArtifactCompleted(attribution.engine_id, artifact);
        else if (fetched.Error() == UpdateFailure::Cancelled || (fetched.Error() == UpdateFailure::InsufficientDiskSpace && _space != nullptr && !_final_attempt))
            _session->OnArtifactRequeued(attribution.engine_id, artifact);
        else
            _session->OnArtifactFailed(attribution.engine_id, artifact);
    }
    return fetched;
}

Result<void, UpdateFailure> PackageDownloadSource::FetchFiles(const std::string &relative_url,
        const CancellationToken &cancellation, const IFileDownloadPort::DownloadAttribution &attribution) {
    if (cancellation.IsCancelled()) {
        return Result<void, UpdateFailure>::Err(UpdateFailure::Cancelled);
    }

    /* Already here, descriptor and archive both? Then there is nothing to fetch.
     *
     * Central Management offers `engine_url` unconditionally, so without this a run re-downloaded
     * engine archives it already held byte-for-byte -- observed for agatha, ahnlab, avira and
     * bitdefender in one real run. The cache owns the answer; this does not re-derive it. */
    if (_cache->AlreadyComplete(relative_url, &cancellation)) {
        logWrite(LogLevel::info, 0,
                std::string("FD-5461 ") + Describe(_kind) + ": " + FileNameOf(relative_url) + " is already in the cache; not downloading it again",
                nullptr);
        return Result<void, UpdateFailure>::Ok();
    }
    if (!attribution.engine_id.empty()) {
        _session->OnArtifactStarted(attribution.engine_id,
                attribution.content_type == "database" ? PackageArtifact::Database : PackageArtifact::Engine);
    }

    const auto url = _base_url + relative_url;
    const auto descriptor_name = FileNameOf(url);
    if (descriptor_name.empty()) {
        return Result<void, UpdateFailure>::Err(UpdateFailure::InvalidPackageSet);
    }

    /* Descriptor first, then ask the parser what archive it references. The implementation this
     * replaces searched the raw YAML text for the first line containing "url" and split it on ':'
     * -- which happens to work only because the archive block comes first. There is one descriptor
     * interpretation path now, and this is it. */
    const auto descriptor_path = _candidate_directory.File(descriptor_name);
    auto descriptor = _downloader->Download(url, descriptor_path, _tracking_id, {}, &cancellation);
    if (descriptor.IsErr()) {
        return descriptor;
    }

    auto parsed = _parser->Parse(descriptor_path);
    if (parsed.IsErr()) {
        return Result<void, UpdateFailure>::Err(parsed.Error());
    }
    if (!attribution.engine_id.empty() && (parsed.Value().Id() != EngineId(attribution.engine_id) || (attribution.content_type == "engine" && parsed.Value().ContentType() != PackageContentType::Engine) || (attribution.content_type == "database" && parsed.Value().ContentType() != PackageContentType::Database))) {
        return Result<void, UpdateFailure>::Err(UpdateFailure::InvalidPackageSet);
    }
    DownloadSpaceLedger own_space;
    auto claim = (_space != nullptr ? *_space : own_space).Reserve(*_filesystem, _candidate_directory, parsed.Value().archive.size, _final_attempt ? &cancellation : nullptr);
    if (claim.IsErr()) {
        return Result<void, UpdateFailure>::Err(claim.Error());
    }
    const auto archive_name = parsed.Value().archive.name;

    /* Central Management serves the archive from the same directory as its descriptor. */
    const auto archive_url = url.substr(0, url.find_last_of('/') + 1) + archive_name;
    auto archive_attribution = attribution;
    archive_attribution.source = _kind == UpdateSourceKind::Online ? "opswat" : "ocm";
    if (archive_attribution.engine_name.empty() && !parsed.Value().engine_name.empty()) {
        archive_attribution.engine_name = parsed.Value().engine_name;
    }
    return _downloader->Download(archive_url, _candidate_directory.File(archive_name), _tracking_id, archive_attribution, &cancellation);
}

Result<PreparedSource, UpdateFailure> PackageDownloadSource::Prepare(
        const CancellationToken &cancellation, const UpdateSourcePrepareContext &context) {
    if (cancellation.IsCancelled()) {
        return Result<PreparedSource, UpdateFailure>::Err(UpdateFailure::Cancelled);
    }
    if (_offers.empty()) {
        return Result<PreparedSource, UpdateFailure>::Err(UpdateFailure::NoPackagesAvailable);
    }

    _candidate_directory = context.work_directory;
    _cache = std::make_unique<CentralManagementCache>(*_filesystem, *_parser, _candidate_directory, context.verify_archive);

    auto directory = _filesystem->CreateDirectories(_candidate_directory);
    if (directory.IsErr()) {
        return Result<PreparedSource, UpdateFailure>::Err(directory.Error());
    }

    // Validate catalogue identities without pruning the shared offline package directory.
    auto reconciled = _cache->Reconcile(_offers);
    if (reconciled.IsErr()) {
        return Result<PreparedSource, UpdateFailure>::Err(reconciled.Error());
    }

    /* What this update NEEDS of the offer, decided against what MD Core runs. A read that fails
     * plans as if nothing were installed -- fetching more than necessary, never less. */
    auto installed = _status->FetchPackages();
    if (installed.IsErr()) {
        logWrite(LogLevel::warn, 0,
                std::string("FD-7593 Central Management: MD Core's package list was unreadable (") + Describe(installed.Error()) + "); planning downloads as if nothing were installed",
                nullptr);
    }
    const auto plans = PlanCentralManagementDownloads(
            _offers, installed.IsOk() ? installed.Value() : std::vector<CorePackage>{});

    for (const auto &plan : plans) {
        if (plan.fetch_engine || plan.fetch_database) {
            _session->RegisterPendingEngine(plan.offer.engine_id, std::string{},
                    static_cast<std::uint8_t>((plan.fetch_engine ? ArtifactBit(PackageArtifact::Engine) : 0) | (plan.fetch_database ? ArtifactBit(PackageArtifact::Database) : 0)));
        }
    }

    /* Engine and database are independent fetches: different file names, different progress keys.
     * A fetch keeps its descriptor and archive together, because the archive's URL is only known
     * once the descriptor is parsed. */
    struct FetchTask {
        std::string url;
        IFileDownloadPort::DownloadAttribution attribution;
    };
    std::vector<FetchTask> tasks;
    tasks.reserve(plans.size() * 2);
    for (const auto &plan : plans) {
        if (plan.fetch_engine) {
            tasks.push_back({ plan.offer.engine_url, { plan.offer.engine_id, std::string{}, "engine" } });
        }
        if (plan.fetch_database) {
            tasks.push_back({ plan.offer.database_url, { plan.offer.engine_id, std::string{}, "database" } });
        } else if (!plan.offer.database_url.empty()) {
            logWrite(LogLevel::info, 0,
                    std::string("FD-5461 ") + Describe(_kind) + ": " + plan.offer.engine_id + " database " + plan.offer.offered_database_version + " is exactly what MD Core runs; not downloading it",
                    nullptr);
        }
    }

    logWrite(LogLevel::info, 0,
            std::string("FD-5461 ") + Describe(_kind) + ": " + std::to_string(tasks.size()) + " package file(s) to fetch, concurrency=" + Describe(context.downloads) + (_gate != nullptr ? " shared by every install batch" : ""),
            nullptr);

    // A failed preparation cannot commit. Cancel sibling network transfers while preserving the
    // first real failure; do not cancel the caller's token or misreport this as user cancellation.
    class BatchCancellation final : public CancellationToken {
    public:
        explicit BatchCancellation(const CancellationToken &parent) :
                _parent(parent) {}
        bool IsCancelled() const override { return _failed.load() || _parent.IsCancelled(); }
        void Fail() { _failed.store(true); }

    private:
        const CancellationToken &_parent;
        std::atomic<bool> _failed{ false };
    } batch_cancellation(cancellation);
    std::mutex failure_mutex;
    std::optional<UpdateFailure> first_failure;
    // With a shared gate the policy's cap also holds across this operation's other batches.
    ForEachConcurrently(tasks.size(), context.downloads, [&](std::size_t index) {
        UpdateFailure failure = UpdateFailure::StagingFailure;
        try {
            std::optional<TransferGate::Slot> slot;
            auto entered = _gate != nullptr ? _gate->Enter(_priority, batch_cancellation)
                                            : Result<TransferGate::Slot, UpdateFailure>::Ok(TransferGate::Slot());
            if (entered.IsErr()) {
                failure = entered.Error();
            } else {
                slot.emplace(std::move(entered).TakeValue());
                const auto admitted = context.admit_transfer ? context.admit_transfer(batch_cancellation)
                                                             : Result<void, UpdateFailure>::Ok();
                if (admitted.IsErr()) {
                    failure = admitted.Error();
                } else {
                    auto fetched = Fetch(tasks[index].url, batch_cancellation, tasks[index].attribution);
                    if (fetched.IsOk()) {
                        return true;
                    }
                    failure = fetched.Error();
                }
            }
        } catch (...) {
        }
        std::lock_guard<std::mutex> guard(failure_mutex);
        if (!first_failure) {
            first_failure = failure;
            batch_cancellation.Fail();
        }
        return false;
    });
    if (first_failure) {
        return Result<PreparedSource, UpdateFailure>::Err(*first_failure);
    }

    PreparedSource prepared;
    prepared.package_directory = _candidate_directory;
    for (const auto &task : tasks)
        prepared.descriptor_scope.push_back(_candidate_directory.File(FileNameOf(task.url)));
    return Result<PreparedSource, UpdateFailure>::Ok(prepared);
}

Result<PreparedSource, UpdateFailure> CatalogUpdateSource::Prepare(
        const CancellationToken &cancellation, const UpdateSourcePrepareContext &context) {
    using Answer = Result<PreparedSource, UpdateFailure>;
    if (cancellation.IsCancelled())
        return Answer::Err(UpdateFailure::Cancelled);
    if (!_offered) {
        auto offered = _catalog.Fetch(&cancellation);
        if (offered.IsErr())
            return Answer::Err(offered.Error());
        auto catalog = std::move(offered).TakeValue();
        // Reject untrusted directory identities before creating a cache or downloading a package.
        for (const auto &offer : catalog.packages) {
            if (!EngineFamily::OfEngineId(offer.engine_id))
                return Answer::Err(UpdateFailure::InvalidPackageSet);
        }
        const auto installed = _status.FetchPackages();
        if (installed.IsErr())
            return Answer::Err(installed.Error());
        const auto plans = PlanCentralManagementDownloads(catalog.packages, installed.Value());
        for (const auto &plan : plans) {
            // Bootstrap owns the shipped File Type/Archive payload, regardless of network source.
            if (IsBootstrapEngine(EngineId(plan.offer.engine_id)))
                continue;
            if (!plan.fetch_engine && !plan.fetch_database)
                continue;
            auto unit = std::find_if(_units.begin(), _units.end(), [&](const auto &offers) {
                return offers.front().engine_id == plan.offer.engine_id;
            });
            if (unit == _units.end())
                _units.push_back({ plan.offer });
            else
                unit->push_back(plan.offer);
            _session.RegisterPendingEngine(plan.offer.engine_id, {},
                    static_cast<std::uint8_t>((plan.fetch_engine ? ArtifactBit(PackageArtifact::Engine) : 0) | (plan.fetch_database ? ArtifactBit(PackageArtifact::Database) : 0)));
        }
        OrderDeploymentUnits(_units, [](const auto &offers) { return EngineId(offers.front().engine_id); });
        _offered = std::move(catalog);
        StartDownloads(cancellation, context);
    }
    if (!HasMore())
        return Answer::Err(UpdateFailure::NoPackagesAvailable);

    // Advance even on a failed preparation so other eligible batches can still be attempted.
    auto &batch = _batches[_next_batch++];
    _next = batch.first + batch.count;
    logWrite(LogLevel::info, 0, "FD-5461 preparing install batch " + std::to_string(_next_batch) + " of " + std::to_string(_batches.size()) + ": " + std::to_string(batch.count) + " engine unit(s) from " + Describe(_kind) + "; units=" + Describe(context.units) + " remaining=" + std::to_string(_units.size() - _next), nullptr);
    auto prepared = batch.download.get();
    if (prepared.IsErr() && prepared.Error() == UpdateFailure::InsufficientDiskSpace && !_acquisition->IsCancelled()) {
        /* Refused while other batches held the space. The batches before this one have now been
         * installed and their packages reclaimed, and no other download of this batch is running:
         * download it now, with the space the drive has. A refusal now is the batch's outcome. */
        logWrite(LogLevel::info, 0, "FD-8614 install batch " + std::to_string(_next_batch) + " was held back for space while other batches downloaded; downloading it in its turn (free space claimed by other downloads: " + std::to_string(_space.Claimed()) + " bytes)", nullptr);
        batch.source->MarkFinalAttempt();
        prepared = batch.source->Prepare(*_acquisition, _download_context);
    }
    if (prepared.IsOk()) {
        auto local_packages = std::move(prepared).TakeValue();
        // Sharing a directory must not make the next engine unit visible to this unit's importer.
        // Acquisition selects the scope; all verification, upload, readiness and reclamation remain
        // the same workflow as offline packages.
        for (std::size_t i = batch.first; i < _next; ++i)
            local_packages.engine_scope.push_back(EngineId(_units[i].front().engine_id));
        return Answer::Ok(std::move(local_packages));
    }
    if (prepared.IsErr()) {
        logWrite(LogLevel::warn, 0, "FD-5461 preparation of " + std::to_string(batch.count) + " engine unit(s) failed: " + Describe(prepared.Error()) + "; retaining retry cache " + _download_context.work_directory.Value(), nullptr);
    }
    return prepared;
}

void CatalogUpdateSource::StartDownloads(const CancellationToken &cancellation, const UpdateSourcePrepareContext &context) {
    _acquisition = std::make_unique<AcquisitionCancellation>(cancellation);
    _gate = std::make_unique<TransferGate>(context.downloads);
    _download_context = context;
    _download_context.work_directory = _cache_root;
    for (std::size_t first = 0; first < _units.size();) {
        const auto count = DeploymentBatchSize(_units, first, context,
                [](const auto &offers) { return EngineId(offers.front().engine_id); });
        std::vector<EnginePackageOffer> offers;
        for (auto i = first; i < first + count; ++i)
            offers.insert(offers.end(), _units[i].begin(), _units[i].end());
        Batch batch;
        batch.first = first;
        batch.count = count;
        batch.source = std::make_unique<PackageDownloadSource>(_downloader, _parser, _filesystem, _status, _session,
                _offered->base_url, _offered->tracking_id, std::move(offers), _kind, &_space, _gate.get(), _batches.size());
        _batches.push_back(std::move(batch));
        first += count;
    }
    logWrite(LogLevel::info, 0, "FD-8614 " + std::string(Describe(_kind)) + ": downloading " + std::to_string(_units.size()) + " engine unit(s) for " + std::to_string(_batches.size()) + " install batch(es) together, transfers=" + Describe(context.downloads) + "; installation follows the delivery policy (units=" + Describe(context.units) + ")", nullptr);
    // Every batch is downloading before the first one is waited for.
    for (auto &batch : _batches) {
        auto *source = batch.source.get();
        auto *token = _acquisition.get();
        const auto batch_context = _download_context;
        batch.download = std::async(std::launch::async, [source, token, batch_context] {
            try {
                return source->Prepare(*token, batch_context);
            } catch (...) {
                return Result<PreparedSource, UpdateFailure>::Err(UpdateFailure::StagingFailure);
            }
        });
    }
}

void CatalogUpdateSource::Close() {
    if (_acquisition)
        _acquisition->Close();
    if (_gate)
        _gate->Interrupt();
    _space.Interrupt();
    for (auto &batch : _batches) {
        if (batch.download.valid())
            batch.download.wait();
    }
}

std::vector<EngineId> OfflineUpdateSource::UnattemptedEngines() const {
    return std::vector<EngineId>(_units.begin() + static_cast<std::ptrdiff_t>(_next), _units.end());
}
std::vector<EngineId> CatalogUpdateSource::UnattemptedEngines() const {
    std::vector<EngineId> remaining;
    for (auto index = _next; index < _units.size(); ++index)
        for (const auto &offer : _units[index])
            remaining.emplace_back(offer.engine_id);
    return remaining;
}

} // namespace mdd::update
