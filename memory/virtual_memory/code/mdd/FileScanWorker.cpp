#include <precomp.h>

#include "../../utils/EzCurl.h"
#include "../../utils/FileTypeSniff.h"
#include "../../utils/Md5Sha1Hex.h"
#include "../../utils/OsUtils.h"
#include "../../utils/Sha1Hex.h"
#include "../../utils/json11help.h"
#include "../Retry.h"
#include "FileResultQuery.h"
#include "FileScanWorker.h"
#include "InRunResultCache.h"
#include "SkipByHashLookup.h"
#include "database.h"
#include <chrono>
#include <set>

#include <algorithm>
#include <iostream>
#include <random>
#include <thread>

using namespace json11;
using namespace std;
using namespace Curl;

/*static*/ headers_t FileScanWorker::SetupRequestHeaders(shared_ptr<Task> t) {
    headers_t requestHeaders;

    auto taskDesc = t->GetTaskDescription()->object_items();
    vector<string> checkKeys = { "filename", "user_agent", "rule", "workflow", "archivepwd", "apikey",
        "expect", "accept", "content-type", "host", "user-hostname", "source",
        "user-agent", "connection" };

    for (auto key : checkKeys) {
        if (!(taskDesc[key].string_value().empty()))
            requestHeaders[key] = taskDesc[key].string_value();
    }

    return requestHeaders;
}

bool IsServerLocal(std::string server) {
    const string LOCAL_IP = "127.0.0.1";
    const string LOCAL_NAME = "localhost";

    return ((server.find(LOCAL_IP) != std::string::npos) || (server.find(LOCAL_NAME) != std::string::npos));
}

void FileScanWorker::EvaluateCoo() {
    auto taskDesc = *_task->GetTaskDescription();
    auto taskResults = *_task->GetTaskResults();
    auto fileType = taskResults["file_info"]["file_type"].string_value();
    auto filePath = taskDesc["file_path"].string_value();

    vector<string> CooFileTypes = {
        "application/x-dosexec",
        "application/octet-stream",
        "application/vnd.microsoft.portable-executable",
        "application/zip"
    };

    auto a = s2upper(fileType.c_str());

    for (auto mime : CooFileTypes) {
        if (fileType.find(mime) != string::npos) {
            auto peJson = OsUtils::GetPeInfo(filePath);
            auto certJson = OsUtils::GetCertInfo(filePath);

            auto results = *_task->GetTaskResults();
            auto resultObj = results.object_items();
            resultObj["pe"] = peJson;
            resultObj["cert_info"] = certJson;
            _task->SetTaskResults(make_shared<json11::Json>(json11::Json(resultObj)));
            return;
        }
    }
}

/* FD-7332: COO's allowlist keys off `file_info.file_type`, which only MD Core's filetype engine
   produces -- so on a COO-only scan (no engine selected, which the UI allows) there is no type, the
   allowlist matches nothing, and COO silently reports nothing. Sniff the container here instead:
   COO only needs to know whether the file can carry PE version info or an Authenticode signature,
   and the magic bytes answer that in a few dozen bytes. Returns a MIME string the allowlist already
   accepts, or "" when the file is not a COO candidate. */
/*static*/ std::string FileScanWorker::SniffCooFileType(std::istream &content) {
    /* Reads the stream Worker already opened rather than the path, so this works unchanged for a
       boot-sector task -- there the "path" is //dev/sdX//block/n/m, which no ifstream can open, and
       the content is the block Worker read into memory. Saves a second open per file too. */
    content.clear();
    content.seekg(0, std::ios::end);
    const auto size = content.tellg();
    if (size < 0)
        return "";

    content.clear();
    content.seekg(0, std::ios::beg);
    unsigned char header[4] = {};
    if (!content.read(reinterpret_cast<char *>(header), sizeof(header)))
        return "";

    // ZIP container -- APPX/MSIX and other signed packages osslsigncode can read.
    if (header[0] == 'P' && header[1] == 'K' && header[2] == 0x03 && header[3] == 0x04)
        return "application/zip";

    if (header[0] != 'M' || header[1] != 'Z')
        return "";

    // DOS stub: e_lfanew at 0x3C is the little-endian offset of the PE signature. An MZ file whose
    // e_lfanew does not lead to "PE\0\0" is a 16-bit DOS executable -- no version resource, no
    // Authenticode, nothing for COO to read.
    unsigned char lfanew[4] = {};
    content.seekg(0x3C, std::ios::beg);
    if (!content.read(reinterpret_cast<char *>(lfanew), sizeof(lfanew)))
        return "";
    const uint64_t peOffset = static_cast<uint64_t>(lfanew[0]) | (static_cast<uint64_t>(lfanew[1]) << 8) |
            (static_cast<uint64_t>(lfanew[2]) << 16) | (static_cast<uint64_t>(lfanew[3]) << 24);

    // Bound the seek explicitly -- a corrupt or hostile e_lfanew must not drive a wild offset.
    if (peOffset + 4 > static_cast<uint64_t>(size))
        return "";

    unsigned char signature[4] = {};
    content.seekg(static_cast<std::streamoff>(peOffset), std::ios::beg);
    if (!content.read(reinterpret_cast<char *>(signature), sizeof(signature)))
        return "";
    if (signature[0] == 'P' && signature[1] == 'E' && signature[2] == 0 && signature[3] == 0)
        return "application/vnd.microsoft.portable-executable";

    return "";
}

/* FD-7332: stand in for MD Core on a COO-only scan. With no engine selected Core opens, reads and
   hashes every file only to answer "Not Scanned" -- a full extra read per file for nothing. Build
   the same result shape locally and skip the upload entirely.

   The shape mirrors what Core actually returns in that case so nothing downstream has to change:
   `total_avs: 0` + `scan_all_result_i: 10` is exactly the pair ScanSession::ProcessScannedResult
   looks for when it erases `scan_results`, after which the file counts as clean unless COO attaches
   a verdict. `process_info.result` is "Allowed" because in an AV-less scan Core only blocks files
   that carry a genuine skip reason of their own (an encrypted archive, an exceeded archive limit --
   see the FD-5508/FD-6065 note in the backend's Utils.h); "Not Scanned" on its own is not one.

   md5/sha1 are left uncalculated, matching the backend's own TransformResult stub -- computing them
   would cost two more full reads of every file, which is the cost this whole path exists to avoid. */
void FileScanWorker::SetCooOnlyResult() {
    auto taskDesc = *_task->GetTaskDescription();
    const auto fileType = SniffCooFileType(Stream());

    auto fileLength = RestartFileStream();
    auto sha256 = Stream().fail() ? string() : s2lower(string_cast<string>(hash_util::GetSHA256(Stream())).c_str());

    const auto timestamp = iso_time();

    json11::Json::object file_info{
        { "display_name", taskDesc["filename"].string_value() },
        { "file_size", static_cast<double>(fileLength) },
        { "file_type", fileType },
        { "file_type_description", fileType.empty() ? "Not Determined" : "" },
        { "md5", "Not Calculated" },
        { "sha1", "Not Calculated" },
        { "sha256", sha256 },
        { "upload_timestamp", timestamp }
    };

    json11::Json::object filetype_info{
        { "file_info", json11::Json::object{ { "type", fileType }, { "description", fileType.empty() ? "Not Determined" : "" } } },
        { "is_file_type_mismatch", false }
    };

    json11::Json::object scan_results{
        { "progress_percentage", 100 },
        { "scan_all_result_a", "Not Scanned" },
        { "scan_all_result_i", 10 },
        { "scan_details", json11::Json::object{} },
        { "start_time", timestamp },
        { "total_avs", 0 },
        { "total_time", 0 }
    };

    json11::Json::object process_info{
        { "result", "Allowed" },
        { "verdicts", json11::Json::array{ "Not Scanned" } },
        { "blocked_reason", "" },
        { "processing_time", 0 },
        { "progress_percentage", 100 },
        { "profile", "File process" },
        { "user_agent", "mdproxy" }
    };

    _task->SetTaskResults(make_shared<json11::Json>(json11::Json::object{
            { "file_info", file_info },
            { "filetype_info", filetype_info },
            { "scan_results", scan_results },
            { "process_info", process_info } }));
}

/* What MD Core has on this file right now, mid-scan.
 *
 * One shot, tightly bounded, and no retry -- unlike PollingQuery, which is allowed to wait as long
 * as a scan takes. This runs while the operator is watching a dialog, and a slow or unreachable
 * Core here must cost them a moment, not the whole request. An empty object means "nothing usable
 * came back", which the caller treats as a reason to fall back rather than as an error: the file
 * still gets a result either way.
 *
 * Mirrors what mdd-drive-backend already does for the live in-progress list
 * (ScanSession::GetFileResult), same endpoint and the same bounded shape. */
json11::Json::object FileScanWorker::FetchCurrentCoreResult() {
    using namespace Curl;

    auto taskDesc = *_task->GetTaskDescription();
    const auto dataId = _task->GetDataId();
    const auto server = taskDesc["server"].string_value();
    if (dataId.empty() || server.empty()) {
        return {};
    }

    std::stringstream requestBody;
    std::stringstream responseBody;
    auto requestHeaders = _setupRequestHeaders;
    auto requestUrl = server + (IsMetaDefenderDotCom() ? MD_COM_HASH_FILE_VERSION : "") + "file/" + dataId;

    httpRequest req = { "GET", requestUrl, requestBody, requestHeaders, responseBody };
    req.verifyPeer = !taskDesc["dont_verify_tls"].bool_value();
    req.connectTimeoutSec = 2;
    req.totalTimeoutSec = 5;

    CurlLib::getInstance()->Request(req);

    std::string parseError;
    const auto parsed = json11::Json::parse(responseBody.str(), parseError);
    if (!parseError.empty() || !parsed.is_object()) {
        logWrite(LogLevel::info, 0, "[FetchCurrentCoreResult] no usable result from Core", dataId);
        return {};
    }

    /* `file_info` is the part worth having -- the real size, type and digests Core computed on
     * upload. Its absence means this is not a result: Core answers an unknown data id with
     * { "<dataId>": "Not Found" }, and an error with an error object. */
    if (!parsed["file_info"].is_object()) {
        return {};
    }

    return parsed.object_items();
}

/* The result for a file the operator chose to skip while it was being scanned.
 *
 * Built from what MD Core has already reported for the file, with the verdict and the reason
 * overwritten -- not synthesised from nothing. That keeps everything Core did learn before it was
 * stopped: the real file size and type, the md5/sha1/sha256 it computed on upload, and whichever
 * engines had already answered. A synthesised result would have thrown all of that away and filled
 * the report with placeholders for a file that MDD had, in fact, read.
 *
 * `scan_details` is deliberately kept as Core left it. If an engine had already found something
 * before the operator skipped the file, that finding is real and the report says so in the
 * Detection Engines column -- while the file itself still counts as skipped, because
 * `scan_all_result_i` below is what decides that and no engine reached a whole-file verdict.
 *
 * The overwrites, and why each one:
 *  - `scan_all_result_i: 19` is Core's Cancelled code. Utils::is_skipped() in mdd-drive-backend
 *    treats it as skipped, so the file is counted and listed as such. Core's own value here would
 *    be 255 (In Progress), which nothing downstream knows how to report.
 *  - It deliberately is NOT 10 (Not Scanned). ScanSession::ProcessScannedResult erases
 *    `scan_results` wholesale on `total_avs == 0 && scan_all_result_i == 10` -- the AV-less scan
 *    path SetCooOnlyResult relies on -- and that would file this file under CLEAN, which is the
 *    one verdict it must never get: nothing ever finished looking inside it.
 *  - `scan_all_result_a` carries the operator's own reason. The report's skipped breakdown groups
 *    by exactly that field (DatabaseModel::SkippedSummary), so each reason becomes its own line
 *    without any extra plumbing.
 *  - `process_info.result: "Blocked"`. CountingResult only understands "Allowed" and "Blocked",
 *    and an unexamined file cannot be an Allowed one. This matches how Core itself reports a file
 *    it declined to scan (an encrypted archive, say).
 *  - `progress_percentage: 100` on both objects, because the file IS finished as far as MDD is
 *    concerned -- the UI keys "Processed" off exactly that.
 *  - `processing_time` and `total_time` are floored at 0. Core answers -1 for both while a file is
 *    still in flight, which is exactly the state every file reaching here is in.
 *  - `operator_skipped: true` at the top level separates these from the files the SYSTEM skipped.
 *    The two are reported together in the Skipped section, but the operator can choose
 *    independently whether each kind makes the device Unsafe, so the counters behind that decision
 *    have to tell them apart. A custom top-level key survives to the stored row -- `hash_lookup`
 *    already does the same.
 *
 * The fallback, when Core has nothing to give (it never saw the upload, or it is unreachable), is
 * the same shape with the fields we can fill in ourselves. It must exist: a file MDD walked past
 * has to appear in the report whatever Core says. */
void FileScanWorker::SetOperatorSkippedResult(const std::string &reason) {
    auto taskDesc = *_task->GetTaskDescription();
    const auto timestamp = iso_time();

    // Never empty on the wire: the report prints this verbatim, and a blank cell would tell the
    // reader nothing about why the file has no verdict.
    const std::string label = reason.empty() ? std::string("Skipped by operator") : reason;

    json11::Json::object result = FetchCurrentCoreResult();

    if (result.empty()) {
        const auto fileLength = RestartFileStream();
        result["file_info"] = json11::Json::object{
            { "display_name", taskDesc["filename"].string_value() },
            { "file_size", static_cast<double>(fileLength) },
            { "file_type", "" },
            { "file_type_description", "Not Determined" },
            { "md5", "Not Calculated" },
            { "sha1", "Not Calculated" },
            // Lets the operator select the row in the finished report and add it to the Skip by
            // Hash list. Read here only when no earlier branch needed it (FD-8022).
            { "sha256", EnsureSha256() },
            { "upload_timestamp", timestamp }
        };
    }

    auto scan_results = result["scan_results"].object_items();
    scan_results["scan_all_result_a"] = label;
    scan_results["scan_all_result_i"] = 19; // MddCoreScanResult::Cancelled
    scan_results["progress_percentage"] = 100;
    if (scan_results.count("start_time") == 0) {
        scan_results["start_time"] = timestamp;
    }
    if (scan_results.count("total_avs") == 0) {
        scan_results["total_avs"] = 0;
    }
    if (scan_results.count("scan_details") == 0) {
        scan_results["scan_details"] = json11::Json::object{};
    }
    // see processing_time below -- same sentinel, same reason. Looked up rather than indexed so a
    // result that never had the key does not gain a null one.
    const auto totalTime = scan_results.find("total_time");
    if (totalTime != scan_results.end() && totalTime->second.int_value() < 0) {
        totalTime->second = 0;
    }
    result["scan_results"] = scan_results;

    auto process_info = result["process_info"].object_items();
    process_info["result"] = "Blocked";
    process_info["verdicts"] = json11::Json::array{ "Cancelled" };
    process_info["blocked_reason"] = label;
    process_info["progress_percentage"] = 100;
    process_info["user_agent"] = "mdproxy";
    /* FD-7659.2: -1 is Core's "still running, duration not known yet" sentinel, and a partial result
     * is the only kind this function ever starts from -- so without this the report shows the file
     * as having taken -1 ms. It is not a "fill in if missing" case like start_time above: the key
     * IS there, carrying a value that was never meant to outlive the scan. */
    const auto processingTime = process_info.find("processing_time");
    if (processingTime != process_info.end() && processingTime->second.int_value() < 0) {
        processingTime->second = 0;
    }
    result["process_info"] = process_info;

    result["operator_skipped"] = true;
    result["operator_skip_reason"] = label;

    _task->SetTaskResults(make_shared<json11::Json>(json11::Json(result)));
}

/* FD-5532: stand in for MD Core on a file the operator put on the Skip by Hash list.
 *
 * Same trick as SetCooOnlyResult above, and the same reason: MDD needs a result for every file it
 * walked past, and this one is never sent to Core -- that is the point, since Core's own copy of the
 * list would only have saved the scan and not the upload.
 *
 * The shape has to be INDISTINGUISHABLE from what Core returns for the same row, because everything
 * downstream -- the report sections, the counters, the final verdict -- was written against Core's
 * answer and knows nothing about this path:
 *
 *  - `safe` is Core's whitelist, so `scan_all_result_i: 7` (Whitelisted) and process_info "Allowed".
 *  - `unsafe` is its blacklist, so `scan_all_result_i: 8` (Blacklisted) and "Blocked".
 *  - Both codes are > 2 and not in Utils::is_skipped's exclusion list, so the file lands in the
 *    report's Skipped section exactly as a Core-matched one does.
 *  - Neither is 10 (Not Scanned), so ProcessScannedResult's AV-less erase
 *    (`total_avs == 0 && scan_all_result_i == 10`) cannot fire and file this under CLEAN.
 *
 * `scan_all_result_a` carries the operator's own reason. For the whitelist case MDD would substitute
 * it anyway -- FD-7602 looks it up because Core does NOT return the comment a hash was stored with
 * -- so putting it here just means the two paths agree. For the blacklist case there is no such
 * substitution, which is why the reason has to travel in the snapshot rather than be looked up
 * later.
 *
 * `hash_lookup` is deliberately NOT set. That marker belongs to the diff-scan baseline and feeds its
 * matched-file count; borrowing it would report these files as diff-scan hits. `skip_by_hash` is set
 * instead, so a support package can tell the two apart. */
void FileScanWorker::SetSkipByHashResult(const std::string &action, const std::string &reason) {
    auto taskDesc = *_task->GetTaskDescription();
    const auto fileLength = RestartFileStream();
    const auto timestamp = iso_time();

    const auto started = std::chrono::steady_clock::now();

    const bool unsafe = (action == SkipByHashLookup::kActionUnsafe);
    const int resultCode = unsafe ? 8 : 7; // Blacklisted : Whitelisted
    const std::string fallbackLabel = unsafe ? "Blacklisted" : "Whitelisted";

    /* FD-7659.2: the label says the mechanism and then the operator's words, on EVERY path.
     *
     * It used to be the bare reason, on the grounds that MDD would substitute its own label anyway.
     * That only held for one of the three cases: mdd-drive-backend's ProcessScannedResult labels a
     * result only when it is Whitelisted AND the file's sha256 resolves to a row. So
     *
     *   - a file matched by SHA1 has no sha256 row, so nothing labelled it: the report showed the
     *     bare reason, unlike an otherwise identical sha256 match;
     *   - an `unsafe` match is Blacklisted, never labelled either;
     *   - and with no reason stored, the label fell back to Core's own "Whitelisted"/"Blacklisted",
     *     losing the one thing worth saying -- that a hash on the operator's list is why.
     *
     * Built here instead, where the action and the reason are both in hand, so all three read alike.
     * MDD's substitution still runs on the sha256 whitelist path and OVERWRITES with the same text,
     * so the two agree rather than compound -- the label is never applied twice.
     *
     * The wording is duplicated from Utils::skip_by_hash_label rather than included, for the reason
     * kActionSafe/kActionUnsafe are: mdproxy does not build against mdd-drive-backend. Keep the two
     * in step. */
    static constexpr const char *kLabelPrefix = "Skipped by hash";
    const std::string label =
            reason.empty() ? std::string(kLabelPrefix) : (std::string(kLabelPrefix) + " - " + reason);

    /* FD-7659.2: md5 and sha1, which the report showed as "Not Calculated" next to a normally scanned
     * file that shows both. QA asked for them.
     *
     * One pass for the pair -- see Md5Sha1Hex.h. It is a second read of the file (the scanner
     * otherwise reads each one once), and only files that actually matched the list pay it. Set
     * against the upload this feature is skipping, a local read is the cheaper half of the trade.
     *
     * An unreadable file keeps "Not Calculated" rather than being given the digest of nothing. */
    std::string md5 = "Not Calculated";
    std::string sha1 = _sha1Hash.empty() ? std::string("Not Calculated") : _sha1Hash;

    /* FD-7659.5: and while those bytes are going past, what KIND of file this is.
     *
     * `type_category` and `file_type_description` are Core's, from an analysis of a file we are not
     * sending it, so Category rendered blank and File Type read "Not Determined" beside a normally
     * scanned file showing "Text File" / "ASCII Text". The sniffer is fed from the same blocks as
     * the digests -- see the `tap` on Md5AndSha1Hex -- so it adds no read and no pass.
     *
     * It answers only when it is sure, and says nothing otherwise: see FileTypeSniff.h on why a
     * guess here would be worse than the blank it replaces. */
    file_type::Sniffer sniffer;
    {
        RestartFileStream();
        std::string computedMd5;
        std::string computedSha1;
        const bool read = hash_util::Md5AndSha1Hex(Stream(), computedMd5, computedSha1,
                [&sniffer](const char *block, size_t length) { sniffer.Feed(block, length); });
        if (read) {
            md5 = computedMd5;
            sha1 = computedSha1;
            if (_sha1Hash.empty()) {
                // FindSkipByHashMatch may have wanted this already; do not make it read again.
                _sha1Hash = computedSha1;
            }
        } else {
            logWrite(LogLevel::error, 0,
                    "SetSkipByHashResult: could not read the file for md5/sha1, reporting them as "
                    "Not Calculated",
                    taskDesc["filename"].string_value());
        }
    }
    /* A partial read is not evidence: the sniffer only ever saw the start of the file, so "every
     * byte is printable" would be a claim about bytes nobody read. Taken only on a clean read. */
    const auto typeGuess = (md5 == "Not Calculated") ? file_type::Guess{} : sniffer.Result();

    json11::Json::object file_info{
        { "display_name", taskDesc["filename"].string_value() },
        { "file_size", static_cast<double>(fileLength) },
        /* `file_type` is Core's short type id and stays empty -- nothing local can produce it, and
           nothing in mdd-drive-ui or the reports reads it for this result. `file_type_description`
           is Core's WORDING, so it is only filled where that wording is known; the sniffer returns
           it empty for everything but text, and then the report keeps Core's own "not determined"
           phrasing rather than one of ours. */
        { "file_type", "" },
        { "file_type_description",
                typeGuess.description.empty() ? std::string("Not Determined") : typeGuess.description },
        { "md5", md5 },
        { "sha1", sha1 },
        { "sha256", _sha256Hash },
        { "upload_timestamp", timestamp },
        /* FD-7659.2: "Last Scanned" in the report's File Overview reads this key, and it was missing
           entirely, so the field rendered blank. It is the same instant as upload_timestamp -- this
           result was produced now -- but the UI reads the two in different places, so both are
           given. */
        { "receive_data_timestamp", timestamp }
    };

    /* Core's CODE, not a display name: mdd-drive-backend turns it into one
       (FileInfoWithClarifiedTypeCategory, ScanApi_impl.h), and that runs on this result too, so the
       wording stays in that one table. Absent rather than empty when unsure -- the UI renders the
       Category line from an empty array and an absent key the same way, and an absent key does not
       look like a classification that came back blank. */
    if (!typeGuess.category.empty()) {
        file_info["type_category"] = json11::Json::array{ typeGuess.category };
    }

    json11::Json::object scan_results{
        { "progress_percentage", 100 },
        { "scan_all_result_a", label },
        { "scan_all_result_i", resultCode },
        { "scan_details", json11::Json::object{} },
        { "start_time", timestamp },
        { "total_avs", 0 },
        { "total_time", 0 }
    };

    json11::Json::object process_info{
        { "result", unsafe ? "Blocked" : "Allowed" },
        { "verdicts", json11::Json::array{ fallbackLabel } },
        { "blocked_reason", unsafe ? label : std::string() },
        { "processing_time", 0 },
        { "progress_percentage", 100 },
        { "profile", "File process" },
        { "user_agent", "mdproxy" }
    };

    /* FD-7659.2: "Duration" reads processing_time from the TOP level of the result, not the copy
     * inside process_info, so it showed 0 ms. Report what this actually took -- the hash pass above
     * is the bulk of it -- rather than a zero that reads as "nothing happened". */
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started)
                                 .count();

    _task->SetTaskResults(make_shared<json11::Json>(json11::Json::object{
            { "file_info", file_info },
            { "scan_results", scan_results },
            { "process_info", process_info },
            { "processing_time", static_cast<double>(elapsed) },
            { "skip_by_hash", true } }));
}

/* FD-5537: the Skip by Hash match for this file, by sha256 and then by sha1.
 *
 * sha256 first, and usually last: it is already computed (LookupFileHash runs first whenever the
 * list is non-empty), so trying it costs one hash-map probe.
 *
 * sha1 is different, and this is the whole reason it is behind a second call. Computing it means
 * ANOTHER full pass over the file, and the scanner otherwise reads each file exactly once. So it is
 * only computed when the list actually holds a sha1 row -- NeedsSha1() -- which on a list that has
 * none, i.e. every list until somebody adds one, is a single atomic load and no read at all. When
 * somebody has added one, every file on the drive costs one extra read for as long as it is there.
 * That is the trade whoever added the row made; the point of the gate is that nobody else pays it.
 *
 * Computed once per file and cached in `_sha1Hash`, because Start() can reach this only once but a
 * future caller should not be able to make it read twice by accident.
 *
 * The stream is restarted first: the caller has been reading it (LookupFileHash hashed to the end),
 * and Sha1Hex deliberately hashes from wherever the stream is rather than seeking on its own -- a
 * boot-sector "stream" is a memory buffer whose position the worker owns. */
const SkipByHashLookup::Match *FileScanWorker::FindSkipByHashMatch() {
    auto &lookup = SkipByHashLookup::Instance();

    if (const auto *match = lookup.Find(_sha256Hash)) {
        return match;
    }

    if (!lookup.NeedsSha1()) {
        return nullptr;
    }

    if (_sha1Hash.empty()) {
        RestartFileStream();
        _sha1Hash = hash_util::Sha1Hex(Stream());
    }

    return lookup.Find(_sha1Hash);
}

void FileScanWorker::Start() {
    auto taskDesc = *_task->GetTaskDescription();
    auto filePath = taskDesc["file_path"].string_value();
    auto hashCheck = !taskDesc["disable_hash_check"].bool_value();
    auto rescan = taskDesc["force_rescan"].bool_value();
    bool offlineMode = taskDesc["offline_mode"].bool_value();
    auto server = taskDesc["server"].string_value();
    bool trustOnlyManifest = taskDesc["manifest_settings"]["trust_only_manifest"].bool_value();
    bool manifestExpired = taskDesc["manifest_expired"].bool_value();
    bool coo_audit = taskDesc["coo_audit"].bool_value();
    bool coo_only = taskDesc["coo_only"].bool_value();
    bool webhooksEnable = taskDesc["webhooks"].bool_value();

    bool hashHit = false;
    string dataId;

    _setupRequestHeaders = SetupRequestHeaders(_task);

    if (!OpenFilePath(filePath)) {
        //Couldn't open file, add error
        _task->SetTaskResults(make_shared<json11::Json>(CurlRetry::CreateErrorJson(-1, -1, "Could not open file")));
        return;
    }

    if (taskDesc["cert"].bool_value() && (taskDesc["cert_files"].object_items().size() > 0 || taskDesc["manifest_settings"]["enabled"].bool_value())) {
        auto fileInfo = CheckMediaManifestHash();
        if (!fileInfo.empty()) {
            // file found in manifest with "Allowed" result
            fileInfo["cert"] = true;
            _task->SetTaskResults(make_shared<json11::Json>(fileInfo));
            _task->ChangeTaskStatus(TASK_STATUS::COMPLETED);
            return;
        } else if (offlineMode) {
            if (manifestExpired)
                _task->SetTaskResults(make_shared<json11::Json>(CurlRetry::CreateErrorJson(-1, -1, "Media Manifest expired! Only files in Media Manifest are allowed.")));
            else
                _task->SetTaskResults(make_shared<json11::Json>(CurlRetry::CreateErrorJson(-1, -1, "File not found in Media Manifest")));
            return;
        } else if (trustOnlyManifest) {
            if (manifestExpired)
                _task->SetTaskResults(make_shared<json11::Json>(CurlRetry::CreateErrorJson(-1, -1, "Media Manifest expired! Only files in Media Manifest are allowed.")));
            else
                _task->SetTaskResults(make_shared<json11::Json>(CurlRetry::CreateErrorJson(-1, -1, "File not found in Media Manifest. Only files in Media Manifest are allowed.")));

            return;
        }
    }

    /* FD-8022: hashing reads the whole file before Core sees it, so only do it when one of the two
     * branches below can use the result. */
    const bool hashBeforeSubmit = taskDesc["diff_scan_enable"].bool_value() || SkipByHashLookup::Instance().Size() > 0;
    /* FD-8503: the in-run cache needs the same read. It comes AFTER the two branches above in the
     * chain, so a file in the baseline or on the operator's list keeps the answer it always had. */
    const bool inRunCache = InRunResultCache::Instance().Enabled();
    bool scannedByCore = false;

    json11::Json::object lookupResult;
    if (hashBeforeSubmit && LookupFileHash(lookupResult)) { /* lookup hash from baseline report */
        lookupResult["hash_lookup"] = true;
        _task->SetTaskResults(make_shared<json11::Json>(json11::Json(lookupResult)));
        DatabaseManager::Instance().IncrementFileMatchedCount();
    } else if (const auto *skipByHash = hashBeforeSubmit ? FindSkipByHashMatch() : nullptr) {
        /* FD-5532: the operator listed this content, so it never goes to Core. Core holds the same
         * list and would have skipped the scan, but only after MDD had uploaded the whole file --
         * and for the files this list mostly holds, the upload IS the cost.
         *
         * Placed AFTER the diff-scan branch on purpose. Both avoid the upload, so there is nothing
         * to gain by going first, and reordering the chain would change which result a file present
         * in BOTH the baseline and this list gets -- i.e. it would change diff scan's behaviour.
         * The baseline's own cached result for such a file is the skip result from the scan that
         * cached it, so the two agree anyway.
         *
         * `_sha256Hash` is lowercase hex here because LookupFileHash above computes it that way,
         * which is what the snapshot is keyed on. LookupFileHash has always run before this branch
         * (a non-empty list sets hashBeforeSubmit), so this branch adds no read of its own. */
        logWrite(LogLevel::info, 0, "[FileScanWorker::Start] skipping file on the skip-by-hash list", filePath);
        /* FD-7632: the verdict comes from the SCAN's policy, not from the row. MDD sends
         * `skip_by_hash_unsafe` per job, read from the Scan Results tick box that says whether
         * operator-skipped files count toward an Unsafe Device -- so unticking it reports the same
         * list as allowed on the next scan. The row's own `action` is a record of the policy in
         * force when it was added and is deliberately not consulted here; one live rule beats a
         * per-row value that can disagree with the setting the operator is looking at. */
        SetSkipByHashResult(taskDesc["skip_by_hash_unsafe"].bool_value()
                        ? SkipByHashLookup::kActionUnsafe
                        : SkipByHashLookup::kActionSafe,
                skipByHash->reason);
    } else if (const auto cached = (inRunCache && !coo_only) ? InRunResultCache::Instance().Find(EnsureSha256()) : nullptr) {
        /* FD-8503: this content was scanned earlier in this job -- same bytes, same engines, same
         * definitions, same verdict. No upload, no engine run, no webhooks. Not consulted on a
         * COO-only scan: nothing goes to Core there anyway, and SetCooOnlyResult sniffs the stream
         * from its start, which the hash read would have consumed. */
        SetInRunCachedResult(*cached);
    } else if (coo_only) {
        /* FD-7332: nothing selected can produce a verdict, so there is nothing for Core to do --
           answer locally and skip the upload. Applies to boot-sector and firmware tasks too: with no
           engine selected Core has nothing to scan them with either, and SniffCooFileType reads the
           stream Worker already opened, so a block path needs no special case. */
        SetCooOnlyResult();
    } else {
        if (hashCheck)
            hashHit = CheckFileHash(hashCheck);

        if (!hashHit || rescan) {
            WebHooksServer::ResultType webhookResult;

            if (webhooksEnable)
                webhookResult = WebHooksServer::GetFuture();
            _callbackHash = webhookResult.first;

            /* Publish what a skip needs before the task can be picked as a target for one. The
             * task only becomes visible to JobController::SkipInfectionScanFile once it has a data
             * id (that is what QueryInfectionScanStatusById reports it under), and the data id is
             * not set until below -- so as long as this goes first, a handler that finds the task
             * is guaranteed to find the callback id filled in too. */
            _task->SetCallbackHash(_callbackHash);

            if (IsServerLocal(server)) {
                const auto submitted = SendFileLocal();
                if (submitted.status == LocalSubmissionStatus::Rejected ||
                        submitted.status == LocalSubmissionStatus::CoreUnavailable) {
                    WebHooksServer::FulfilPromise(_callbackHash, *_task->GetTaskResults());
                    return; // The recorded failure is terminal; streaming cannot change policy.
                }
                dataId = submitted.data_id;
            }

            if (dataId.empty())
                dataId = SendFile();

            if (dataId.empty()) {
                WebHooksServer::FulfilPromise(_callbackHash, *_task->GetTaskResults());
                return; // error result already set in SendFile()
            }

            // FD-7339: post action callbacks for the files extracted from this one carry only
            // this data id, so remember which path it stands for -- and its digest, which is
            // what a later diff scan will look the cached findings up by.
            WebHooksServer::RegisterDataId(dataId, filePath, _sha256Hash);

            json11::Json fileResult;
            if (!webhookResult.first.empty()) {
                _task->SetDataId(dataId);
                //logWrite(LogLevel::error, 0, "FileScanWorker::Start dataId waiting", dataId);
                fileResult = webhookResult.second.get();
            } else {
                logWrite(LogLevel::error, 0, "_callbackHash empty", {});
                auto taskDesc = *_task->GetTaskDescription();
                auto task = _task;
                PollingQuery pollingQuery(dataId, taskDesc.object_items(), SetupRequestHeaders(_task),
                        [task]() { return task->IsSkippedByOperator(); });
                fileResult = pollingQuery.Query();
            }

            /* The operator skipped this file while we were waiting for it. Whichever of the two
             * waits above we were in, we are out of it now because SkipInfectionScanFile released
             * us -- so whatever `fileResult` holds is not this file's verdict and is discarded.
             * The result is built here rather than pushed in by the skip handler so its shape
             * lives in one place; see SetOperatorSkippedResult. */
            if (_task->IsSkippedByOperator()) {
                logWrite(LogLevel::info, 0, "[FileScanWorker::Start] file skipped by operator", filePath);
                SetOperatorSkippedResult(_task->GetSkipReason());
                return;
            }

            auto dataIdKey = fileResult[dataId].string_value();

            if (dataIdKey == "Not Found") {
                logWrite(LogLevel::error, 0, "dataId Not Found", {});
                _task->SetTaskResults(make_shared<json11::Json>(CurlRetry::CreateErrorJson(0, 0, "DataID not found")));
                return;
            }

            _task->SetTaskResults(make_shared<json11::Json>(json11::Json(fileResult)));
        }
        scannedByCore = true;
    }

    //Filter engines by exclude list
    //"exclude_engines": ["Ahnlab"]
    if (taskDesc["exclude_engines"].array_items().size() > 0)
        FilterByExcludeEngines();

    //COO Audit
    if (coo_audit) {
        //EvaluateCoo();
    }

    /* FD-8503: stored after the exclude-engine filter so a later copy gets exactly the row this one
     * gets. Store applies IsCacheable, so an error or an unfinished result is never reused. */
    if (inRunCache && scannedByCore)
        InRunResultCache::Instance().Store(EnsureSha256(), *_task->GetTaskResults());
}

/* FD-8503: the cached verdict rewritten for this copy -- see InRunResultCache::ForCopy. Not logged
 * per file: a third of a Windows disk takes this path, and ~FileScanJob reports the totals. */
void FileScanWorker::SetInRunCachedResult(const json11::Json &cached) {
    const auto taskDesc = *_task->GetTaskDescription();
    _task->SetTaskResults(make_shared<json11::Json>(InRunResultCache::ForCopy(cached, taskDesc["filename"].string_value())));
}

Json::object FileScanWorker::CheckMediaManifestHash() {
    auto taskDesc = *_task->GetTaskDescription();
    auto filePath = taskDesc["file_path"].string_value();
    auto certFiles = taskDesc["cert_files"].object_items();
    bool offlineMode = taskDesc["offline_mode"].bool_value();
    Json::object ret;

    RestartFileStream();
    if (Stream().fail()) {
        _task->SetTaskResults(make_shared<json11::Json>(CurlRetry::CreateErrorJson(-1, -1, "Could not open file")));
        return ret;
    }

    auto sha256Hash = s2lower(string_cast<string>(hash_util::GetSHA256(Stream())).c_str());

    if (certFiles.count(sha256Hash) > 0) {
        auto fileData = certFiles.at(sha256Hash).object_items();
        if (fileData["process_info"]["result"].string_value() == "Allowed")
            return fileData;
    }

    return ret;
}

bool FileScanWorker::CheckFileHash(bool checkWithCore) {
    using namespace Curl;

    stringstream requestBody;
    stringstream responseBody;

    auto taskDesc = *_task->GetTaskDescription();
    auto hashCheck = !taskDesc["disable_hash_check"].bool_value();
    auto rescan = taskDesc["force_rescan"].bool_value();
    auto server = IsMetaDefenderDotCom() ? MD_COM_HASHLOOKUP_URL : taskDesc["server"].string_value();
    //auto completePercentage = taskDesc["complete_percentage"].number_value();
    auto useSanitization = taskDesc["use_sanitization"].bool_value();
    auto dontVerifyTls = taskDesc["dont_verify_tls"].bool_value();
    auto maxHashSize = taskDesc["max_hash_size"].int_value(); //Over this amount we skip the hash

    if (_sha256Hash.empty())
        _fileLength = RestartFileStream();

    if (Stream().fail()) {
        _task->SetTaskResults(make_shared<json11::Json>(CurlRetry::CreateErrorJson(-1, -1, "Could not open file")));
        return false;
    }

    //Skip any files greater then our hash limit, 0 is considered no limit
    if (maxHashSize != 0 && _fileLength > maxHashSize)
        return false;

    // if force_scan is enabled, then don't check for existing file hash
    if (rescan)
        return false;

    _sha256Hash = string_cast<string>(hash_util::GetSHA256(Stream()));
    _task->ChangeTaskStatus(TASK_STATUS::HASHED);

    if (!checkWithCore)
        return false;

    auto requestUrl = server + (IsMetaDefenderDotCom() ? MD_COM_HASH_FILE_VERSION : "") + "hash/" + _sha256Hash;

    httpRequest req = { "GET", requestUrl, requestBody, _setupRequestHeaders, responseBody };
    req.verifyPeer = !taskDesc["dont_verify_tls"].bool_value();

    string response;
    uint32_t iteration = 0;
    while (true) {
        responseBody.str("");
        if (!CurlRetry::ShouldRetryCurl(CurlRetry::CallOrigin::hash, req, iteration))
            break;

        CurlLib::getInstance()->Request(req);
        response = responseBody.str();
        LogCurlMessage(req, response);
    }

    auto err = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::hash, req, response);
    if (err != nullptr) {
        _task->SetTaskResults(err);
        return false;
    }

    auto parsedResponse = CurlRetry::ShouldReportParseError(CurlRetry::CallOrigin::hash, response);
    if (parsedResponse.first) {
        _task->SetTaskResults(parsedResponse.second);
        return false;
    }

    auto parsedObjectItems = parsedResponse.second->object_items();
    //parsedObjectItems["complete_percentage"] = completePercentage;

    // Hash Found? Response will be 200 with a json key of the hash and "Not Found"
    auto hashJsonKey = parsedObjectItems[_sha256Hash].string_value();

    if (!hashJsonKey.empty() || hashJsonKey == "Not Found") {
        //Normal response, hash not found, return hash miss
        return false;
    }

    std::set<int> resendFileICodes = { 3, 10 }; //3 - Failed, 10 - Not Scanned
    auto scan_all_result_i = parsedObjectItems["scan_results"]["scan_all_result_i"].int_value();
    if (resendFileICodes.count(scan_all_result_i) > 0) {
        //Server has a bad result cached, so resend file by returning hash miss
        return false;
    }

    //Good result
    _task->SetTaskResults(make_shared<json11::Json>(json11::Json(parsedObjectItems)));
    _task->ChangeTaskStatus(TASK_STATUS::COMPLETED);

    //Check sanitize
    if (useSanitization)
        return false;

    return true;
}

bool FileScanWorker::LookupFileHash(json11::Json::object &lookupResult) {
    if (Stream().fail()) {
        logWrite(LogLevel::error, 0, "LookupFileHash: Could not open file", {});
        return false;
    }

    lookupResult = DatabaseManager::Instance().GetScanResult(EnsureSha256()).object_items();
    return !lookupResult.empty();
}

/* FD-8022: lowercase sha256, read from the file on first use only -- most scans never ask for it. */
const std::string &FileScanWorker::EnsureSha256() {
    if (_sha256Hash.empty() && !Stream().fail()) {
        _sha256Hash = string_cast<string>(hash_util::GetSHA256(Stream()));
        std::transform(_sha256Hash.begin(), _sha256Hash.end(), _sha256Hash.begin(),
                [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    }
    return _sha256Hash;
}
//needs completed
void FileScanWorker::FilterByExcludeEngines() {
    auto taskResults = _task->GetTaskResults();
    auto taskResultsObject = taskResults->object_items();

    if (taskResultsObject.find("infect_error") != taskResultsObject.end())
        return;

    json11::Json taskResultsBefore = *taskResults;
    auto taskDesc = *_task->GetTaskDescription();
    auto excludedEnginges = taskDesc["exclude_engines"].array_items();
    auto scan_results = taskResultsObject["scan_results"].object_items();
    auto scan_details = scan_results["scan_details"].object_items();
    int origScanResulti = scan_results["scan_all_result_i"].int_value();
    bool goodEngineisInfected = false;

    set<string> enginesToExclude;
    for (auto engine : excludedEnginges)
        enginesToExclude.insert(engine.string_value());

    json11::Json::object cleanedEngineResults;
    for (auto engineResult : scan_details) {
        auto eng = engineResult.first;
        json11::Json result = engineResult.second;

        if (enginesToExclude.find(eng) == enginesToExclude.end()) {
            if (result["scan_result_i"].int_value() == 1)
                goodEngineisInfected = true;

            cleanedEngineResults[eng] = result;
        }
    }

    if (origScanResulti == 1 && !goodEngineisInfected) {
        scan_results["scan_all_result_i"] = 0;
        scan_results["scan_all_result_a"] = "No Threat Detected";
    }

    scan_results["scan_details"] = cleanedEngineResults;
    scan_results["total_avs"] = (int)cleanedEngineResults.size();

    taskResultsObject["scan_results"] = scan_results;

    auto modifiedResponse = make_shared<json11::Json>(json11::Json(taskResultsObject));

    //Good result
    _task->SetTaskResults(modifiedResponse);
    _task->ChangeTaskStatus(TASK_STATUS::COMPLETED);
}

string FileScanWorker::SendFile() {
    using namespace Curl;
    stringstream responseBody;

    auto taskDesc = *_task->GetTaskDescription();
    auto server = IsMetaDefenderDotCom() ? MD_COM_FILE_URL : taskDesc["server"].string_value();
    auto requestUrl = server + (IsMetaDefenderDotCom() ? MD_COM_HASH_FILE_VERSION : "") + "file";

    uint32_t iteration = 0;
    auto requestHeaders = _setupRequestHeaders;
    bool webhooksEnable = taskDesc["webhooks"].bool_value();
    int webhooksPort = taskDesc["webhooks_port"].int_value();
    string webhooksServer = taskDesc["webhooks_server"].string_value();

    auto url = simple_format("%:%/result/%", webhooksServer, webhooksPort, _callbackHash);
    if (webhooksEnable) {
        requestHeaders["callbackurl"] = simple_format("%:%/result/%", webhooksServer, webhooksPort, _callbackHash);
    }

    httpRequest req = { "POST", requestUrl, Stream(), requestHeaders, responseBody };
    req.verifyPeer = !taskDesc["dont_verify_tls"].bool_value();

    string response;
    std::string parse_error;
    while (true) {
        requestHeaders["content-length"] = string_cast<string>(RestartFileStream());
        if (Stream().fail()) {
            _task->SetTaskResults(make_shared<json11::Json>(CurlRetry::CreateErrorJson(-1, -1, "Could not open file")));
            return "";
        }

        if (!CurlRetry::ShouldRetryCurl(CurlRetry::CallOrigin::sendFile, req, iteration))
            break;

        responseBody.str("");
        CurlLib::getInstance()->Request(req);
        response = responseBody.str();
        LogCurlMessage(req, response);

        if (ScanFileSizeRejected(req.respCode, json11::Json::parse(response, parse_error)))
            break;
    }

    _task->ChangeTaskStatus(TASK_STATUS::UPLOADED);

    auto err = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::sendFile, req, response);
    if (err != nullptr) {
        logWrite(LogLevel::error, 0, "[FileScanWorker::SendFile] error detected1", *err);
        Json::object errObj = err->object_items();
        Json::object fileInfo = (*err)["file_info"].object_items();
        fileInfo["sha256"] = ScanFileSizeRejected(req.respCode, json11::Json::parse(response, parse_error)) ? _sha256Hash : EnsureSha256();
        errObj["file_info"] = fileInfo;
        *err = Json(errObj);

        logWrite(LogLevel::error, 0, "[FileScanWorker::SendFile] error detected2", *err);
        _task->SetTaskResults(err);
        return "";
    }

    auto parsedResponse = CurlRetry::ShouldReportParseError(CurlRetry::CallOrigin::sendFile, response);
    if (parsedResponse.first) {
        _task->SetTaskResults(parsedResponse.second);
        return "";
    }

    auto parsedObjectItems = parsedResponse.second->object_items();
    auto dataId = parsedObjectItems["data_id"].string_value();
    _task->SetTaskResults(parsedResponse.second);

    return dataId;
}

LocalSubmission FileScanWorker::SendFileLocal() {
    using namespace Curl;
    stringstream responseBody;

    auto taskDesc = *_task->GetTaskDescription();
    auto requestUrl = taskDesc["server"].string_value() + "file";
    auto requestHeaders = _setupRequestHeaders;
    requestHeaders["filepath"] = taskDesc["file_path"].string_value();

    bool webhooksEnable = taskDesc["webhooks"].bool_value();
    int webhooksPort = taskDesc["webhooks_port"].int_value();
    string webhooksServer = taskDesc["webhooks_server"].string_value();

    if (webhooksEnable) {
        requestHeaders["callbackurl"] = simple_format("%:%/result/%", webhooksServer, webhooksPort, _callbackHash);
    }

    std::istream emptyStream(nullptr);

    httpRequest req = { "POST", requestUrl, emptyStream, requestHeaders, responseBody };
    req.verifyPeer = !taskDesc["dont_verify_tls"].bool_value();

    string response;
    std::string parse_error;
    uint32_t iteration = 0;
    while (true) {
        responseBody.str("");
        if (!CurlRetry::ShouldRetryCurl(CurlRetry::CallOrigin::sendFileLocal, req, iteration))
            break;

        CurlLib::getInstance()->Request(req);
        response = responseBody.str();
        LogCurlMessage(req, response);
        //json11::Json::object tmp_log{{"filepath", taskDesc["file_path"].string_value()}, {"response", response}, {"ur", requestUrl}, {"error", req.error}, {"http_code", static_cast<int>(req.respCode)}, {"curl_code", static_cast<int>(req.errorCode)}};
        //logWrite(LogLevel::error, 0, "[SendFileLocal]", tmp_log);

        const auto submission = ClassifyLocalSubmission(req.respCode, req.errorCode, json11::Json::parse(response, parse_error));
        if (submission.status == LocalSubmissionStatus::Rejected) {
            auto error = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::sendFileLocal, req, response);
            _task->SetTaskResults(make_shared<json11::Json>(SubmissionFailureWithoutContentRead(*error, _sha256Hash)));
            _task->ChangeTaskStatus(TASK_STATUS::COMPLETED);
            return { LocalSubmissionStatus::Rejected, {} };
        }

        if (submission.status == LocalSubmissionStatus::CoreUnavailable) {
            auto err = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::sendFileLocal, req, response);
            _task->SetTaskResults(err);
            {
                auto &promises = WebHooksServer::_resultsPromises.lock();
                // Iterate through the map and resolve promises
                for (auto it = promises.begin(); it != promises.end();) {
                    logWrite(LogLevel::error, 0, "[SendFileLocal] clear promise", {});
                    it->second.set_value(*err); // Set the promise value
                    it = promises.erase(it); // Erase the current element safely and move to the next
                }
                WebHooksServer::_resultsPromises.unlock();
            }
            return { LocalSubmissionStatus::CoreUnavailable, {} };
        }
    }

    _task->ChangeTaskStatus(TASK_STATUS::UPLOADED);

    auto err = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::sendFileLocal, req, response);
    if (err != nullptr) {
        _task->SetTaskResults(err);
        return { LocalSubmissionStatus::StreamRequired, {} };
    }

    auto parsedResponse = CurlRetry::ShouldReportParseError(CurlRetry::CallOrigin::sendFileLocal, response);
    if (parsedResponse.first) {
        _task->SetTaskResults(parsedResponse.second);
        return { LocalSubmissionStatus::StreamRequired, {} };
    }

    auto parsedObjectItems = parsedResponse.second->object_items();

    auto dataId = parsedObjectItems["data_id"].string_value();
    _task->SetTaskResults(parsedResponse.second);

    return ClassifyLocalSubmission(req.respCode, req.errorCode, *parsedResponse.second);
}

atomic_struct<WebHooksServer::HashPromises, std::mutex> WebHooksServer::_resultsPromises;
atomic_struct<WebHooksServer::PendingChildren, std::mutex> WebHooksServer::_pendingChildren;
atomic_struct<WebHooksServer::DataIdPaths, std::mutex> WebHooksServer::_dataIdPaths;

// FD-7864: queue accounting and the clean-child rate limit. Starts with a full burst so a
// small archive behaves exactly as it did before.
std::atomic<size_t> WebHooksServer::_pendingBytes{ 0 };
std::mutex WebHooksServer::_rateMutex;
double WebHooksServer::_cleanTokens = WebHooksServer::CLEAN_CHILD_BURST;
std::chrono::steady_clock::time_point WebHooksServer::_lastRefill = std::chrono::steady_clock::now();
std::atomic<long long> WebHooksServer::_childrenSeen{ 0 };
std::atomic<long long> WebHooksServer::_childrenDropped{ 0 };
