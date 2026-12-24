#pragma once

#include <openssl/err.h> // ERR_clear_error
#include <openssl/hmac.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h> // X509v3 extension decls; not transitively included by OpenSSL 3.x x509_vfy.h
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <uuid/uuid.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <experimental/array>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../xplat/3rdparty/Simple-WebSocket-Server/server_ws.hpp"
#include "../xplat/3rdparty/json11/json11.hpp"
#include "../xplat/3rdparty/yaml-cpp/include/yaml-cpp/yaml.h"
#include "../xplat/utils/EzCurl.h"
#include "../xplat/utils/HashUtils.h"
#include "../xplat/utils/Logging.h"
#include "../xplat/utils/OsUtils.h"
#include "../xplat/utils/StringUtils.h"
#include "../xplat/utils/runtimexor.h"
#include "../xplat/utils/yaml_json11.h"

#include "DeviceLayout.h"
#include "HCurl/HCurl.h"
#include "HostNaming.h"
#include "MdCoreFuncs.h"
#include "ReportFiles.h"
#include "utils/DeploymentIdentity.h"

#define logTraceOrError(msg, num, json) (LogImpl(__FILE__, __LINE__, LogData<None>() << msg, num == 0 ? LogLevel::trace : LogLevel::error, num, json))
#define logInfoOrError(msg, num, json) (LogImpl(__FILE__, __LINE__, LogData<None>() << msg, num == 0 ? LogLevel::info : LogLevel::error, num, json))
#define alwaysLogAsTrace(msg, num, json) (LogImpl(__FILE__, __LINE__, LogData<None>() << msg, LogLevel::trace, num, json))
#define alwaysLogAsInfo(msg, num, json) (LogImpl(__FILE__, __LINE__, LogData<None>() << msg, LogLevel::info, num, json))
#define alwaysLogAsWarning(msg, num, json) (LogImpl(__FILE__, __LINE__, LogData<None>() << msg, LogLevel::warn, num, json))
#define alwaysLogAsError(msg, num, json) (LogImpl(__FILE__, __LINE__, LogData<None>() << msg, LogLevel::error, num, json))

static constexpr auto base64_chars =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
        "abcdefghijklmnopqrstuvwxyz"
        "0123456789+/";

enum MddCoreScanResult {
    No_Threat_Detected = 0,
    Infected = 1,
    Suspicious = 2,
    Failed = 3,
    Whitelisted = 7,
    Blacklisted = 8,
    Exceeded_Archive_Depth = 9,
    Not_Scanned = 10,
    Encrypted_Archive = 12,
    Exceeded_Archive_Size = 13,
    Exceeded_Archive_File_Number = 14,
    Password_Protected_Document = 15,
    Exceeded_Archive_Timeout = 16,
    Mismatch = 17,
    Potentially_Vulnerable_File = 18,
    Cancelled = 19,
    Sensitive_Data_Found = 20,
    Yara_Rule_Matched = 21,
    Potentially_Unwanted = 22,
    Unsupported_File_Type = 23,
    Extraction_Failed = 24,
    Scan_Failed = 25,
    Suspicious_Verdict_by_Sandbox = 26,
    Likely_Malicious_Verdict_by_Sandbox = 27,
    Malicious_Verdict_by_Sandbox = 28,
    Blocked_Verdict_by_Sandbox = 29,
    Blocked_Verdict_by_Deep_CDR = 30,
    Global_Timeout_Exceeded = 31,
    Vulnerable_Verdict_by_SBOM = 32,
    Non_Vulnerable_Verdict_by_SBOM = 33,
    Blocked_Verdict_by_SBOM = 34,
    Blocked_by_Post_Action = 36,
    Known_Bad = 38,
    Known_Good = 39,
    Unknown = 40,
    Allowed_Verdict_by_COO = 41,
    Blocked_Verdict_by_COO = 42,
    Unknown_Verdict_by_COO = 43,
    License_Risk_Verdict_by_SBOM = 45,
    Blocked_Verdict_by_File_Type = 46,
    Multipart_Upload_Timed_Out = 47,
    Sanitized = 48,
    InSights_Indicator_Matches = 49,
    No_Indicator_Matches_in_InSights = 50,
    Exceeded_Limited_Sandbox_File_Size = 51,
    Blocked_Verdict_by_Archive_Extraction = 52,
    Blocked_Verdict_by_Archive_Compression = 53,
    Sandbox_Execution_Limit_Reached = 54,
    In_Progress = 255,
    Skip_Processing_Fast_Symlink = 1014,
};
namespace Utils {

enum DiskSpace { total,
    usage };

enum class SizeUnit {
    Kilobytes,
    Megabytes,
    Gigabytes,
    Terabytes,
    Petabytes,
    Exabytes,
    Zettabytes,
    Yottabytes
};

const std::map<SizeUnit, std::string> blockSizeMap = {
    { SizeUnit::Kilobytes, "1K" },
    { SizeUnit::Megabytes, "1M" },
    { SizeUnit::Gigabytes, "1G" },
    { SizeUnit::Terabytes, "1T" },
    { SizeUnit::Petabytes, "1P" },
    { SizeUnit::Exabytes, "1E" },
    { SizeUnit::Zettabytes, "1Z" },
    { SizeUnit::Yottabytes, "1Y" }
};

inline int SimpleSpawn(std::string cmd, std::string &output) {
    FILE *pipe = popen(cmd.c_str(), "r");
    if (pipe != nullptr) {
        char line[256];
        output = "";
        while (fgets(line, sizeof(line), pipe) != nullptr)
            output += line;
    } else
        return errno;

    return pclose(pipe);
}

inline std::string GetTotalSpace(const std::string &path, SizeUnit size_unit) {
    std::string block_size = blockSizeMap.at(size_unit);

    std::string cmd = simple_format(R"END(df --block-size=% % | awk 'NR==2 {print $2}')END", block_size, path);
    std::string total_space;
    int error = Utils::SimpleSpawn(cmd, total_space);

    if (error != 0) {
        alwaysLogAsError(simple_format("Failed to execute: {%}, output={%}", cmd, total_space), error, {});
        return "";
    }

    return trim(total_space);
}

inline std::string GetAvailableSpace(const std::string &path, SizeUnit size_unit) {
    std::string block_size = blockSizeMap.at(size_unit);

    std::string cmd = simple_format(R"END(df --block-size=% % | awk 'NR==2 {print $4}')END", block_size, path);
    std::string available_space;
    int error = Utils::SimpleSpawn(cmd, available_space);

    if (error != 0) {
        alwaysLogAsError(simple_format("Failed to execute: {%}, output={%}", cmd, available_space), error, {});
        return "";
    }

    return trim(available_space);
}

inline std::string GetDiskUsagePercentage(const std::string &path, SizeUnit size_unit) {
    std::string block_size = blockSizeMap.at(size_unit);

    std::string cmd = simple_format(R"END(df --block-size=% % | awk 'NR==2 {print $5}')END", block_size, path);
    std::string usage_percentage;
    int error = Utils::SimpleSpawn(cmd, usage_percentage);

    if (error != 0) {
        alwaysLogAsError(simple_format("Failed to execute: {%}, output={%}", cmd, usage_percentage), error, {});
        return "";
    }

    return trim(usage_percentage);
}

inline std::optional<int32_t> SafeStoi(const std::string &str) {
    int32_t result;
    auto [ptr, ec] = std::from_chars(str.data(), str.data() + str.size(), result);
    if (ec != std::errc() || ptr != str.data() + str.size()) {
        alwaysLogAsError("Error: Invalid argument - Could not convert string to integer", 0, str);
        return std::nullopt;
    }
    return result;
}

//FD-3351 get cpu resource
inline json11::Json execute_script(const std::string &cmd = mdd::DeviceLayout::Scripts("get_cpu_resource.sh")) {
    std::string cmd_output;
    auto err = SimpleSpawn(cmd, cmd_output);
    if (err != 0) {
        //alwaysLogAsError("Cannot get CPU Resource " + cmd_output, 0, {});
        return {};
    }
    //alwaysLogAsInfo("CPU Resource: " + cmd_output + "%", 0, {});
    return json11::Json::object{ { "total", std::stod(cmd_output) } };
}

inline std::string MakeUuid() {
    uuid_t uuid;
    uuid_generate_random(uuid);
    char uuid_str[37];
    uuid_unparse_lower(uuid, uuid_str);

    return std::string(uuid_str);
}

inline std::string GetSHA256FromJson(const json11::Json &data) {
    std::stringstream content;
    content << data.dump();
    return hash_util::GetSHA256(content);
}

inline std::string GetSHA256FromFile(const std::string &filepath) {
    std::ifstream file(filepath, std::ios::binary);
    if (!file.is_open()) {
        alwaysLogAsInfo("Cannot open file to create hash " + filepath, 0, {});
        return "";
    }
    return hash_util::GetSHA256(file);
}

inline std::string GetMD5FromFile(const std::string &filepath) {
    std::ifstream file(filepath);
    if (!file.is_open()) {
        alwaysLogAsInfo("Cannot open file to create md5 hash " + filepath, 0, {});
        return std::string{};
    }
    return string_cast<std::string>(hash_util::GetMD5(file));
}

/* FD-8570: mksquashfs runs through ReportFiles::RunCommand, not a shell -- the output name is a
 * report name, which IsValidReportName lets carry a quote. The log line keeps its old text. */
inline bool SquashDatabase(const std::string &database_name, const std::string &output_name) {
    auto cmd = simple_format(R"END(mksquashfs '%' '%' -comp lzo)END", database_name, output_name);
    alwaysLogAsInfo("use squashfs to compress db: " + cmd, 0, {});
    string output;
    auto err = ReportFiles::RunCommand({ "mksquashfs", database_name, output_name, "-comp", "lzo" }, output);
    if (0 != err) {
        alwaysLogAsError("Could not squash db! " + output, 0, {});
        return false;
    }
    return true;
}

inline bool SquashDatabase(const std::vector<std::string> &database_names, const std::string &output_name) {
    std::stringstream cmd;
    cmd << "mksquashfs ";
    for (const auto &name : database_names) {
        cmd << "'" << name << "' ";
    }
    cmd << "'" << output_name << "' -comp lzo";
    alwaysLogAsInfo("use squashfs to compress db: " + cmd.str(), 0, {});
    std::vector<std::string> argv{ "mksquashfs" };
    argv.insert(argv.end(), database_names.begin(), database_names.end());
    argv.insert(argv.end(), { output_name, "-comp", "lzo" });
    string output;
    auto err = ReportFiles::RunCommand(argv, output);
    if (0 != err) {
        alwaysLogAsError(simple_format("Could not squash db!, command: %, output: %", cmd.str(), output), 0, {});
        return false;
    }
    return true;
}

inline bool is_skipped(int scan_result) {
    std::vector<int> exclude_scan_result_i{
        MddCoreScanResult::Potentially_Vulnerable_File,
        MddCoreScanResult::Sensitive_Data_Found,
        MddCoreScanResult::Yara_Rule_Matched,
        MddCoreScanResult::Potentially_Unwanted
    };
    auto excluded = std::any_of(exclude_scan_result_i.begin(), exclude_scan_result_i.end(), [scan_result](const auto &ele) { return (ele == scan_result); });
    auto isSkipped = (scan_result > 2) && (!excluded);
    return isSkipped;
}

// FD-5650: mdproxy produced no result for the file (MDCore crashed, or never replied). The
// stub result TransformResult builds carries this marker in place of an MDCore code.
constexpr int MDPROXY_ERROR_RESULT = 1000;

// FD-6065: whether a scan result belongs in the "Skipped or Errors" section. The skipped
// counter (CountingResult), the stored files.result column (InsertFiles) and the JSON report
// section (GenerateJson) must all agree on this, or the reported total will not match the
// list beneath it.
//
// There is deliberately no `total_avs != 0` condition here. FD-5508 added one so that a
// DLP/vulnerability-only scan -- where every file comes back Not_Scanned -- would not report
// every file as skipped. That case is already handled precisely upstream:
// ScanSession::ProcessScannedResult erases `scan_results` when `total_avs == 0 &&
// scan_all_result_i == Not_Scanned`, leaving nothing for is_skipped() to match. The condition
// was too broad -- in exactly those AV-less scans it also suppressed genuine skip reasons, so
// an Encrypted_Archive was stored as Blocked with no category at all and appeared in the
// not-clean list while no section counted it. It discarded the "Error reading files" stubs
// too, which carry no total_avs.
inline bool is_skipped_or_error(int scan_result) {
    return is_skipped(scan_result) || (scan_result == MDPROXY_ERROR_RESULT);
}

/* FD-7577: whether a hash stored in a scan report can actually be matched against on a later scan.
 *
 * Several result paths store a placeholder instead of a digest rather than leaving the field out --
 * TransformResult writes "Not Calculated", the user-skip and error stubs write "N/A" -- and a file
 * that was never hashed has none at all. Adding any of those to the skip-by-hash list would create a
 * row that can never match a real file, so the caller must treat them as "no hash" rather than
 * storing them. Length is checked too: a sha256 is 64 hex characters, and HashListDatabase rejects
 * anything else anyway. */
inline bool is_hex(const std::string &value) {
    return !value.empty() && std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return std::isxdigit(c) != 0;
    });
}

inline bool is_usable_sha256(const std::string &hash) {
    return (hash.size() == 64) && is_hex(hash);
}

/* FD-7551: which hash algorithm a digest belongs to, decided by its length -- 32 = md5, 40 = sha1,
 * 64 = sha256, the three hash_list accepts. Returns "" for anything else, including the "N/A" /
 * "Not Calculated" placeholders reports store for files that were never hashed.
 *
 * The UI sends bare hashes with no type (the Add Hash modal has one input, and DeleteSkipByHash
 * carries only hashes), so length is the only signal available -- which is fine, the three lengths
 * do not collide. */
inline std::string hash_type_for_hash(const std::string &hash) {
    if (!is_hex(hash)) {
        return "";
    }
    switch (hash.size()) {
        case 32:
            return "md5";
        case 40:
            return "sha1";
        case 64:
            return "sha256";
        default:
            return "";
    }
}

/* FD-7577: read a file's sha256 out of one row of ReportModel::GetFileResultDetail.
 *
 * That accessor does NOT hand back the stored MD Core result -- GetBlockedFilesDetail and
 * GetCleanFilesDetail build a flattened row with sha256/sha1/md5 lifted to the top level and no
 * `file_info` key at all. Reading `file_info.sha256` therefore finds nothing for every file, which is
 * exactly how the first cut of "skip for future scans" stored zero hashes while reporting 83 files
 * selected. The `file_info` branch is the fallback for a caller holding a raw stored result. */
inline std::string sha256_from_report_row(const json11::Json &row) {
    auto hash = row["sha256"].string_value();
    if (hash.empty()) {
        hash = row["file_info"]["sha256"].string_value();
    }
    return hash;
}

/* FD-7577: a human-readable verdict for one GetFileResultDetail row, for the audit trail on a
 * user-added skip entry. Same flattened shape: a clean row carries scan_all_result_a only when it is
 * NOT "No Threat Detected", and a blocked row does not carry it at all -- so fall back to the boolean
 * flags the row does have. Never returns empty. */
inline std::string verdict_from_report_row(const json11::Json &row) {
    const auto stated = row["scan_all_result_a"].string_value();
    if (!stated.empty()) {
        return stated;
    }
    if (row["infected"].bool_value()) {
        return "Infected";
    }
    if (row["vulnerable"].bool_value()) {
        return "Vulnerable";
    }
    if (row["dlp"].bool_value()) {
        return "Sensitive data found";
    }
    if (row["skipped"].bool_value()) {
        return "Skipped";
    }
    return "No Threat Detected";
}

/* FD-7551: the half-open [first, last) window one paged read covers.
 *
 * The UI's scrollbar can jump anywhere, so offset may land past the end, and limit arrives as
 * whatever the client asked for. Clamps rather than rejecting: a page past the end is an empty page,
 * not an error. A limit of 0 or less yields nothing, matching HashListDatabase::Page. */
inline std::pair<int64_t, int64_t> page_window(int64_t total, int64_t offset, int64_t limit) {
    if (total < 0) {
        total = 0;
    }
    const int64_t first = std::min(std::max<int64_t>(0, offset), total);
    if (limit <= 0) {
        return { first, first };
    }
    return { first, std::min(total, first + limit) };
}

/* FD-7602: how an allowlisted file is labelled in the UI and in the PDF/TXT/JSON reports.
 *
 * MD Core reports these as plain "Whitelisted", which tells the operator nothing about why the file
 * is being skipped -- they had typed a reason when they added it. So the label says the mechanism
 * and then their words: "Skipped by hash - <reason>". A hash with no reason stored still says
 * "Skipped by hash", which is at least specific about the mechanism rather than falling back to
 * Core's wording.
 *
 * THE ONE PLACE THIS LABEL IS PRODUCED. It is called from ProcessScannedResult for every entry
 * however it was added, and nothing else builds it -- FD-7659 removed the copy the clients were
 * baking into the stored reason. So the wording below is the wording on the report, and changing it
 * here changes it everywhere.
 *
 * "Skipped by hash", past tense, per QA. It was "Skip by hash" as first agreed on FD-7602; QA asked
 * for the past tense on review, since the label describes what happened to a file that has already
 * been dealt with, not an instruction. HashListDatabase's StripSkipByHashLabel already accepts both
 * wordings on the way in, so a client still sending the old one is unaffected. */
inline std::string skip_by_hash_label(const std::string &reason) {
    static constexpr const char *kPrefix = "Skipped by hash";
    return reason.empty() ? std::string(kPrefix) : (std::string(kPrefix) + " - " + reason);
}

inline bool is_infected(int scan_result) {
    //fileRet["scan_results"]["scan_all_result_i"].int_value() == 1 ? 1 : 0;
    return ((scan_result == 1) || (scan_result == 22));
}

inline bool is_vulnerable(int vulnarable_verdic) {
    return (vulnarable_verdic == 1);
}

/* FD-7608: read back a `detected_engine` value. It is either "<detected> out of <total>" or the
 * "Infected Files In Archive" marker, so a caller cannot assume the numeric shape. The previous reader took
 * substr(0, 1) and substr(size - 1, 1) and ran std::stoi on them, which throws on the marker and
 * silently misreads any count of two or more digits -- "10 out of 12" came back as 1 and 2.
 * Returns false when the value carries no count.
 */
inline bool parse_detected_engine(const std::string &value, int &detected, int &total) {
    static constexpr std::string_view SEPARATOR = " out of ";
    const auto pos = value.find(SEPARATOR);
    if (pos == std::string::npos)
        return false;

    try {
        detected = std::stoi(value.substr(0, pos));
        total = std::stoi(value.substr(pos + SEPARATOR.size()));
    } catch (const std::exception &e) {
        alwaysLogAsError(simple_format("detected_engine not numeric: %, %", value, e.what()), 0, {});
        return false;
    }
    return true;
}

/* FD-7608: whether the overall verdict is infected while no engine flagged the file itself --
 * the threat is in the archive's contents, not in the archive.
 *
 * Callers used to test `current_av_result_a == "No Threat Detected"`, which only holds when the
 * archive itself was scanned. With "Scan of original unextracted archive" off MD Core never scans
 * it and reports "Not Scanned" instead, so that check silently failed and the UI showed
 * "0 out of N" for an archive it had just flagged as infected. Counting the per-engine
 * threat_found entries is what the number actually means, and it holds either way.
 */
inline bool is_threat_only_inside_archive(const json11::Json &result) {
    if (!is_infected(result["scan_results"]["scan_all_result_i"].int_value()))
        return false;

    for (const auto &engine_result : result["scan_results"]["scan_details"].object_items()) {
        if (!engine_result.second["threat_found"].string_value().empty())
            return false;
    }
    return true;
}

/* FD-7936: how many engines reported a threat on this file, for the "N out of M" count.
 *
 * Counted for an infected file and for a Suspicious one. Suspicious is what MD Core returns when
 * an engine flagged the file on its own heuristics (an encrypted TheZoo archive: Avira reported
 * TR/Bagle.Zip with scan_result_i 2), and that engine is listed in the report's detail panel -- so
 * "0 out of 8" beside it contradicted the list. Any other result leaves the count at 0, as before.
 */
inline int count_detecting_engines(const json11::Json &result) {
    const auto scan_result = result["scan_results"]["scan_all_result_i"].int_value();
    if (!is_infected(scan_result) && scan_result != MddCoreScanResult::Suspicious)
        return 0;

    int detected = 0;
    for (const auto &engine_result : result["scan_results"]["scan_details"].object_items()) { /* https://opswat.atlassian.net/browse/LMS-22843 : infected: 1 & no av detected */
        if (!engine_result.second["threat_found"].string_value().empty()) {
            detected++;
        }
    }
    return detected;
}

/* FD-7608: whether a file was blocked without any engine ever reaching a verdict on it.
 *
 * Every report tile reads its own source: infected / vulnerable / dlp / coo read their columns,
 * Skipped reads the `result` column. A file whose verdict is not "Allowed" but which carries none
 * of those flags therefore matched no tile at all, while still counting towards Total Processed
 * Files -- the reported symptom (an ISO listed in the table with every tile reading 0). Nothing
 * cleared such a file, so it belongs in the "Skipped or Errors" section alongside the results
 * is_skipped_or_error already covers.
 *
 * The `scan_results` guard keeps the AV-less scan path (FD-5508) out: ScanSession erases
 * scan_results when no AV engine ran, and InsertDb deliberately counts those files as clean --
 * classifying them as skipped here would file every file of such a scan under Skipped.
 */
inline bool is_blocked_without_verdict(const json11::Json &result) {
    if (result["scan_results"].is_null())
        return false;
    if (result["process_info"]["result"].string_value() == "Allowed")
        return false;

    const auto scan_result = result["scan_results"]["scan_all_result_i"].int_value();
    if (is_skipped_or_error(scan_result))
        return false; // already classified as skipped

    return !is_infected(scan_result) && !is_vulnerable(result["vulnerability_info"]["verdict"].int_value()) && result["dlp_info"]["verdict"].int_value() != 1 && result["coo"].is_null();
}

// FD-7332: the per-file percentage QueryScan reports for a file whose result has just been parsed.
//
// MD Core's `scan_results.progress_percentage` is the source whenever it survives that far, but
// ScanSession::ProcessScannedResult erases `scan_results` wholesale on an AV-less scan (`total_avs
// == 0 && scan_all_result_i == Not_Scanned` -- COO-only, DLP-only, vulnerability-only), and the 100
// Core put in there goes with it. Reading the erased object back gave 0, so the UI's per-file list
// (ListDetailFiles keys "Processed" off `progress_percentage === 100`) drew a 0% bar beside every
// file of such a scan, for the whole scan.
//
// A missing percentage therefore means processed, not stalled: QueryScan is only ever emitted from
// SendUiMsg once ParsingResult has a finished result in hand -- files still being scanned are
// reported separately by ParsingInprogressTask, which reads Core directly and never sees the
// erasure. TransformResult's mdproxy-error stub keeps its own explicit 0 and is unaffected; those
// rows carry scan_all_result_i == MDPROXY_ERROR_RESULT and render as "Skipped" regardless.
inline int reported_progress_percentage(const json11::Json &result) {
    const auto &percentage = result["scan_results"]["progress_percentage"];
    return percentage.is_number() ? percentage.int_value() : 100;
}

// FD-8024: the percentage an in-progress row shows, given the highest one it has shown before.
//
// ParsingInprogressTask reads MD Core's `scan_results.progress_percentage` for a file still being
// scanned, and since the FD-7339 webhook post action is bound to the File process rule that number
// is no longer monotonic for an archive: an ISO went 5 -> 22 -> 5 -> 55 -> 5 on one scan, as Core
// recounted the parent against the extracted files it knew about at that moment. A failed poll
// (GetFileResult returns null) reads as 0 and drops the bar the same way. Neither means the file
// went backwards, so the row holds the peak. `peak` is the caller's per-file memory, updated here.
inline int held_progress_percentage(int &peak, int reported) {
    peak = std::max(peak, reported);
    return peak;
}

bool FileExists(std::string path);
inline std::string uptime() {
    auto cmd = simple_format(R"END(awk '{printf("%d:%02d:%02d:%02d\n",($1/60/60/24),($1/60/60%24),($1/60%60),($1%60))}' /proc/uptime)END");
    std::string output;
    auto ret = Utils::SimpleSpawn(cmd, output);
    json11::Json::object tmp_log{ { "cmd", cmd }, { "output", output }, { "ret", ret } };
    if (0 != ret || output.empty()) {
        logWrite(LogLevel::debug, 0, simple_format("Could not get uptime"), tmp_log);
        return "";
    }
    std::string line;
    std::stringstream ss;
    ss << output;
    std::getline(ss, line);
    return line;
}

inline std::string GetMddVersion() {
    std::string output;

    auto cmd = R"(dpkg -s ometadefender-drive | awk '$1~/Version/ {printf $2}')";
    auto error = SimpleSpawn(cmd, output);
    if (0 != error) {
        logWrite(LogLevel::error, error, "failed to fetch MDD Drive version", output);
    }
#ifdef MDD_DEBUG
    output = "4.10.0.5678";
#endif
    return output;
}

inline std::string RemoveTrailingSlash(std::string path) {
    if (path.back() == '/' && path.size() > 1)
        path.pop_back();

    return path;
}

inline std::string AddTrailingSlash(std::string path) {
    if (path.back() != '/')
        path += '/';

    return path;
}

// ---------------------------------------------------------------------------
// FD-7754 (Unit 515 pentest): input hardening helpers.
//
// Everything a WebSocket peer sends is untrusted. These helpers are the single
// place where a caller-supplied value is made safe before it reaches a shell
// (SimpleSpawn -> popen), the filesystem, or an outbound HTTP request.
// ---------------------------------------------------------------------------

// Wrap `value` in single quotes so /bin/sh hands it to the spawned command as
// one literal word. Every embedded ' becomes '\'' ; NUL bytes, which a C string
// can never carry through popen anyway, are dropped rather than truncating the
// command at an unexpected place.
inline std::string ShellQuote(const std::string &value) {
    std::string quoted;
    quoted.reserve(value.size() + 2);
    quoted += '\'';
    for (const char c : value) {
        if (c == '\0') {
            continue;
        }
        if (c == '\'') {
            quoted += "'\\''";
        } else {
            quoted += c;
        }
    }
    quoted += '\'';
    return quoted;
}

// True when `name` can only ever address one entry of the directory it is
// joined to: no path separators, not "." or "..", no NUL or control bytes.
inline bool IsPlainFileName(const std::string &name) {
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    for (const unsigned char c : name) {
        if (c == '/' || c == '\\' || c < 0x20 || c == 0x7f) {
            return false;
        }
    }
    return true;
}

// True when `rel` is a relative path that stays inside whatever directory it
// is joined to: not absolute, and no "." / ".." / empty components.
// FD-7754 (regression R1): a scan target that is a directory is recorded with a trailing slash
// (MDProxyPathFormat), and CreateUniqueScanPaths keeps that slash in the remainder a workflow
// stores. IsContainedRelativePath deliberately rejects a trailing separator, so a stored remainder
// is normalised with this before the containment check. Only trailing slashes are removed; a lone
// "/" is left alone because it is an absolute remainder and must still be rejected.
inline std::string NormalizeStoredScanRemainder(std::string remainder) {
    while (remainder.size() > 1 && remainder.back() == '/') {
        remainder.pop_back();
    }
    return remainder;
}

// FD-7754 (Unit 515 F-004 sweep): several handlers log their inbound WebSocket payload verbatim,
// and some payloads carry credentials (the Vault API key, archive and drive passwords). Log through
// this so the value of any such top-level field is replaced; the UI puts them at the top level.
inline json11::Json::object RedactSecretsForLog(json11::Json::object payload) {
    static const char *const kSecretKeys[] = { "apikey", "api_key", "apiKey", "password", "passphrase", "drivePassword",
        "driveKey", "secret", "secretKey", "session_id", "token" };
    for (const auto *key : kSecretKeys) {
        auto it = payload.find(key);
        if (it != payload.end() && !it->second.is_null()) {
            it->second = json11::Json("<redacted>");
        }
    }
    return payload;
}

inline bool IsContainedRelativePath(const std::string &rel) {
    if (rel.empty() || rel.find('\0') != std::string::npos) {
        return false;
    }
    // Decide on the raw text as well: path iteration collapses repeated separators and
    // implementations differ on how a trailing one is reported.
    if (rel.front() == '/' || rel.back() == '/' || rel.find("//") != std::string::npos || rel.find('\\') != std::string::npos) {
        return false;
    }
    const std::filesystem::path p(rel);
    if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) {
        return false;
    }
    for (const auto &component : p) {
        const auto s = component.string();
        if (s.empty() || s == "." || s == "..") {
            return false;
        }
    }
    return true;
}

// Character-level check for URL text typed by an operator (Vault, Central
// Management) that is about to reach a shell command or an HTTP request line:
// non-empty, bounded, printable ASCII, and none of the characters that would let
// the value escape a shell word. Scheme-less Vault URLs are accepted here.
inline bool IsShellSafeUrlText(const std::string &url) {
    constexpr std::size_t kMaxUrlLength = 2048;
    if (url.empty() || url.size() > kMaxUrlLength) {
        return false;
    }
    for (const unsigned char c : url) {
        if (c <= 0x20 || c >= 0x7f) {
            return false; // whitespace, control bytes, non-ASCII
        }
        switch (c) {
            case '\'':
            case '"':
            case '`':
            case '$':
            case ';':
            case '|':
            case '&':
            case '<':
            case '>':
            case '(':
            case ')':
            case '{':
            case '}':
            case '\\':
                return false;
            default:
                break;
        }
    }
    return true;
}

// Shape check for a Central Management URL: IsShellSafeUrlText plus an http(s)
// scheme and a non-empty host token. Reachability and certificates are checked
// elsewhere; this only decides whether the value may be handed to those checks.
inline bool IsPlausibleServerUrl(const std::string &url) {
    if (!IsShellSafeUrlText(url)) {
        return false;
    }
    const bool https = url.compare(0, 8, "https://") == 0;
    const bool http = url.compare(0, 7, "http://") == 0;
    if (!https && !http) {
        return false;
    }
    const std::size_t host_begin = https ? 8 : 7;
    return host_begin < url.size() && url[host_begin] != '/' && url[host_begin] != ':';
}

// Every removable-media volume is mounted below this root (media.cpp,
// MediaManager.cpp); a scan target must resolve to a location under it.
inline std::string MediaRoot() { return mdd::DeviceLayout::Media() + "/"; }

// True when `path` is absolute and stays under MediaRoot() both lexically
// ("/media/Disk1/../../etc" is rejected) and, for the part of it that exists,
// after symlinks are resolved.
inline bool IsScanTargetUnderMediaRoot(const std::string &path) {
    namespace fs = std::filesystem;
    if (path.empty() || path.find('\0') != std::string::npos) {
        return false;
    }
    const fs::path p(path);
    if (!p.is_absolute()) {
        return false;
    }
    const std::string root = MediaRoot();
    const auto under_root = [&root](const fs::path &candidate) {
        const auto s = AddTrailingSlash(candidate.string());
        return s.compare(0, root.size(), root) == 0;
    };
    if (!under_root(p.lexically_normal())) {
        return false;
    }
    std::error_code ec;
    const auto canonical = fs::weakly_canonical(p, ec);
    if (ec) {
        return false;
    }
    return under_root(canonical);
}

inline bool IsDirectory(std::string path) {
    struct stat sb;
    auto res = stat(path.c_str(), &sb);
    if (res != 0) {
        alwaysLogAsError("stat failed", res, path);
        return false;
    }
    auto filetype = sb.st_mode & S_IFMT;
    if (filetype == S_IFDIR) {
        return true;
    }

    return false;
}

// MDProxy expects a directory in the form of '/a/b/c/' in the case of a directory
// and /a/b/c in the case of a file. It will fail otherwise.
// This returns a correctly formatted array given naive array input
inline json11::Json::array MDProxyPathFormat(json11::Json::array path_list) {
    json11::Json::array new_list;
    for (auto path : path_list) {
        auto path_str = path.string_value();
        if (IsDirectory(path_str)) {
            path_str = Utils::AddTrailingSlash(path_str);
        } else {
            path_str = Utils::RemoveTrailingSlash(path_str);
        }
        new_list.push_back(json11::Json(path_str));
    }

    return new_list;
}

inline bool IsReadWriteMountPoint(std::string deviceNodeOrMntPnt) {
    // match exactly
    auto cmd = simple_format(R"END(grep -w '%' /proc/mounts | awk '/rw,/ {print $2}')END", deviceNodeOrMntPnt);
    std::string output;
    auto ret = Utils::SimpleSpawn(cmd, output);
    if (ret != 0 || output.empty())
        return false;
    return true;
}

inline bool HavePartitions(std::string deviceNode) {
    try {
        auto cmd = simple_format("grep -c '%' /proc/partitions", deviceNode);
        std::string output;
        auto ret = Utils::SimpleSpawn(cmd, output);
        if (ret == 0 && !output.empty()) {
            return (stoi(output) > 1);
        }
        logWrite(LogLevel::error, 0, "command failed", std::string{ cmd } + ", " + output);
        return false;
    } catch (std::exception &e) {
        logWrite(LogLevel::error, 0, "failed to convert to number", e.what());
        return false;
    }
}

inline std::string DeviceBusType(std::string deviceNode) {
    // device node should be like /dev/sdb, /dev/sr0, /dev/nvme0n1
    auto command = simple_format("lsblk -d -o tran '%' | tail -n +2", deviceNode);
    std::string out;
    auto ret = Utils::SimpleSpawn(command, out);
    if (ret == 0 && !out.empty())
        return ::trim(out);
    return {};
}

inline std::pair<std::string, std::string> GetDriveSerialNumberAndMpoint();

inline std::string GetDeploymentId() {
    static std::string deploymentId;
    if (!deploymentId.empty())
        return deploymentId;
    int err = Utils::SimpleSpawn("./mdklicense", deploymentId);
    deploymentId.erase(remove(deploymentId.begin(), deploymentId.end(), '\n'), deploymentId.end());
    if (err) {
        logWrite(LogLevel::warn, err, "error getting deployment id", {});
    }

    return deploymentId;
}

#if defined(MDD_DEBUG) || defined(QA_BUILD)
/* FD-8089 -- THE CM DEVICE ID OF A DEVELOPMENT MACHINE.
 *
 * GetDeploymentId() above is the LICENSE deployment id: whatever it returns must equal the id
 * Core's environment computes (what ./mdklicense prints), because the Activation Server bakes it
 * into the returned license.yml's `deployment` field and Core's LicenseValidator regenerates the
 * machine's ids to match it. Deriving it any other way makes Core reject every license (proven
 * 2026-10-05: a license bound to a DEV-machine-id-derived id was rejected five times; the same
 * activation key bound to mdklicense's id was accepted instantly). So GetDeploymentId() is
 * mdklicense's answer, and nothing else, again.
 *
 * Central Management, on the other hand, should still tell the development boxes apart. It gets
 * this id instead -- on a debug build with no drive attached it is derived, by mdklicense's own
 * algorithm (DeploymentIdForDriveSerial), from the per-machine `DEV` + machine-id serial
 * GetDriveSerialNumberAndMpoint already produces; a debug build with a drive attached keeps
 * mdklicense's answer, as does every release build. Only the OCM layer (console URLs, the
 * XF-Deployment-ID header, enrollment binding, artifact target keys) uses it; every license or
 * Activation Server path keeps GetDeploymentId(). */
inline std::string CmDeviceDeploymentId() {
    static std::string cmDeploymentId;
    if (!cmDeploymentId.empty())
        return cmDeploymentId;
    if (const auto drive = GetDriveSerialNumberAndMpoint(); drive.second.empty() && !drive.first.empty()) {
        cmDeploymentId = DeploymentIdForDriveSerial(drive.first);
        alwaysLogAsInfo("development machine: CM device id derived from the developer serial", 0,
                json11::Json(json11::Json::object{ { "serial", drive.first }, { "deployment_id", cmDeploymentId } }));
        return cmDeploymentId;
    }
    return GetDeploymentId();
}
#else
inline std::string CmDeviceDeploymentId() { return GetDeploymentId(); }
#endif

inline void remove_previous_scan_tmp_folder() {
    namespace fs = std::filesystem;
    alwaysLogAsInfo("remove_previous_scan_folder, current dir", 0, fs::current_path().string());
    for (auto const &dir_entry : std::filesystem::directory_iterator{ fs::current_path() }) {
        if (dir_entry.is_directory()) {
            auto folder_name = dir_entry.path().stem().string();
            auto regex_expression = "^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$";
            regex keyRgx(regex_expression, std::regex::icase);
            smatch matches;
            auto found = std::regex_match(folder_name, matches, keyRgx);
            if (found) {
                alwaysLogAsInfo("remove_previous_scan_folder, path", 0, dir_entry.path().string());
                std::error_code ec;
                fs::remove(dir_entry.path(), ec);
            }
        }
    }
}

inline std::string modified_time(std::string path) {
    namespace fs = std::filesystem;
    try {
        // Get the last modification time of the file
        auto lastWriteTime = fs::last_write_time(fs::path(path));

        // Convert the file time to system_clock::time_point
        auto timePoint = std::chrono::time_point_cast<std::chrono::system_clock::duration>(lastWriteTime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());

        // Convert the time_point to time_t
        std::time_t lastWriteTimeT = std::chrono::system_clock::to_time_t(timePoint);
        tm buffer_tm;
        if (::gmtime_r(&lastWriteTimeT, &buffer_tm) == NULL) {
            return "";
        }
        // Convert the time_t to a string representation
        char buffer_char[64];
        if (std::strftime(buffer_char, sizeof(buffer_char), "%Y-%m-%dT%H:%M:%SZ", &buffer_tm) == 0) {
            return "";
        }
        return buffer_char;
    } catch (const std::filesystem::filesystem_error &e) {
        alwaysLogAsInfo("Error accessing the file: " + std::string(e.what()), 0, {});
        return "";
    }
}

inline bool DownloadFile(const std::string &url, const std::string &stored_path, json11::Json::object &log) {
    using namespace HCurl;
    std::ofstream resBody(stored_path, std::ios::binary);
    Easy curl;
    curl.set_default_options();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
    curl.setopt<std::ostream *>(CURLOPT_WRITEDATA, &resBody);
    curl.setopt<const char *>(CURLOPT_URL, url.c_str());
    curl.setopt<const char *>(CURLOPT_CUSTOMREQUEST, "GET");
    auto [curl_code, http_code] = curl.request();
    resBody.close();
    log.insert({ "http_code", http_code });
    log.insert({ "curl_code", curl_code });

    return HCurl::isSuccessfullyRequest({ curl_code, http_code });
}

inline std::string GetPartitionsNumber(std::string devNode) {
    auto pos = devNode.find("/dev/");
    if (pos != std::string::npos) {
        devNode = devNode.substr(std::string("/dev/").size());
    }
    auto command = simple_format(R"(grep -c '%[0-9]' /proc/partitions)", devNode);
    std::string output;
    auto retVal = Utils::SimpleSpawn(command, output);
    if (retVal == 0 && !output.empty())
        return ::trim(output);
    return "";
}

inline bool IsDirectoryMounted(std::string path) {
    std::string output;
    const auto cmd = simple_format("grep -w '%' /proc/mounts", path);
    auto ret = Utils::SimpleSpawn(cmd, output);
    return (ret == 0 && !output.empty());
}

inline json11::Json CrowdStrikeGet(std::string mpoint) {
    if (mpoint.empty()) {
        alwaysLogAsError("CrowdStrikeGet, mpoint is empty", 0, {});
        return json11::Json::array{};
    }
    //auto cmd = simple_format(R"END(find '%' -type f -path '*/CrowdStrike/C-00000291*.sys' 2>/dev/null)END", mpoint);
    mpoint = Filesystem::EnsurePathEnding(mpoint);
    auto cmd = simple_format(R"END(find '%Windows/System32/drivers/CrowdStrike' -type f -name 'C-00000291*.sys' 2>/dev/null)END", mpoint);
    std::string output;
    auto ret = Utils::SimpleSpawn(cmd, output);
    if (ret != 0 || output.empty()) {
        json11::Json::object tmp_log{ { "cmd", cmd }, { "ret", ret }, { "output", output } };
        alwaysLogAsError("CrowdStrikeGet fail", 0, tmp_log);
        return json11::Json::array{};
    }
    json11::Json::array retval;
    std::string line;
    std::stringstream ss;
    ss << output;
    while (std::getline(ss, line)) {
        if (!line.empty()) {
            auto md5 = Utils::GetMD5FromFile(line);
            std::transform(md5.begin(), md5.end(), md5.begin(), ::tolower);
            if (md5 == "1618cd13c5263720ec958c3b24b9d1c8") {
                retval.push_back(line);
            }
        }
    }
    alwaysLogAsInfo("CrowdStrikeGet path", 0, retval);
    return retval;
}

inline bool FileExists(std::string path) {
    namespace fs = std::filesystem;
    std::error_code err;
    auto FsPath = fs::path(path);
    return fs::exists(FsPath, err);
}

inline std::string now_string() {
    auto now = std::chrono::system_clock::now();
    auto milliseconds_since_epoch = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    return std::to_string(milliseconds_since_epoch);
}

/* FD-8570: was `rm -rf '<path>'` through a shell; the path can hold a report name, which may carry
 * a quote. std::filesystem::remove_all does what rm -rf did: a file, a link (not its target) or a
 * whole tree; true when the path is not there, false (and the same debug log) when it fails. */
inline bool RemoveFileByCommand(const std::string &path) {
    if (Utils::FileExists(path)) {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        if (ec) {
            logWrite(LogLevel::debug, 0, simple_format("Could not delete file: %", path), 0);
            return false;
        }
    }
    return true;
}

/* FD-8570: what `rm -rf <prefix>*` did, without the shell (RestorationFiles cleans its /tmp zip
 * and the folder it was extracted to; the prefix comes from the request). Every entry of
 * prefix's directory whose name starts with prefix's last component is removed as rm -rf would;
 * like the glob, an empty last component matches every entry except the hidden ones, and a
 * directory that cannot be listed removes nothing. The prefix is taken literally: the shell also
 * split it at spaces and expanded glob characters inside it, which is the hole being closed. */
inline void RemoveByPrefix(const std::string &prefix) {
    const std::filesystem::path p(prefix);
    const std::string stem = p.filename().string();
    std::filesystem::path dir = p.parent_path();
    if (dir.empty()) {
        dir = ".";
    }
    std::error_code ec;
    std::vector<std::filesystem::path> matches;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.compare(0, stem.size(), stem) == 0 && (!stem.empty() || name[0] != '.')) {
            matches.push_back(it->path());
        }
    }
    for (const auto &match : matches) {
        std::error_code rm_ec;
        std::filesystem::remove_all(match, rm_ec);
    }
}

/* Ref: https://stackoverflow.com/questions/4804298/how-to-convert-wstring-into-string */
inline std::string widestring2string(const std::wstring &wstr) {
    using convert_typeX = std::codecvt_utf8<wchar_t>;
    std::wstring_convert<convert_typeX, wchar_t> converterX;

    return converterX.to_bytes(wstr);
}

/* What cleanup_drive_data() keeps under the data partition at the top of RunMdd; everything else there is
 * deleted. Patterns are relative to the data partition. Built on first use, after the layout is settled. */
inline const std::vector<std::regex> &getRegexList() {
    static const std::vector<std::regex> regexList = [] {
        constexpr std::string_view regexStrings[] = {
            R"(backup/network/[^/]+\.nmconnection)",
            R"(backup/network/90-NM-[^/]+\.yaml)",
            R"(backup/post_actions\.db3)",
            R"(certificates/ca-certificates\.crt)",
            R"(certificates/cert-[^/]+\.cert)", // FD-8329: accepted server certificates (BuildCertFileName)
            R"(configuration/configuration\.json)",
            R"(configuration/default_settings\.json)",
            R"(configuration/predefined_quick_paths\.json)",
            /* FD-7569: the Auto CM enrollment ignition file. cleanup_drive_data() runs at the top
               of RunMdd and deletes everything under /data that is not listed here, so without
               this line the operator's INI is gone before AutoEnrollFromIgnitionFile ever reads
               it -- and the drive would enroll exactly once, on the boot the file was written. */
            R"(configuration/mdd_ignition\.ini)",
            /* FD-7569: the Wi-Fi CA certificate the ignition file names in [NETWORK] ca_cert, which
               the admin places next to it. Without this line cleanup_drive_data() deletes it at the
               top of RunMdd, before ApplyIgnitionNetwork copies it -- and a named CA that is missing
               stops the join outright, so every enterprise drive would boot offline. The file name
               is the admin's choice, so the extension is what is matched (case-insensitive: it is
               written on Windows; .cert is the name the product gives its own certificates); StageWifiCaCert
               refuses any other, since it would be gone. */
            R"(configuration/[^/]+\.([Pp][Ee][Mm]|[Cc][Rr][Tt]|[Cc][Ee][Rr][Tt]?|[Dd][Ee][Rr]))",
            R"(deployment_id\.txt)",
            R"(\.opswat_status)",
            // FD-7647: Kiosk/DTK integration's own session artifacts (see
            // .OPSWAT\.SESSION_ID, .OPSWAT\.TOKEN in FlashManager.cpp) -- without
            // this, cleanup_drive_data() deletes them on the next USB
            // device-change event. Same whitelist gap fixed in DTK's
            // USBProcess.cpp under FD-7631.
            R"(\.OPSWAT/.*\.yml)",
            R"(mdcore/ometascan_\d+\.\d+\.\d+-\d+_amd64\.deb)",
            R"(opswat-support)",
            R"(settings/settings\.json)",
            R"(settings/drive\.db3)",
            R"(settings/engine_records\.json)", // FD-7958: the licensed engine records
            /* FD-7680: `hashes.db3*`, not `hashes.db3` -- the Skip by Hash list AND any
               SQLite sidecar beside it (`-journal` mid-write, `-wal` / `-shm` on a device
               not yet demoted out of WAL by HashListDatabase's ctor).
               Matching only the main file is what emptied the list on every reboot. The
               writer was in WAL, so a freshly added hash lived in `hashes.db3-wal` until
               a checkpoint; cleanup_drive_data() runs at the TOP of RunMdd, before
               anything opens the database, and deleted that -wal as an unrecognised file.
               The rows went with it. A sidecar is not a stray temp file here -- it is the
               only copy of what the operator just typed. */
            R"(settings/hashes\.db3.*)",
            /* FD-7810: the DTK-provisioned hash allowlist, and the record of which of its rows
               Central Management has not been told about yet (WhitelistImport.h).

               cleanup_drive_data() runs at the TOP of RunMdd, before anything reads either of
               them, and deletes every file under /data it does not recognise. Without these two
               lines the CSV the Drive Toolkit just wrote is gone before ImportWhitelistIfNeeded
               ever looks for it -- the import would find nothing on every boot of every device --
               and the pending record would go with it, dropping the exemption that keeps the
               imported rows alive until CM has them. Same gap as FD-7569's ignition file and
               FD-7680's hashes.db3 sidecars: a file another product writes for this one, that
               this one does not create itself.

               The path is the default one the DTK writes. A `whitelist.path` pointing somewhere
               else is an operator's own arrangement and is not covered here. */
            R"(settings/whitelist\.csv)",
            R"(configuration/whitelist_pending_cm\.json)",
            /* FD-8478: the archive password, CM config slot 5, which the Drive Toolkit writes too.
               Without this line it is gone at every boot, before anything reads it. */
            R"(configuration/archive_passwords\.json)",
            /* FD-6982: CM's slot 6, the forensic signing key: the key file as CM served it, with its record.
               Without these lines the key is gone at every boot, before the first cycle, and a Drive that
               never reaches CM again has nothing to sign with. */
            R"(forensics/signing_identity)",
            R"(forensics/signing_identity\.json)",
            R"(MetaDefender\ Drive\ In-Session\ Scan\.exe)",
            R"(MetaDefender/.*)",
            R"(MetaDefenderDriveInSession/.*)",
            R"(tools/CTR/.*)",
            R"(tools/state/.*)",
            // FD-7647: DTK-Kiosk integration tooling.
            R"(tools/KioskIntegration/.*)",
            R"(tools/apfs/apfs-fuse)",
            R"(tools/apfs/apfsutil)",
            R"(tools/bitlocker/README\.txt)",
            R"(tools/bitlocker/unlock_bitlocker\.bat)",
            R"(tools/bitlocker/unlock_bitlocker\.ps1)",
            R"(tools/bitlocker/bitlocker\.key)",
            R"(tools/bitlocker/BitLocker.*\.TXT)",
            R"(tools/bitlocker/BitLocker.*\.txt)",
            R"(tools/opswat-support-generator)",
            R"(updates/ometadefender-drive-\d+\.\d+\.\d+\.\d+-Linux\.deb)",
            R"(updates/upgrades/mdd-pkg\.yml)",
            R"(updates/upgrades/mdd-pkg\.tgz)",
            R"(workflows/[^/]+/workflows\.json)",
            R"(updates/defs/metadescriptor)",
            R"(updates/defs/.*\.yml)",
            R"(updates/defs/.*\.zip)",
            R"(updates/wins_defs/.*\.yml)",
            R"(updates/wins_defs/.*\.zip)",
            R"(upgrade_url)",
            R"(qa\.sh)",
            R"(reports/.*_csv\.zip)",
            R"(reports/.*\.json\.gz)",
            R"(reports/.*\.pdf)",
            R"(reports/.*\.rpt)",
            R"(reports/.*\.txt)",
            R"(reports/in_session_scan/.*\.json)",
            /* FD-8185: the restore action logs (OCM/action_log.h) -- the drive's record of each
               quarantine restore, waiting there until Central Management has it. Without this line
               every entry is deleted at the top of RunMdd (and on every USB device-change cleanup)
               and the restore leaves no trace. Only finished entries, `<action_id>.json`; a
               `.<action_id>.json.tmp` left by a write cut short is incomplete and still goes. */
            R"(reports/action_logs/[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\.json)",
            R"(reports/forensics/.*\.json)",
            R"(reports/forensics/.*\.csv)",
            R"(reports/forensics/.*\.txt)",
            R"(license/license\.yml)",
            R"(SupportPackage)",
            R"(SupportPackage\.sha256)",
            R"(smc_diagnostics\.tar\.gz)"
        };
        std::vector<std::regex> compiledRegexes;
        // Each pattern is relative to the data partition, which the device layout locates (DeviceLayout.h).
        static const std::regex kSpecial(R"([.^$|()\[\]{}*+?\\])");
        const auto root = std::regex_replace(mdd::DeviceLayout::Data(), kSpecial, R"(\$&)") + "/";
        for (const auto &regexStr : regexStrings) {
            compiledRegexes.emplace_back(root + std::string(regexStr), std::regex_constants::ECMAScript);
        }
        return compiledRegexes;
    }();
    return regexList;
}

// Check if a file path matches any regex in the list
inline bool matchesRegexList(const std::string &file_path) {
    const auto &regexList = getRegexList();
    for (const auto &re : regexList) {
        if (std::regex_match(file_path, re)) {
            return true;
        }
    }
    return false;
}

// Determine if a file should be removed
inline bool should_be_removed(const std::string &file_path) {
    return !matchesRegexList(file_path);
}

inline bool RemoveFile(const std::string &path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    auto tmp = fs::remove(fs::path(path), ec);
    return tmp;
}

inline bool RemoveFile(const std::string &path, std::error_code &ec) {
    namespace fs = std::filesystem;
    return fs::remove(fs::path(path), ec);
}

inline bool RemoveFolder(const std::string &path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    return fs::remove_all(fs::path(path), ec);
}

inline bool RemoveFolder(const std::string &path, std::error_code &ec) {
    namespace fs = std::filesystem;
    return fs::remove_all(fs::path(path), ec);
}

inline std::string GetFileExtension(const std::string &fileName) {
    auto fit = fileName.find_last_of(".");
    if (fit != std::string::npos) {
        return fileName.substr(fit + 1);
    }
    return {};
}

inline std::string RemoveExtension(const std::string &fileName, const std::string &extension = "") {
    if (extension.empty()) {
        auto fit = fileName.find_last_of(".");
        if (fit != std::string::npos) {
            return fileName.substr(0, fit);
        }
        return fileName;
    }
    auto extension_length = extension.length();
    if (fileName.size() > extension_length && fileName.substr(fileName.size() - extension_length) == extension) {
        return fileName.substr(0, fileName.size() - extension_length);
    }
    auto fit = fileName.find_last_of(".");
    if (fit != std::string::npos) {
        return fileName.substr(0, fit);
    }
    return fileName;
}

inline pid_t Spawn(std::string dir, std::string exe, std::vector<std::string> args, FILE *&fpStdin, FILE *&fpStdout, FILE *&fpStderr) {
    using namespace std;

    vector<const char *> argv;
    argv.push_back(exe.c_str());
    for (auto &arg : args) {
        argv.push_back(arg.c_str());
    }
    argv.push_back(nullptr);

    auto pid = OsUtils::Spawn(dir, exe, &argv.front(), fpStdin, fpStdout, fpStderr);

    if (pid == -1)
        fpStdin = fpStdout = fpStderr = nullptr;

    return pid;
}

inline int WaitForSpawn(pid_t process) {
    int status = -1;
    auto childPid = waitpid(process, &status, 0);
    if (childPid < 0)
        return -1;
    return WEXITSTATUS(status);
}

inline int WaitForSpawn(std::string dir, std::string exe, std::vector<std::string> args, FILE *&fpStdin, FILE *&fpStdout, FILE *&fpStderr) {
    auto process = Spawn(dir, exe, args, fpStdin, fpStdout, fpStderr);
    if (process == -1)
        return -1;

    return WaitForSpawn(process);
}

inline json11::Json::object ParseYaml(std::istream &in) {
    using namespace std;
    try {
        if (!in.good()) {
            logError("Bad input filestream", 0);
            return {};
        }
        auto docs = YAML::LoadAll(in);
        if (docs.size() != 2) {
            logError("Invalid number of yaml nodes", 0);
            return {};
        }
        in.seekg(0, std::ios_base::beg);
        YamlToJsonEventHandler handler;
        handler.Run(in);
        if (handler._root.size() == 0) {
            logError("Parsed yaml file has no nodes within document", 0);
            return {};
        }
        return handler._root[0].object_items(); // Keys should be in first document
    } catch (YAML::ParserException &ex) {
        logWrite(LogLevel::error, 0, "Could not parse license.yml to retrieve md.com keys.", ex.what());
        return {};
    } catch (std::exception &e) {
        logWrite(LogLevel::error, 0, "Could not parse license.yml to retrieve md.com keys.", e.what());
        return {};
    }
    return {};
}

/**
 * @brief
 *
 * @param select_for_compare
 * @param compare_with_selected
 * @param check_equal true if we want to check >=
 * @return true if select_for_compare > compare_with_selected or select_for_compare >= compare_with_selected if check_equal = true
 * @return false if otherwise
 */
inline bool IsNewer(std::string select_for_compare, std::string compare_with_selected, bool check_equal) {
    if (select_for_compare.empty() || compare_with_selected.empty())
        return false;

    auto rhs = split(select_for_compare, '.');
    auto lhs = split(compare_with_selected, '.');
    while (rhs.size() < 4)
        rhs.push_back("0");
    while (lhs.size() < 4)
        lhs.push_back("0");

    try {
        for (int i = 0; i < 4; ++i) {
            if (string_cast<int>(rhs[i]) != string_cast<int>(lhs[i]))
                return string_cast<int>(rhs[i]) > string_cast<int>(lhs[i]); // Either newer or older
        }
    } catch (const std::exception &excep) {
        alwaysLogAsError("Cannot convert string to number " + std::string(excep.what()), 0, {});
        return false;
    }
    return check_equal;
}

inline std::string LableForPath(std::string path, char delimeter = '/') {
    // Traverse from right
    if (path[path.length() - 1] == delimeter) {
        path.erase(path.length() - 1);
    }
    auto index = path.find_last_of(delimeter);
    if (index == std::string::npos) {
        return path;
    } else {
        return path.substr(index + 1);
    }
}

// FD-160, given a path to file. Obtain it's stats
inline json11::Json jsonStat(std::string path) {
    /* --key----|--------Def----------------
  st_dev      | ID of device containing file
  st_ino      | Inode number
  st_mode     | File type and mode
  st_nlink    | Number of hard links
  st_uid      | User ID of owner
  st_gid      | Group ID of owner
  st_rdev     | Device ID (if special file)
  st_size     | Total size, in bytes
  st_blksize  | Block size for filesystem I/O
  st_blocks   | Number of 512B blocks allocated
  st_atim     | Time of last access
  st_mtim     | Time of last modification
  st_ctim     | Time of last status change */
    struct stat sb;
    if (lstat(path.c_str(), &sb) != 0) {
        // TODO: Log error message here?, [FD-160]
        return json11::Json::object{ { "err", "failed to get file stats" } };
    }

    auto j = json11::Json::object{
        { "st_mode", static_cast<int>(sb.st_mode) },
        { "st_ino", static_cast<int>(sb.st_ino) },
        { "st_dev", static_cast<int>(sb.st_dev) },
        { "st_nlink", static_cast<int>(sb.st_nlink) },
        { "st_uid", static_cast<int>(sb.st_uid) },
        { "st_gid", static_cast<int>(sb.st_gid) },
        { "st_size", static_cast<int>(sb.st_size) },
        { "st_atime", static_cast<double>(sb.st_atime) },
        { "st_mtime", static_cast<double>(sb.st_mtime) },
        { "st_ctime", static_cast<double>(sb.st_ctime) },
    };
    return json11::Json(j);
}

enum DiskSpaceUsage { //In percent
    CRITICAL_THRESHOLD = 90,
    MEDIUM_THRESHOLD = 80,
};

inline int GetUsedSpacePercent(std::string output) {
    int retVal = 0;
    auto output_vector = split(trim(output), '\n');

    if (output_vector.size() > 1) {
        if (output_vector[1].length() > 1) {
            std::string temp = trim(output_vector[1]);
            std::string usedPcent = temp.substr(0, output_vector[1].length() - 1);

            try {
                retVal = std::stoi(usedPcent);
            } catch (...) {
                alwaysLogAsError("Failed to convert string to integer value", 0, {});
            }
        }
    }

    return retVal;
}

inline uint GetUsedSpace(std::string _root = mdd::DeviceLayout::Os()) {
    //get free space only be applied for mount point, not folder
    std::string cmd = simple_format("df -k --output=pcent '%'", _root);
    std::string output;

    if (0 != Utils::SimpleSpawn(cmd, output)) {
        alwaysLogAsError("Could not get used space of directory: " + _root, 0, {});
        return 0;
    }

    if (!output.empty()) {
        return GetUsedSpacePercent(output);
    }

    return 0;
}

inline std::string urlEncode(const std::string &raw) {
    std::ostringstream encoded;
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            encoded << c; // Safe characters
        } else if (c == ' ') {
            encoded << '+'; // Spaces become '+'
        } else {
            encoded << '%' << std::uppercase << std::setw(2) << std::setfill('0') << std::hex << static_cast<int>(c);
        }
    }
    return encoded.str();
}

inline std::string urlDecode(const std::string &encoded) {
    std::string decoded;
    size_t length = encoded.length();
    for (size_t i = 0; i < length; i++) {
        if (encoded[i] == '%') {
            if (i + 2 < length && std::isxdigit(encoded[i + 1]) && std::isxdigit(encoded[i + 2])) {
                // Convert hex to char
                int value;
                std::stringstream ss;
                ss << std::hex << encoded.substr(i + 1, 2);
                ss >> value;
                decoded += static_cast<char>(value);
                i += 2; // Skip the next 2 characters
            } else {
                decoded += '%'; // if invalid encoding, just add the '%' character
            }
        } else if (encoded[i] == '+') {
            decoded += ' '; // Replace '+' with space
        } else {
            decoded += encoded[i];
        }
    }
    return decoded;
}

inline unsigned long long GetAvailableSpaceMB(const std::string &path) {
    struct statvfs stat;
    if (statvfs(path.c_str(), &stat) == -1) {
        alwaysLogAsError("Could not get available space of directory: " + path, 0, {});
        return 0;
    }
    return (stat.f_bavail * stat.f_frsize) / (1024 * 1024);
}

inline bool IsUsedSpaceReachLimit(std::string path, double threshold) {
    struct statvfs stat;
    if (statvfs(path.c_str(), &stat) == -1) {
        alwaysLogAsError("Could not get used space in bytes of directory: " + path, 0, {});
        return false;
    }
    unsigned long long avail_space = stat.f_bavail * stat.f_frsize;
    unsigned long long threshold_space = (unsigned long long)(threshold * 1024 * 1024 * 1024); //Limit threshold in GB
    //alwaysLogAsInfo("Available disk space: ", 0, tmp_log);
    if (avail_space <= threshold_space) {
        json11::Json::object tmp_log{ { "avail_space_MB", static_cast<double>(avail_space / (1024 * 1024)) }, { "threshold_space_MB", static_cast<double>(threshold_space / (1024 * 1024)) } };
        alwaysLogAsError("Available disk space is less than threshold: ", 0, tmp_log);
        return true;
    }
    return false;
}

inline uint GetDiskSpace(DiskSpace s) {
    std::string _root = mdd::DeviceLayout::Os();
    //get free space only be applied for mount point, not folder
    std::map<DiskSpace, std::string> space{ { total, "size" }, { usage, "used" } };
    std::string cmd = simple_format("df -k --output=% '%' | tail -1", space[s], _root);
    std::string output;

    if (0 != Utils::SimpleSpawn(cmd, output)) {
        alwaysLogAsError("Could not get total space of directory: " + _root, 0, {});
        return 0;
    }

    if (!output.empty()) {
        return std::stoi(output);
    }

    return 0;
}

inline std::string GetDeviceId() {
    static std::string serial_number;
    if (!serial_number.empty())
        return serial_number;
    const std::string get_sn_cmd = simple_format("dmidecode -s system-serial-number");
    Utils::SimpleSpawn(get_sn_cmd, serial_number);
    serial_number.erase(std::remove_if(serial_number.begin(), serial_number.end(), [](unsigned char c) {
        return !(std::isdigit(c) || std::isalpha(c));
    }),
            serial_number.end());

    return serial_number;
}

inline std::unordered_map<std::string, std::string> GetUUIDMountPointMap() {
    const std::vector<std::string> driveMountpoint = { mdd::DeviceLayout::Data(), mdd::DeviceLayout::Efi(), mdd::DeviceLayout::Os() };
    std::unordered_map<std::string, std::string> retVal;
    std::string output;
    const std::string cmd = simple_format("lsblk -o MOUNTPOINT,UUID,PTUUID -J");
    auto retValue = SimpleSpawn(cmd, output);
    if (retValue != 0) {
        alwaysLogAsError(simple_format("Could not execute command: %", cmd), 0, {});
        return retVal;
    }

    std::string err;
    auto parsedOutput = json11::Json::parse(output, err);

    if (err.size() > 0) {
        alwaysLogAsError(simple_format("Could not parse mountpoint, uuid output! Contents: %", output), 0, {});
        return retVal;
    }

    json11::Json::array mountpoint_uuid_vector = parsedOutput["blockdevices"].array_items();
    std::for_each(mountpoint_uuid_vector.begin(), mountpoint_uuid_vector.end(), [&retVal, &driveMountpoint](auto &ele) {
        if (!ele["mountpoint"].is_null()) {
            if (std::find(driveMountpoint.begin(), driveMountpoint.end(), ele["mountpoint"].string_value()) != driveMountpoint.end())
                return; //skip drive mountpoint
            if (!ele["uuid"].is_null()) {
                retVal[ele["uuid"].string_value()] = ele["mountpoint"].string_value();
            } else if (!ele["ptuuid"].is_null()) {
                retVal[ele["ptuuid"].string_value()] = ele["mountpoint"].string_value();
            }
        }
    });

    return retVal;
}

inline json11::Json GetUSBInterface() {
    static json11::Json::object usb_info;
    if (usb_info.empty()) {
        std::string output;
        Utils::SimpleSpawn(mdd::DeviceLayout::Scripts("get_usb_interface.sh"), output);
        alwaysLogAsInfo(simple_format("[GetUSBInterface] %", output), 0, {});
        //Output format:
        //USB Speed: xx {G,M}bps | USB Interface: USB x.x
        if (auto raw_data = split(trim(output), '|'); raw_data.size() > 1) {
            usb_info["drive_device"] = raw_data[0];
            usb_info["usb_interface"] = raw_data[1];
        }
    }
    return usb_info;
}

template <typename input_it>
inline std::string ReplaceMountPointWithUUID(const std::string &path, const input_it &begin, const input_it &end) {
    // first is uuid
    // second is mount point
    // eg: /media/Disk123/folder1/folder2/abc.txt
    namespace fs = std::filesystem;
    const auto &iter = std::find_if(begin, end, [&path](const auto &elements) {
        auto matchPos = path.find(elements.second);
        // Ignore root mount point and limit found pos to first 15 chars
        return (elements.second != "/") && (matchPos == 0);
    });
    if (iter == end) {
        alwaysLogAsError("Cannot find mount point with path " + path, 0, {});
        return path;
    }
    auto mount_point = Filesystem::EnsurePathEnding(iter->second);
    auto tmp_path = fs::path(iter->first) / fs::path(path.substr(mount_point.length()));
    return tmp_path.string();
}

inline std::vector<std::string> GetUniqueDiskScanPaths(std::vector<std::string> scanPaths) {
    std::vector<std::string> uniqueDiskScanPaths;
    std::set<std::string> scanDisksMntPnt;
    for (auto &path : scanPaths) {
        auto pos = path.find('/', 1);
        if (pos != std::string::npos) {
            auto pos2 = path.find('/', pos + 1);
            auto diskMntpnt = path.substr(0, pos2); // eg: media/Disk1
            scanDisksMntPnt.insert(diskMntpnt);
        }
    }
    uniqueDiskScanPaths.insert(uniqueDiskScanPaths.end(), scanDisksMntPnt.cbegin(), scanDisksMntPnt.cend());
    return uniqueDiskScanPaths;
}

template <typename input_it>
inline std::string ReplaceUUIDWithMountPoint(const std::string &path, const input_it &begin, const input_it &end) {
    // first is uuid
    // second is mount point
    const auto &iter = std::find_if(begin, end, [&path](const auto &elements) {
        return path.find(elements.first) != std::string::npos;
    });
    if (iter == end) {
        alwaysLogAsError("Cannot find uuid with path " + path, 0, {});
        return path;
    }
    return iter->second + path.substr(iter->first.length());
}

template <typename input_it>
inline std::string ReplaceUUIDWithMountPoint1(const std::string &path, const input_it &begin, const input_it &end, bool &found) {
    // first is uuid
    // second is mount point
    const auto &iter = std::find_if(begin, end, [&path](const auto &elements) {
        return path.find(elements.first) != std::string::npos;
    });
    if (iter == end) {
        alwaysLogAsError("Cannot find uuid with path " + path, 0, {});
        found = false;
        return path;
    }
    found = true;
    return iter->second + path.substr(iter->first.length());
}

inline std::uint64_t GetFileSize(std::string path) {
    // refer function json11::Json jsonStat(std::string path)
    struct stat sb;
    if (lstat(path.c_str(), &sb) != 0) {
        alwaysLogAsError(simple_format("Cannot get size, path %", path), 0, {});
        return 0;
    }
    return static_cast<std::uint64_t>(sb.st_size);
}

inline std::string GetFileType(std::string path) {
    std::string fileType;
    std::string out;
    if (0 != Utils::SimpleSpawn(simple_format("file %", path), out)) {
        return std::string{};
    }
    if (out.empty()) {
        return std::string{};
    }
    auto pos = out.find(':');
    if (pos != std::string::npos) {
        fileType = out.substr(pos + 1, out.size() - pos - 2); //remove \n
    }
    return fileType;
}

inline bool UnMount(std::string mountPoint) {
    if (!Utils::IsDirectoryMounted(mountPoint)) {
        //alwaysLogAsInfo("directory is not mounted: ", 0, mountPoint);
        return true;
    }
#if MDD_DEBUG
    std::string cmd = simple_format("../../scripts/prod-scripts/UnmountInClearMedia.sh %", mountPoint);
#else
    std::string cmd = simple_format("% %", mdd::DeviceLayout::Scripts("UnmountInClearMedia.sh"), mountPoint);
#endif
    std::string out;
    auto ret = Utils::SimpleSpawn(cmd, out);
    // std::string output;
    // auto ret = Utils::SimpleSpawn(simple_format(R"END(umount '%')END", mountPoint), output);
    if (0 != ret) {
        json11::Json::object tmp_log{ { "ret", ret }, { "output", out }, { "mountPoint", mountPoint } };
        alwaysLogAsError("Could not umount folder: ", 0, tmp_log);
        {
            auto cmd = simple_format("fuser -m '%'", mountPoint);
            std::string output;
            auto ret = Utils::SimpleSpawn(cmd, output);
            json11::Json::object tmp_log{ { "ret", ret }, { "output", output } };
            alwaysLogAsInfo(cmd, 0, tmp_log);
        }
        {
            std::string cmd = "ps -aux";
            std::string output;
            int ret = Utils::SimpleSpawn(cmd, output);
            json11::Json::object tmp{ { "ret", ret }, { "output", output } };
            alwaysLogAsInfo(cmd, 0, tmp);
        }
        return false;
    }
    return true;
}

inline std::string ConvertToUTF8(std::string text) {
    if (text.empty()) {
        return std::string{};
    }
    const std::string fileName = "file-to-convert";
    // iconv work on input file
    ofstream stream;
    stream.open(fileName, ios::trunc | ios::out);
    stream << text;
    stream.close();

    std::string encodedCharSet;
    std::string outCmdFile;
    Utils::SimpleSpawn(simple_format("file --mime %", fileName), outCmdFile); //get encode charset
    if (outCmdFile.empty()) {
        return std::string{};
    }
    auto pos = outCmdFile.find("charset=", 0);
    if (pos != std::string::npos) {
        auto beginPos = pos + std::string("charset=").size();
        encodedCharSet = outCmdFile.substr(beginPos, outCmdFile.size() - beginPos - 1); //remove \n
    }
    encodedCharSet = s2upper(encodedCharSet.c_str());
    if (encodedCharSet == "UTF-8") { // already utf-8
        return text;
    }
    std::string outConvert;
    auto convertCmd = simple_format("iconv -f % -t UTF-8//TRANSLIT % 2>/dev/null", encodedCharSet, fileName);
    Utils::SimpleSpawn(convertCmd, outConvert);
    if (outConvert.empty()) {
        return std::string{};
    }
    return outConvert;
}

// FD-8513: one value per OS install a prod-scripts probe finds on one volume, or on every
// mounted volume when mountPoint is empty. Never cached.
inline std::vector<std::string> ProbeVolumes(const std::string &script, const std::string &mountPoint) {
    const std::string cmd = mountPoint.empty() ? script : simple_format("% %", script, mountPoint);
    std::string output;
    if (Utils::SimpleSpawn(cmd, output) != 0) {
        return {};
    }
    return HostNaming::ParseProbeLines(output);
}

inline std::vector<std::string> SystemHostnamesOn(const std::string &mountPoint) {
    return ProbeVolumes(mdd::DeviceLayout::Scripts("get-system-hostname.sh"), mountPoint);
}

inline std::vector<std::string> SystemOsNamesOn(const std::string &mountPoint) {
    return ProbeVolumes(mdd::DeviceLayout::Scripts("get-system-os.sh"), mountPoint);
}

inline std::string GetSystemHostname(bool refresh = false, std::string mountPoint = "") {
    static std::set<std::string> systemHostname;
    if (!refresh && !systemHostname.empty()) {
        return *systemHostname.begin();
    }
    const auto found = SystemHostnamesOn(mountPoint);
    static bool call_hostname_once = false;
    if (!call_hostname_once) {
        alwaysLogAsInfo(simple_format("System hostname, mount point: '%', found: %", mountPoint, json11::Json(found).dump()), 0, {});
        call_hostname_once = true;
    }
    systemHostname.insert(found.begin(), found.end());
    return systemHostname.empty() ? std::string{} : *systemHostname.begin();
}

/* FD-8513: one property of the machine a scan reads, probed at scan start: the first value on
 * a scanned volume, else the one every mounted volume agrees on (HostNaming::ChooseMachineValue).
 * Not a boot-wide cache: with a dual boot, a second OS disk or a volume unlocked later, that
 * remembers every OS seen and answers whichever name sorts first. */
inline std::string ScanMachineValue(const std::string &what,
        std::vector<std::string> (*probe)(const std::string &), const json11::Json::array &scanPath) {
    const auto volumes = HostNaming::ScannedVolumeMountPoints(scanPath);
    std::vector<std::string> onScanned;
    for (const auto &mountPoint : volumes) {
        const auto found = probe(mountPoint);
        onScanned.insert(onScanned.end(), found.begin(), found.end());
    }
    const auto onMounted = onScanned.empty() ? probe("") : std::vector<std::string>{};
    const auto chosen = HostNaming::ChooseMachineValue(onScanned, onMounted);
    const json11::Json::object log_info{ { "scanned_volumes", json11::Json(volumes) },
        { "on_scanned_volumes", json11::Json(onScanned) },
        { "on_mounted_volumes", json11::Json(onMounted) },
        { what, chosen } };
    alwaysLogAsInfo("Scan " + what, 0, log_info);
    return chosen;
}

inline std::string ScanHostname(const json11::Json::array &scanPath) {
    return ScanMachineValue("hostname", SystemHostnamesOn, scanPath);
}

inline std::string ScanHostOs(const json11::Json::array &scanPath) {
    return ScanMachineValue("host_os", SystemOsNamesOn, scanPath);
}

inline std::string GetDeviceName() {
    static std::string deviceName;
    if (!deviceName.empty())
        return deviceName;
    std::string output;
    Utils::SimpleSpawn("dmidecode | grep -A2 '^System Information'", output);
    deviceName = HostNaming::DeviceBrandName(output);
    return deviceName;
}

inline time_t GetTimePoint() {
    auto now = std::chrono::system_clock::now();
    return std::chrono::system_clock::to_time_t(now);
}

inline std::string GetSystemTimeZone() {
    namespace fs = std::filesystem;
    std::error_code ec;
    auto target = fs::read_symlink("/etc/localtime", ec);
    if (ec) {
        return "UTC";
    }
    const std::string prefix = "/usr/share/zoneinfo/";
    auto path = target.string();
    auto pos = path.find(prefix);
    if (pos == std::string::npos) {
        return "UTC";
    }
    return path.substr(pos + prefix.size());
}

inline std::string GetFormatDatetime(std::string format = "%d-%b-%Y %H:%M:%S") {
    std::time_t timeNow = std::time(0);
    std::tm now;
    {
        std::lock_guard<std::mutex> guard(_time_mutex);
        tzset();
        if (::localtime_r(&timeNow, &now) == NULL) {
            return "";
        }
    }
    std::stringstream ss;
    ss << std::put_time(&now, format.c_str());
    return ss.str();
}

// systemHostname: ScanHostname(scanPath), resolved once per scan; empty falls back to the device name.
inline std::string ReportSuggestedName(json11::Json::array scanPath, const std::string &scan_mode, const std::string &systemHostname) {
    // format: {hostname/device name}_{partition labels}_{scan mode}_{date}, see HostNaming::ComposeReportName
    std::string date = GetFormatDatetime("%d-%b-%Y_%H-%M-%S");

    const auto scanDisksMntPnt = HostNaming::ScannedVolumeMountPoints(scanPath);
    const auto hostname = systemHostname.empty() ? Utils::GetDeviceName() : systemHostname;

    std::string jsonText;
    const std::string lsblkCMD = "lsblk -o MOUNTPOINT,UUID,PTUUID,LABEL -J";
    Utils::SimpleSpawn(lsblkCMD, jsonText);

    std::string parsedErr;
    auto parsed = json11::Json::parse(jsonText, parsedErr);
    if (parsedErr.size() > 0) {
        alwaysLogAsError(simple_format("Failed to parse json, cmd %, output: %", lsblkCMD, jsonText), 0, {});
        return HostNaming::ComposeReportName(hostname, std::nullopt, scan_mode, date);
    }
    auto mntPntUUIDLabelVec = parsed["blockdevices"].array_items();

    std::unordered_map<std::string, std::string> reduceVec;
    std::for_each(mntPntUUIDLabelVec.begin(), mntPntUUIDLabelVec.end(), [&reduceVec](auto &ele) {
        if ((!ele["uuid"].is_null() || !ele["ptuuid"].is_null()) && !ele["mountpoint"].is_null()) {
            reduceVec[ele["mountpoint"].string_value()] = ele["label"].string_value();
        }
    });

    // append scan disk label, eg: Label1Label2
    std::string partLabel;
    for (auto &diskMntPnt : scanDisksMntPnt) {
        for (auto ele : reduceVec) {
            if (ele.first == diskMntPnt && !ele.second.empty()) {
                partLabel.append(ele.second);
            }
        }
    }
    return HostNaming::ComposeReportName(hostname, partLabel, scan_mode, date);
}

inline bool DoesLicenseDiffer(json11::Json::object oldLicense, json11::Json::object newLicense) {
    //  { "license",
    //         json11::Json::object{
    //             { "first_activation", true },
    //             { "license_type", "" },
    //             { "product_name", "" },
    //             { "expiration", 0 },
    //             { "deployment_id", "" },
    //             { "activation_key", "" }
    //         } },

    auto oldFA = oldLicense["first_activation"].bool_value();
    auto oldLT = oldLicense["license_type"].string_value();
    auto oldPN = oldLicense["product_name"].string_value();
    auto oldExp = oldLicense["expiration"].number_value();
    auto oldDI = oldLicense["deployment_id"].string_value();
    auto oldAK = oldLicense["activation_key"].string_value();

    auto newFA = newLicense["first_activation"].bool_value();
    auto newLT = newLicense["license_type"].string_value();
    auto newPN = newLicense["product_name"].string_value();
    auto newExp = newLicense["expiration"].number_value();
    auto newDI = newLicense["deployment_id"].string_value();
    auto newAK = newLicense["activation_key"].string_value();

    return std::tie(oldFA, oldLT, oldPN, oldExp, oldDI, oldAK) != std::tie(newFA, newLT, newPN, newExp, newDI, newAK);
}

inline bool is_base64(unsigned char c) {
    return (isalnum(c) || (c == '+') || (c == '/'));
}

inline std::string base64_encode(unsigned char const *bytes_to_encode, unsigned int in_len) {
    std::string ret;
    int i = 0;
    int j = 0;
    unsigned char char_array_3[3];
    unsigned char char_array_4[4];

    while (in_len--) {
        char_array_3[i++] = *(bytes_to_encode++);
        if (i == 3) {
            char_array_4[0] = (char_array_3[0] & 0xfc) >> 2;
            char_array_4[1] = ((char_array_3[0] & 0x03) << 4) + ((char_array_3[1] & 0xf0) >> 4);
            char_array_4[2] = ((char_array_3[1] & 0x0f) << 2) + ((char_array_3[2] & 0xc0) >> 6);
            char_array_4[3] = char_array_3[2] & 0x3f;

            for (i = 0; (i < 4); i++)
                ret += base64_chars[char_array_4[i]];

            i = 0;
        }
    }

    if (i) {
        for (j = i; j < 3; j++)
            char_array_3[j] = '\0';

        char_array_4[0] = (char_array_3[0] & 0xfc) >> 2;
        char_array_4[1] = ((char_array_3[0] & 0x03) << 4) + ((char_array_3[1] & 0xf0) >> 4);
        char_array_4[2] = ((char_array_3[1] & 0x0f) << 2) + ((char_array_3[2] & 0xc0) >> 6);
        char_array_4[3] = char_array_3[2] & 0x3f;

        for (j = 0; (j < i + 1); j++)
            ret += base64_chars[char_array_4[j]];

        while ((i++ < 3))
            ret += '=';
    }

    return ret;
}

inline std::string Base64Encode(const std::string &toEncode) {
    vector<unsigned char> chars;
    for (size_t i = 0; i < toEncode.length(); i++)
        chars.push_back((unsigned char)toEncode[i]);

    auto length = static_cast<unsigned int>(chars.size());
    return base64_encode(&chars[0], length);
}

inline std::string EncryptZipPassword(const std::string &password) {
    static const char KEY_XOR = 0; /* redacted */
    const std::string PWD_SALT = "<redacted>";
    auto pass = password + PWD_SALT;

    // Initialize the array with null characters
    std::array<char, 10> arr_array{};

    // Copy up to 9 characters from pass to arr_array and ensure null termination
    std::size_t num_chars_to_copy = std::min(pass.size(), arr_array.size() - 1);
    std::copy_n(pass.begin(), num_chars_to_copy, arr_array.begin());
    arr_array[num_chars_to_copy] = '\0'; // Ensure null termination

    const auto compiled_password = compileXOR(arr_array, KEY_XOR);
    std::stringstream content;
    content << runtimeXOR(compiled_password, KEY_XOR);
    return hash_util::GetSHA256(content);
}

inline json11::Json::array GetMountPointFromPaths(json11::Json::array scanPaths) {
    json11::Json::array mpoints;
    std::set<std::string> scanDisksMntPnt;
    for (auto &path : scanPaths) {
        auto pos = path.string_value().find('/', 1);
        if (pos != std::string::npos) {
            auto pos2 = path.string_value().find('/', pos + 1);
            auto diskMntpnt = path.string_value().substr(0, pos2); // eg: media/Disk1
            scanDisksMntPnt.insert(Filesystem::EnsurePathEnding(diskMntpnt));
        }
    }
    mpoints.insert(mpoints.end(), scanDisksMntPnt.cbegin(), scanDisksMntPnt.cend());
    return mpoints;
}

inline std::optional<bool> engine_outdated(std::string iso8601, uint n) {
    //std::string iso8601 = "2024-06-25T00:00:00.000Z";
    // Parse the date-time string into a tm struct
    std::tm tm = {};
    std::istringstream ss(iso8601);
    ss >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S");
    if (ss.fail()) {
        alwaysLogAsError("Parse failed", 0, iso8601);
        return std::nullopt;
    }

    // Convert tm struct to time_t (since the input is in UTC, use timegm)
    std::time_t time_since_epoch = timegm(&tm);

    // Convert time_t to time_point
    std::chrono::system_clock::time_point time_point = std::chrono::system_clock::from_time_t(time_since_epoch);

    // Get the duration since epoch
    auto duration_since_epoch = time_point.time_since_epoch();

    // Convert to seconds
    auto def_time_date = std::chrono::duration_cast<std::chrono::hours>(duration_since_epoch).count();
    auto current_date = std::chrono::duration_cast<std::chrono::hours>(std::chrono::system_clock::now().time_since_epoch()).count();
    // #ifdef MDD_DEBUG
    //     auto ret_val = ((current_date - def_time_date) / 24) > n;
    //     json11::Json::object tmp_log{{"def_time_date", static_cast<double>(def_time_date)}, {"current_date", static_cast<double>(current_date)}, {"outdated_day", static_cast<double>((current_date - def_time_date) / 24)}, {"engine_outdated_days", static_cast<double>(n)}, {"ret_val", ret_val}, {"def_time", iso8601}};
    //     alwaysLogAsInfo("is_engine_outdated", 0, tmp_log);
    // #endif
    return ((current_date - def_time_date) / 24) > n;
}

inline bool is_engine_outdated(const json11::Json &ele_obj, uint engine_outdated_days) {
    if (ele_obj["def_time"].is_null() || ele_obj["def_time"].string_value().empty()) {
        return true;
    }
    return engine_outdated(ele_obj["def_time"].string_value(), engine_outdated_days).value_or(true);
}

// FD-5289: MDCore's Country-of-Origin engine (matched against Core's own `eng_id`, distinct
// from MDD's own homegrown `coo/coo.h::Coo` feature). A test license can already grant this via
// a "coo_.*_linux" licensed_engines regex, which makes Core report/activate the package -- but
// product decision is to keep it fully hidden (not visible/operable/configurable) until a
// separate ticket (FD-3148) decides to actually adopt it. Every place that surfaces Core's engine
// list to the UI, to a scan trigger, or to the CM engine-update pipeline must exclude ids matching
// this, regardless of what the license permits.
inline bool IsHiddenCooEngineId(const std::string &engineId) {
    static const std::regex kCooEngineIdPattern(R"(coo_.*_linux)");
    return std::regex_match(engineId, kCooEngineIdPattern);
}

//FD-3910
inline std::string GetDeviceIdByHostAndMac() {
    std::string host_output = GetSystemHostname().empty() ? "D" : GetSystemHostname();
    std::string cmd = R"END(nmcli device show | grep GENERAL.HWADDR | head -n 1 | awk {' print $2 '} | sed "s/://g")END";
    std::string mac_output;
    Utils::SimpleSpawn(cmd, mac_output);
    std::string output = SimpleWeb::Crypto::Base64::encode((SimpleWeb::Crypto::sha1(host_output + mac_output)));
    std::string patterns_remove = "+/=";
    output.erase(std::remove_if(output.begin(), output.end(),
                         [&patterns_remove](char c) //Remove character +, /, = in the patterns
                         { return patterns_remove.find(c) != std::string::npos; }),
            output.end());
    return (output);
}

//FD-3910 Handle in cases serial number not exist
inline std::string GetDeviceIdFusion() {
    std::string deviceId = GetDeviceId();
    return (deviceId == "NotSpecified" || deviceId == "") ? GetDeviceIdByHostAndMac() : deviceId;
}

/** Physical disk serial for a block devnode (partition or whole disk), via lsblk. Empty if unknown. */
inline std::string GetDiskSerialForDevNode(const std::string &devNodeIn) {
    const auto devNode = Utils::RemoveTrailingSlash(trim(devNodeIn));
    if (devNode.empty()) {
        return {};
    }
    std::string pkname;
    const std::string cmd_pk = simple_format("lsblk -ndo pkname '%'", devNode);
    if (Utils::SimpleSpawn(cmd_pk, pkname) != 0) {
        return {};
    }
    pkname = trim(pkname);
    const std::string parent = pkname.empty() ? devNode : simple_format("/dev/%", pkname);
    std::string serial;
    const std::string cmd_sn = simple_format("lsblk -dno SERIAL '%'", parent);
    if (Utils::SimpleSpawn(cmd_sn, serial) != 0) {
        return {};
    }
    return trim(serial);
}

inline bool physical_check(std::pair<std::string, std::string> drive_info, std::vector<std::string> device_ids) {
    auto serial = drive_info.first;
    auto mpoint = drive_info.second;
    auto cmd = simple_format(R"END(lsblk |awk 'NR==1{print $0" DEVICE-ID(S)"}NR>1{dev=$1;gsub("[^[:alnum:]]","",dev);printf $0"\t\t";system("find /dev/disk/by-id -lname \"*"dev"\" -printf \" %p\"");print "";}')END");
    std::string output;
    auto err = Utils::SimpleSpawn(cmd, output);
    if (err != 0) {
        alwaysLogAsError("Cannot get device id info", 0, {});
        //return true;
        return false;
    }

    std::stringstream ss;
    ss << output;
    std::string line;
    while (std::getline(ss, line)) {
        alwaysLogAsError(simple_format("line: %, mpoint: %", line, mpoint), 0, {});
        auto iter = std::find_if(device_ids.cbegin(), device_ids.cend(), [line](const auto &device_id) -> bool {
            return (line.find(device_id) != std::string::npos);
        });
        if ((line.find(mpoint) != std::string::npos) && (iter != device_ids.cend()) && (line.find(serial) != std::string::npos)) {
            return true;
        }
    }

    //return true;
    return false;
}

inline bool IsPhysicalDrive(std::pair<std::string, std::string> drive_info) {
    std::vector<std::string> accepted_devices{ "2303073480113", "2304060020004", "2304060020005", "0708975242BD1204", "1CC607940CF700003127", "MGU318W100078" };
    bool is_valid_serial = std::any_of(accepted_devices.begin(), accepted_devices.end(), [drive_info](const auto &ele) { return (drive_info.first == ele); });

    if (is_valid_serial) {
        return true;
    }
    if (drive_info.first.empty()) {
        //return true;
        return false;
    }

    std::vector<std::string> device_prefixs{ "usb-Kanguru_FlashTrust_", "usb-Lexar_1T_B_SSD_", "usb-KINGSTON_SNV2S1000G_", "usb-OPSWAT_MetaDefender_", "usb-Opswat_MetaDefender_" };
    std::vector<std::string> device_ids;
    for (const auto &ele : device_prefixs) {
        device_ids.push_back(ele + drive_info.first);
    }

    // std::string qemu_device_id_1 = "usb-QEMU_QEMU_HARDDISK_0700070893C546196645"; /* FD-2173: serial for qemu testing */
    // std::string qemu_device_id_2 = "usb-QEMU_QEMU_HARDDISK_MSFT30100111519043"; /* FD-2803: serial for qemu testing */
    // std::string qemu_device_id_3 = "usb-QEMU_QEMU_HARDDISK_070007000470D01C7457"; /* FD-3063: serial for qemu testing */
    std::vector<std::string> qemu_ids{ "usb-QEMU_QEMU_HARDDISK_0700070893C546196645", "usb-QEMU_QEMU_HARDDISK_MSFT30100111519043", "usb-QEMU_QEMU_HARDDISK_070007000470D01C7457", "ata-GAMER_L_TA1D0240A_1CC607940CF700003127" };
    device_ids.insert(device_ids.end(), qemu_ids.begin(), qemu_ids.end());
    return physical_check(drive_info, device_ids);
}

/* The derivation itself, kept OUT of the #ifdef so it is reachable from the test binary, which is
 * a release build. Compiling it costs nothing; only the CALL below is debug-only, so a release
 * binary still never produces a development serial. Pure function of its input: no filesystem, no
 * globals, same answer every time -- which is what "deterministic identity" has to mean. */
inline std::string DeveloperSerialFromMachineId(const std::string &machine_id) {
    std::string serial;
    for (const char c : machine_id) {
        if (serial.size() >= 24) {
            break;
        }
        if (std::isalnum(static_cast<unsigned char>(c))) {
            serial += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
    }
    /* An empty or unusable machine-id yields nothing rather than a bare "DEV" that every such
     * machine would share -- a shared identity is worse than none, because CM would see two
     * different devices as one. */
    return serial.empty() ? std::string{} : "DEV" + serial.substr(0, 21);
}

#ifdef MDD_DEBUG
/* FD-7592 -- A DETERMINISTIC DRIVE IDENTITY FOR DEVELOPMENT MACHINES.
 *
 * A development box has no MetaDefender Drive attached, so GetDriveSerialNumberAndMpoint() below
 * finds no device carrying the drive's three-partition layout and yields an empty serial. My OPSWAT
 * Central Management refuses enrollment outright when the `serial` header is empty:
 *
 *     PUT /mdd/integration/console/<deployment_id>/1/config   with an empty serial header
 *     -> 400 {"error":400002,"desc":"serial number must not empty"}
 *
 * measured against product.my.us.opswat.com on 2026-08-31. The identical request carrying any
 * non-empty serial returns 200. That one missing header is the whole reason development enrollment
 * failed: the deployment id (from mdklicense), the protocol probe, the URL and the credential are
 * all already correct on a development machine.
 *
 * /etc/machine-id is the source because it is stable across reboots, unique per machine, present on
 * every systemd Linux and needs no configuration -- so the identity is deterministic without
 * inventing a second mechanism to configure it. The `DEV` prefix keeps a development enrollment
 * recognisable in the CM console instead of looking like a manufactured drive.
 *
 * Compiled ONLY into debug builds. A release binary contains none of this. */
inline std::string DeveloperDriveSerial() {
    std::ifstream machine_id_file("/etc/machine-id");
    std::string machine_id;
    std::getline(machine_id_file, machine_id);
    return DeveloperSerialFromMachineId(machine_id);
}
#endif

/* FD-5317 -- QA automation hosts carry test disks whose serials CM expects on enrollment upload.
 * The list is compile-time QA contract, not runtime configuration; kept testable outside #ifdef. */
inline bool IsQaAutomationSerial(std::string_view serial) {
    constexpr std::array<std::string_view, 2> qa_machines{ "1CC607940CF700003127", "AMB8P00101010850H" };
    return std::find(qa_machines.begin(), qa_machines.end(), serial) != qa_machines.end();
}

#ifdef QA_BUILD
/* When the MDD three-partition layout is absent -- normal on QA automation boxes -- scan block
 * devices for the known QA disk serials so OCM enrollment can populate the `serial` header CM
 * rejects when empty (same 400002 contract as FD-7592). */
inline std::string QaAutomationDriveSerial() {
    const std::string cmd = "lsblk -o MOUNTPOINT,UUID,PTUUID,SERIAL -J";
    std::string output;
    if (Utils::SimpleSpawn(cmd, output) != 0) {
        return {};
    }

    std::string err;
    const auto parsed = json11::Json::parse(output, err);
    if (!err.empty()) {
        return {};
    }

    for (const auto &device : parsed["blockdevices"].array_items()) {
        const auto serial = device["serial"].string_value();
        if (IsQaAutomationSerial(serial)) {
            return serial;
        }
    }
    return {};
}
#endif

inline std::pair<std::string, std::string> GetDriveSerialNumberAndMpoint() {
    auto cmd = "lsblk -o name,size,fstype,label,model,serial,mountpoint -J";
    std::string output;
    int ret = Utils::SimpleSpawn(cmd, output);
    if (0 != ret) {
        alwaysLogAsError(simple_format("execute cmd: % failed, return value: %, output: %", cmd, std::to_string(ret), output), 0, {});
        return {};
    }

    std::string err;
    auto all_devices = json11::Json::parse(output, err);
    if (err.size() > 0) {
        alwaysLogAsError(simple_format("Cannot parse: % into json, err: %", output, err), 0, {});
        return {};
    }

    auto blockdevices = all_devices["blockdevices"].array_items();
    for (const auto &device : blockdevices) {
        auto children = device["children"].array_items();
        if (children.size() == 3) {
            std::string mpoint = children[0]["mountpoint"].string_value();
            if ((mpoint.find(mdd::DeviceLayout::Os()) == 0) || (mpoint.find(mdd::DeviceLayout::Efi()) == 0) || (mpoint.find(mdd::DeviceLayout::Data()) == 0)) {
                return { device["serial"].string_value(), mpoint };
            }
        }
    }

#ifdef MDD_DEBUG
    /* Reached only when no MetaDefender Drive is attached, which cannot happen on a real drive --
     * the loop above returns first. The MOUNTPOINT stays EMPTY on purpose: it is a real filesystem
     * path that callers use to build shell commands and read files, so inventing one would break
     * them, and every caller already copes with it being empty (GetCurrentDriveName() answers
     * "Developer Mode" from exactly this condition). Only the serial was ever missing. */
    if (auto developer_serial = DeveloperDriveSerial(); !developer_serial.empty()) {
        return { developer_serial, std::string{} };
    }
#elif defined(QA_BUILD)
    /* Reached when no MetaDefender Drive layout is mounted -- the QA automation case. Mountpoint
     * stays empty for the same reason as the MDD_DEBUG fallback above. */
    if (auto qa_serial = QaAutomationDriveSerial(); !qa_serial.empty()) {
        return { qa_serial, std::string{} };
    }
#endif

    return {};
}

inline std::string get_device_type() {
    std::optional<int32_t> total_space_in_mb = Utils::SafeStoi(Utils::GetTotalSpace(mdd::DeviceLayout::Os(), Utils::SizeUnit::Megabytes));
    if (!total_space_in_mb.has_value()) {
        alwaysLogAsError("Failed to get available space of /os in MB", 0, {});
        return "usb";
    }

    const bool spacious = (total_space_in_mb.value() > 64LL * 1024);
    if (spacious) {
        return "lcd";
    }
    return "usb";
}

//FD-3815 Get Current Drive Type for Fusion
inline std::string GetCurrentDriveNameFusion() {
    //"usb-Kanguru_FlashTrust_", "usb-Lexar_1T_B_SSD_", "usb-KINGSTON_SNV2S1000G_", "usb-OPSWAT_MetaDefender_", "usb-Opswat_MetaDefender_"
    std::vector<std::pair<std::string, std::string>> device_names = { { "Kanguru", "USB" },
        { "OPSWAT", "LCD" },
        { "Opswat", "LCD" },
        { "MD_Drive_with_Smart_Touch", "Phone" } };

    auto drive_serial_mountpoint = GetDriveSerialNumberAndMpoint();
    std::string cmd_drive_vendor;
    if (drive_serial_mountpoint.second != "") {
        cmd_drive_vendor = simple_format(R"END(udevadm info --query=all --name=$(lsblk -l -o NAME,MOUNTPOINT | grep % | sed 's/ .*//') | grep ID_SERIAL= | sed "s/.*=//")END",
                drive_serial_mountpoint.second);
    }

    std::string output;
    auto drive_vendor = SimpleSpawn(cmd_drive_vendor, output);
    for (const auto &device_name : device_names) {
        if (output.find(device_name.first) != std::string::npos) {
            return device_name.second;
        }
    }
    return "Unknown";
}

//FD-3799 Get Current Drive Type
inline std::string GetCurrentDriveName() {
    //"usb-Kanguru_FlashTrust_", "usb-Lexar_1T_B_SSD_", "usb-KINGSTON_SNV2S1000G_", "usb-OPSWAT_MetaDefender_", "usb-Opswat_MetaDefender_"
    std::vector<std::pair<std::string, std::string>> device_names = { { "Kanguru", "MetaDefender Drive USB" },
        { "OPSWAT", "MetaDefender Drive Digital Display" },
        { "Opswat", "MetaDefender Drive Digital Display" },
        { "MD_Drive_with_Smart_Touch", "MD Drive with Smart Touch" } };
    auto drive_serial_mountpoint = GetDriveSerialNumberAndMpoint();
    std::string cmd_drive_vendor;
    if (drive_serial_mountpoint.second != "") {
        cmd_drive_vendor = simple_format(R"END(udevadm info --query=all --name=$(lsblk -l -o NAME,MOUNTPOINT | grep % | sed 's/ .*//') | grep ID_SERIAL= | sed "s/.*=//")END",
                drive_serial_mountpoint.second);
    } else {
        return "Developer Mode";
    }

    std::string output;
    auto drive_vendor = SimpleSpawn(cmd_drive_vendor, output);
    for (const auto &device_name : device_names) {
        if (output.find(device_name.first) != std::string::npos) {
            return device_name.second;
        }
    }
    return "Unknown";
}

//FD-3799 Get Scan Type
inline std::string GetScanType(std::string scan_mode) {
    size_t position = scan_mode.find("Scan");
    if (position != std::string::npos) {
        scan_mode.insert(position, " "); //CustomScan -> Custom Scan
    }
    return scan_mode;
}

inline bool checkInternet() {
    try {
        boost::asio::io_service io_service;
        boost::asio::ip::tcp::resolver resolver(io_service);
        boost::asio::ip::tcp::resolver::query query("www.google.com", "80");
        boost::asio::ip::tcp::resolver::iterator it = resolver.resolve(query);
        return true;
    } catch (...) {
        return false;
    }
}

// Function to encode Base64
inline std::string base64_encode_1(const unsigned char *data, size_t len) {
    static const char b64_table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string encoded;
    unsigned int val = 0;
    int valb = -6;

    for (size_t i = 0; i < len; i++) {
        val = (val << 8) + data[i];
        valb += 8;
        while (valb >= 0) {
            encoded.push_back(b64_table[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }

    if (valb > -6)
        encoded.push_back(b64_table[((val << 8) >> (valb + 8)) & 0x3F]);

    return encoded;
}

// Function to generate HMAC-SHA512
inline std::string hmac_sha512(const std::string &key, const std::string &data) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;

    HMAC(EVP_sha512(), key.c_str(), key.length(), (unsigned char *)data.c_str(), data.length(), digest, &digest_len);
    return base64_encode_1(digest, digest_len);
}

// Function to generate JWT
inline std::string generate_jwt_token(const std::string &secret_key, int expire_minutes) {
    // JWT Header
    std::string header = R"({"alg":"HS512","typ":"JWT"})";
    std::string header_b64 = base64_encode_1(reinterpret_cast<const unsigned char *>(header.c_str()), header.length());

    // JWT Payload
    std::time_t now = std::time(nullptr);
    std::time_t exp = now + (expire_minutes * 60);
    std::string payload = R"({"exp":)" + std::to_string(exp) + R"(})";
    std::string payload_b64 = base64_encode_1(reinterpret_cast<const unsigned char *>(payload.c_str()), payload.length());

    // Signature
    std::string message = header_b64 + "." + payload_b64;
    std::string signature_b64 = hmac_sha512(secret_key, message);

    // Final Token
    return message + "." + signature_b64;
}

inline std::string format_utc_time_from_seconds(int64_t start_time) {
    // Convert seconds since epoch to time_point
    std::chrono::system_clock::time_point tp = std::chrono::system_clock::time_point(
            std::chrono::seconds(start_time));

    // Convert to time_t for tm conversion
    std::time_t time_t_start = std::chrono::system_clock::to_time_t(tp);

    // Convert to milliseconds (assuming zero fractional seconds for simplicity)
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()) % 1000;

    // Convert to tm struct in UTC
    std::tm tm_utc;
    ::gmtime_r(&time_t_start, &tm_utc);

    // Format the time into a string
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%S") << '.'
        << std::setw(3) << std::setfill('0') << ms.count() << 'Z';

    return oss.str();
}

static bool IsMobileId() {
    auto cmd = "mmcli -m 0";
    std::string output;
    auto ret = Utils::SimpleSpawn(cmd, output);
    json11::Json::object tmp_log{ { "cmd", cmd }, { "output", output }, { "ret", ret } };
    if (ret == 0) {
        std::stringstream ss;
        ss << output;
        std::string line;
        std::getline(ss, line);
        tmp_log.insert({ "id", line });
        return ((line == "de5cdd4db8") || (line == "d617753fba"));
    }
    alwaysLogAsInfo("[IsMobileId]", 0, tmp_log);
    return false;
}

inline int GetStringFromCtime(time_t &inTime, std::string &outString) {
    // Buffers to hold the formatted time strings
    char buf[26]; // ctime_r requires at least 26 bytes

    if (ctime_r(&inTime, buf) != nullptr) {
        // Remove trailing newline from ctime_s output
        buf[strcspn(buf, "\n")] = '\0';

        // Store as std::string
        outString = std::string(buf);
        return 0; // Success
    } else {
        // Handle error
        std::cerr << "Failed to convert time using ctime_r\n";
        return -1; // Error
    }
}

template <typename IntType = uint16_t>
struct Version {
    static_assert(std::is_integral_v<IntType>, "Version::IntType must be a integral type");
    IntType major = 0;
    IntType minor = 0;
    IntType patch = 0;
    IntType build = 0;
    Version() noexcept = default;
    Version(IntType maj, IntType min, IntType pat, IntType bul = 0) noexcept
            :
            major(maj), minor(min), patch(pat), build(bul) {}
    Version(std::initializer_list<IntType> ilist) noexcept
            :
            Version(
                    ilist.size() > 0 ? *ilist.begin() : IntType(0),
                    ilist.size() > 1 ? *(ilist.begin() + 1) : IntType(0),
                    ilist.size() > 2 ? *(ilist.begin() + 2) : IntType(0),
                    ilist.size() > 3 ? *(ilist.begin() + 3) : IntType(0)) {
        if (ilist.size() < 3 || ilist.size() > 4) {
            major = minor = patch = build = 0;
        }
    }
    explicit Version(std::string_view str_v) noexcept {
        if (!parse(str_v)) {
            alwaysLogAsError("Invalid version string", 0, str_v.data());
            major = minor = patch = build = 0;
        }
    }

private:
    [[nodiscard]] bool parse(std::string_view str_v) noexcept {
        std::vector<std::string_view> parts{};
        split_sv(str_v, '.', parts);
        if (parts.size() < 3 || parts.size() > 4)
            return false;
        auto ok = [](std::from_chars_result r) noexcept { return r.ec == std::errc{}; };
        return ok(std::from_chars(parts[0].data(), parts[0].data() + parts[0].size(), major)) &&
                ok(std::from_chars(parts[1].data(), parts[1].data() + parts[1].size(), minor)) &&
                ok(std::from_chars(parts[2].data(), parts[2].data() + parts[2].size(), patch)) &&
                (parts.size() == 3 || ok(std::from_chars(parts[3].data(), parts[3].data() + parts[3].size(), build)));
    }

    void split_sv(
            std::string_view str_v,
            char delim,
            std::vector<std::string_view> &out) const noexcept {
        out = {};
        std::size_t pos = 0;

        while (out.size() <= 4 && pos < str_v.size()) {
            std::size_t next = str_v.find(delim, pos);
            if (next == std::string_view::npos) {
                out.emplace_back(str_v.substr(pos));
                break;
            }
            out.emplace_back(str_v.substr(pos, next - pos));
            pos = next + 1;
        }
    }

    // Comparison operators (hidden friends) - support cross-type comparisons
    template <typename OtherIntType>
    [[nodiscard]] friend bool operator==(const Version &lhs, const Version<OtherIntType> &rhs) noexcept {
        return lhs.major == rhs.major && lhs.minor == rhs.minor &&
                lhs.patch == rhs.patch && lhs.build == rhs.build;
    }

    template <typename OtherIntType>
    [[nodiscard]] friend bool operator!=(const Version &lhs, const Version<OtherIntType> &rhs) noexcept {
        return !(lhs == rhs);
    }

    template <typename OtherIntType>
    [[nodiscard]] friend bool operator<(const Version &lhs, const Version<OtherIntType> &rhs) noexcept {
        if (lhs.major != rhs.major)
            return lhs.major < rhs.major;
        if (lhs.minor != rhs.minor)
            return lhs.minor < rhs.minor;
        if (lhs.patch != rhs.patch)
            return lhs.patch < rhs.patch;
        return lhs.build < rhs.build;
    }

    template <typename OtherIntType>
    [[nodiscard]] friend bool operator<=(const Version &lhs, const Version<OtherIntType> &rhs) noexcept {
        return lhs < rhs || lhs == rhs;
    }

    template <typename OtherIntType>
    [[nodiscard]] friend bool operator>(const Version &lhs, const Version<OtherIntType> &rhs) noexcept {
        return rhs < lhs;
    }

    template <typename OtherIntType>
    [[nodiscard]] friend bool operator>=(const Version &lhs, const Version<OtherIntType> &rhs) noexcept {
        return lhs > rhs || lhs == rhs;
    }
};

namespace CertificateHandle {
enum class Type {
    UNKNOWN,
    NO_CERT,
    SELF_SIGNED,
    CA_SIGNED
};

inline std::string toString(Type type) {
    switch (type) {
        case Type::UNKNOWN:
            return "unknown";
        case Type::NO_CERT:
            return "no certificate";
        case Type::SELF_SIGNED:
            return "self signed cert";
        case Type::CA_SIGNED:
            return "ca cert";
        default:
            return "not valid value";
    }
    return "not valid value";
}

// Replicates the shell-derived cert filename used by CheckRemoteServerCert:
//   hostport=$(echo URL | sed -E 's|^https?://||' | cut -d/ -f1)
//   host=$(echo hostport | sed -E 's/:.*$//')           # strip first ':' to end
//   port=$(echo hostport | grep -oE ':[0-9]+$' | cut -c2-)  # digits at end only
//   port=${port:-443}
//   printf cert-${host}_${port}.cert
// We intentionally mirror the shell's quirks (incl. IPv6/userinfo edge cases)
// so the computed path lines up with the file get-certificate.sh actually
// writes; otherwise old/new hash compare keys off the wrong filename.
inline std::string BuildCertFileName(const std::string &url) {
    std::string s = url;
    auto scheme = s.find("://");
    if (scheme != std::string::npos) {
        s = s.substr(scheme + 3);
    }
    auto slash = s.find('/');
    if (slash != std::string::npos) {
        s = s.substr(0, slash);
    }
    // host = substring up to the FIRST ':' (matches `sed 's/:.*$//'`)
    auto first_colon = s.find(':');
    std::string host = (first_colon == std::string::npos) ? s : s.substr(0, first_colon);
    // port = trailing ':<digits>' if present (matches `grep -oE ':[0-9]+$'`)
    std::string port;
    if (!s.empty()) {
        std::size_t i = s.size();
        while (i > 0 && std::isdigit(static_cast<unsigned char>(s[i - 1]))) {
            --i;
        }
        if (i < s.size() && i > 0 && s[i - 1] == ':') {
            port = s.substr(i);
        }
    }
    if (port.empty()) {
        port = "443";
    }
    return "cert-" + host + "_" + port + ".cert";
}

inline std::string GetCertFilePath(const std::string &url) {
    return mdd::DeviceLayout::Data("certificates/") + BuildCertFileName(url);
}

inline std::vector<X509 *> load_cert_chain(const std::string &filepath) {
    std::vector<X509 *> chain;
    FILE *fp = fopen(filepath.c_str(), "r");
    if (!fp)
        return chain;

    while (true) {
        X509 *cert = PEM_read_X509(fp, nullptr, nullptr, nullptr);
        if (!cert)
            break;
        chain.push_back(cert);
    }
    fclose(fp);
    return chain;
}

inline std::string cert_name_to_string(X509_NAME *name) {
    if (name == nullptr) {
        return "";
    }
    BIO *bio = BIO_new(BIO_s_mem());
    if (bio == nullptr) {
        return "";
    }
    X509_NAME_print_ex(bio, name, 0, XN_FLAG_ONELINE);
    char *data = nullptr;
    auto len = BIO_get_mem_data(bio, &data);
    std::string out(data, (len > 0) ? static_cast<std::size_t>(len) : 0);
    BIO_free(bio);
    return out;
}

// Answers "is this certificate self-signed", i.e. Issuer == Subject and the
// signature verifies against the certificate's own public key.
//
// Do NOT use X509_check_issued(cert, cert) here. That is a chain-building
// primitive answering "may this cert act as the issuer of that cert", so it
// additionally requires the issuer's Key Usage to include keyCertSign. A
// self-signed cert used purely as a leaf/server cert (CA:FALSE) correctly
// omits keyCertSign per CA/Browser Forum and NIST guidance, and so returns
// X509_V_ERR_KEYUSAGE_NO_CERTSIGN (32) even though Issuer == Subject. That
// made CheckRemoteServerCert classify such certs as UNKNOWN instead of
// SELF_SIGNED, which skipped the confirm-trust flow in OCM enrollment and
// failed later with an opaque "curl code: 60" (FD-7328).
//
// The X509_verify() step also rejects a merely self-*issued* cert (Issuer ==
// Subject but signed by some other key), which X509_check_issued() and
// OpenSSL's own EXFLAG_SS both accept.
inline bool is_self_signed(X509 *cert) {
    if (cert == nullptr) {
        return false;
    }
    if (X509_NAME_cmp(X509_get_subject_name(cert), X509_get_issuer_name(cert)) != 0) {
        return false;
    }
    EVP_PKEY *pubkey = X509_get0_pubkey(cert); // borrowed reference, must not be freed
    if (pubkey == nullptr) {
        ERR_clear_error();
        return false;
    }
    if (X509_verify(cert, pubkey) == 1) {
        return true;
    }
    // Self-issued but not self-signed, or a signature algorithm we cannot
    // verify. Clear the queue so this does not resurface as a bogus error on
    // an unrelated OpenSSL/curl call later on this thread.
    ERR_clear_error();
    alwaysLogAsInfo("[is_self_signed] Issuer == Subject but signature does not verify against the certificate's own key", 0, {});
    return false;
}

inline bool is_cert_trusted(X509 *cert) {
    X509_STORE *store = X509_STORE_new();
    X509_STORE_load_locations(store, "/etc/ssl/certs/ca-certificates.crt", nullptr);
    X509_STORE_set_default_paths(store);

    X509_STORE_CTX *ctx = X509_STORE_CTX_new();
    X509_STORE_CTX_init(ctx, store, cert, nullptr);

    int ret = X509_verify_cert(ctx);

    X509_STORE_CTX_free(ctx);
    X509_STORE_free(store);

    return ret == 1;
}
inline int cleanup_cert(const std::string &server_name_with_port) {
    if (server_name_with_port.empty()) {
        alwaysLogAsError("[cleanup_cert] server_name_without_port empty", 0, {});
        return 1;
    }
    namespace fs = std::filesystem;
    const std::string cert_dir = mdd::DeviceLayout::Data("certificates");
    std::error_code ec;
    if (!fs::exists(fs::path(cert_dir), ec)) {
        alwaysLogAsInfo("[cleanup_cert] /data/certificates does not exists", 0, ec.message());
        return 1;
    }
    try {
        for (const auto &entry : fs::directory_iterator(cert_dir)) {
            if (entry.path().string().find(server_name_with_port) != std::string::npos) {
                alwaysLogAsInfo("[cleanup_cert] Removing", 0, entry.path().string());
                fs::remove(entry.path());
            }
        }
    } catch (const fs::filesystem_error &e) {
        alwaysLogAsError("[cleanup_cert] Filesystem error", 0, e.what());
        return 1;
    } catch (const std::exception &e) {
        alwaysLogAsError("[cleanup_cert] Other error", 0, e.what());
        return 1;
    }

    return 0;
}
inline Type CheckRemoteServerCert(std::string serverName) {
    // FD-7754: the URL comes straight from a WebSocket payload and is about to be
    // interpolated into shell commands. Refuse anything that is not shaped like a
    // server URL before spawning anything, and quote what is left.
    if (!Utils::IsShellSafeUrlText(serverName)) {
        alwaysLogAsError("[CheckRemoteServerCert] rejected malformed server URL", 0, (json11::Json::object{ { "url", serverName } }));
        return Type::UNKNOWN;
    }
    {
        // host[:port] of the URL, for the log line only (this used to run a printf | sed pipeline).
        // Scheme-less Vault URLs pass IsShellSafeUrlText, so "://" may be absent.
        const auto scheme_end = serverName.find("://");
        auto server_name_with_port = (scheme_end == std::string::npos) ? serverName : serverName.substr(scheme_end + 3);
        server_name_with_port = server_name_with_port.substr(0, server_name_with_port.find('/'));
        alwaysLogAsInfo("[CheckRemoteServerCert] get server_name_with_port", 0, (json11::Json::object{ { "output", server_name_with_port } }));
    }

    auto retval = Type::NO_CERT;
    std::string output;
    const auto quoted_server = Utils::ShellQuote(serverName);
#if MDD_DEBUG
    auto cmd = simple_format("timeout -k 10s 30s ../../scripts/prod-scripts/get-certificate.sh % %", quoted_server, mdd::DeviceLayout::Data("certificates"));
#else
    auto cmd = simple_format("timeout -k 10s 30s % % %", mdd::DeviceLayout::Scripts("get-certificate.sh"), quoted_server, mdd::DeviceLayout::Data("certificates"));
#endif
    auto ret = Utils::SimpleSpawn(cmd, output);
    if (output.find("no peer certificate available") != std::string::npos) {
        return Type::NO_CERT;
    }
    if (ret != 0 || output.find("subject") == std::string::npos || output.find("issuer") == std::string::npos) {
        alwaysLogAsError(simple_format("[CheckRemoteServerCert] Failed to execute script get-certificate.sh, command: %, output: %", cmd, output), 0, {});
        return Type::UNKNOWN;
    }
    // auto subjectIter = output.find("subject=") + std::string("subject=").size();
    // auto issuerIter = output.find("issuer=") + std::string("issuer=").size();
    // auto subject = output.substr(subjectIter, output.find("\n", subjectIter) - subjectIter);
    // auto issuer = output.substr(issuerIter, output.find("\n", issuerIter) - issuerIter);
    // return subject == issuer ? Type::SELF_SIGNED : Type::CA_SIGNED;
    // FD-7754: derive the certificate file name in C++ (BuildCertFileName mirrors the
    // naming get-certificate.sh uses) instead of echoing the URL through a shell.
    const std::string cert_file_name = BuildCertFileName(serverName);
    alwaysLogAsInfo("[CheckRemoteServerCert] get cert_file_name", 0, (json11::Json::object{ { "output", cert_file_name } }));

    auto cert_path = mdd::DeviceLayout::Data("certificates/" + cert_file_name);
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::path(cert_path), ec)) {
        alwaysLogAsError(simple_format("[CheckRemoteServerCert] cert file not exists: %", cert_path), 0, ec.message());
        return Type::UNKNOWN;
    }

    auto chain = load_cert_chain(cert_path);
    if (chain.empty()) {
        alwaysLogAsError("[CheckRemoteServerCert] Failed to load certificate chain.", 0, {});
        return Type::UNKNOWN;
    }

    if (chain.size() == 1) {
        if (is_self_signed(chain[0])) {
            alwaysLogAsInfo("[CheckRemoteServerCert] Single self-signed certificate (root or internal).", 0, {});
            retval = Type::SELF_SIGNED;
        } else {
            // Not self-signed and no issuer was presented, so we have nothing to
            // anchor trust on. Log Subject/Issuer rather than guessing at the
            // cause: the old "probably broken or intermediate only" wording sent
            // FD-7328 debugging down the wrong path for a cert that was in fact
            // perfectly valid and self-signed.
            json11::Json::object cert_names{
                { "subject", cert_name_to_string(X509_get_subject_name(chain[0])) },
                { "issuer", cert_name_to_string(X509_get_issuer_name(chain[0])) }
            };
            alwaysLogAsInfo("[CheckRemoteServerCert] Single certificate that is neither self-signed nor accompanied by its issuer; cannot establish trust.", 0, cert_names);
            retval = Type::UNKNOWN;
        }
    } else {
        X509 *root = chain.back();
        if (is_self_signed(root)) {
            if (is_cert_trusted(root)) {
                alwaysLogAsInfo("[CheckRemoteServerCert] Commercial CA-signed certificate chain (trusted root).", 0, {});
                retval = Type::CA_SIGNED;
            } else {
                alwaysLogAsInfo("[CheckRemoteServerCert] Self-signed chain (untrusted root).", 0, {});
                retval = Type::SELF_SIGNED;
            }
        } else {
            alwaysLogAsInfo("[CheckRemoteServerCert] Certificate chain ends in intermediate or unknown root.", 0, {});
            retval = Type::UNKNOWN;
        }
    }

    for (X509 *cert : chain) {
        X509_free(cert);
    }

    return retval;
}

inline json11::Json GetRemoteServerCert(std::string serverName) {
    if (!Utils::IsShellSafeUrlText(serverName)) { // FD-7754
        alwaysLogAsError("[GetRemoteServerCert] rejected malformed server URL", 0, (json11::Json::object{ { "url", serverName } }));
        return {};
    }
    auto cmd = simple_format(R"END(% % --json)END", mdd::DeviceLayout::Scripts("url-to-cert.sh"), Utils::ShellQuote(serverName));
    std::string output;
    auto ret = Utils::SimpleSpawn(cmd, output);
    json11::Json::object tmp_log{ { "cmd", cmd }, { "output", output }, { "ret", ret } };
    alwaysLogAsInfo("[GetRemoteServerCert] get json cert info", 0, tmp_log);
    if (ret == 0) {
        std::string err;
        auto cert_json = json11::Json::parse(output, err);
        if (err.empty()) {
            return cert_json;
        } else {
            alwaysLogAsError(simple_format("[GetRemoteServerCert] Failed to parse certificate JSON, err: %", err), 0, {});
            return {};
        }
    } else {
        alwaysLogAsError(simple_format("[GetRemoteServerCert] Failed to execute script url-to-cert.sh, command: %, output: %", cmd, output), 0, {});
        return {};
    }
}
} //namespace CertificateHandle
inline std::string PostAppendSpaces(std::string val, int total_width) {
    auto final_val = val;
    auto val_size = static_cast<int>(val.size());
    auto diff = total_width - val_size;
    if (diff > 0) {
        final_val += std::string(diff, ' ');
    }
    return final_val;
}

inline std::string ReplaceBackSplash(const std::string &path) {
    if (path.empty()) {
        return path;
    }
    alwaysLogAsInfo(simple_format("before RemoveBackSplash: %", path), 0, {});
    auto vector = split(path, '\\');
    std::string ret_val;
    for (auto e : vector) {
        ret_val += e + "/";
    }
    alwaysLogAsInfo(simple_format("after RemoveBackSplash: %", ret_val), 0, {});
    return ret_val;
}

/* FD-7831: report whether the data actually reached the platter. Both of these used to
 * return void and, when open() failed, did nothing at all -- no fsync and no log -- so a
 * caller staging a temp file could not tell "flushed" from "never opened it" and published
 * the rename anyway. /data is NTFS-over-FUSE on a device users physically unplug, which is
 * exactly where that open() fails, and the file it leaves half-written is the one holding
 * the Central Management enrollment. */
inline bool sync_file(const std::string &filepath) {
    int fd = open(filepath.c_str(), O_RDONLY);
    if (fd == -1) {
        alwaysLogAsError(simple_format("Failed to open % to fsync it", filepath), errno, {});
        return false;
    }
    const bool synced = fsync(fd) != -1;
    if (!synced) {
        alwaysLogAsError(simple_format("Failed to fsync %", filepath), errno, {});
    }
    close(fd);
    return synced;
}

inline bool sync_dir(const std::string &dirpath) {
    // fsync the containing directory to persist the unlink
    int dfd = open(dirpath.c_str(), O_DIRECTORY | O_RDONLY);
    if (dfd == -1) {
        alwaysLogAsError(simple_format("Failed to open directory % to fsync it", dirpath), errno, {});
        return false;
    }
    const bool synced = fsync(dfd) != -1;
    if (!synced) {
        alwaysLogAsError("Failed to fsync", errno, dirpath);
    }
    close(dfd);
    return synced;
}

/* FD-7831 / FD-7929: replace `path` with `content` so that a power cut or an unplug leaves either the
 * old file or the new one, never a truncated or NUL-filled one. Stages to a sibling temp file,
 * fsyncs it, renames it into place (atomic within the directory), then fsyncs the directory so the
 * rename itself survives. Every step is checked and logged; on failure the temp file is removed
 * and the previous file is left untouched.
 *
 * Returns true once the new content is visible under `path`. A directory fsync that fails after
 * the rename still returns true -- there is nothing left to roll back -- but is logged, because the
 * rename's durability is then in doubt. */
inline bool WriteFileDurably(const std::string &path, const std::string &content,
        std::optional<std::filesystem::perms> mode = std::nullopt) {
    const std::filesystem::path target{ path };
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec) {
        alwaysLogAsError("Failed to create directory " + target.parent_path().string(), 0, ec.message());
        return false;
    }

    const std::string staged = path + ".tmp";
    const auto discard_staged = [&staged]() {
        std::error_code remove_ec;
        std::filesystem::remove(staged, remove_ec);
    };
    {
        std::ofstream stream(staged, std::ofstream::trunc | std::ofstream::out);
        if (!stream.is_open()) {
            alwaysLogAsError("Failed to open temporary file " + staged, 0, {});
            return false;
        }
        stream << content;
        stream.flush();
        if (!stream.good()) {
            alwaysLogAsError("Failed to write " + staged, 0, {});
            stream.close();
            discard_staged();
            return false;
        }
    }
    /* The mode is set on the staged file, before it is published, so the file never exists under
     * `path` with looser permissions than asked for. */
    if (mode.has_value()) {
        std::filesystem::permissions(staged, *mode, std::filesystem::perm_options::replace, ec);
        if (ec) {
            alwaysLogAsError("Failed to set permissions on " + staged, 0, ec.message());
            discard_staged();
            return false;
        }
    }
    /* An unflushed temp file must not be published: renaming it into place would report success
     * and then lose the content to the next power cut. */
    if (!sync_file(staged)) {
        alwaysLogAsError("Refusing to publish a file that is not on disk yet", 0, staged);
        discard_staged();
        return false;
    }
    std::filesystem::rename(staged, path, ec);
    if (ec) {
        alwaysLogAsError("Failed to publish " + path, 0, ec.message());
        discard_staged();
        return false;
    }
    if (!sync_dir(target.parent_path().string())) {
        alwaysLogAsError("Published, but the directory entry may not survive a power cut", 0, path);
    }
    return true;
}

inline void copy_and_rename(const std::string &src, const std::string &tmp_dst, const std::string &final_dst) {
    std::error_code ec;
    alwaysLogAsInfo(simple_format("[copy_and_rename] copy to %", tmp_dst), 0, {});
    std::filesystem::copy_file(src, tmp_dst, std::filesystem::copy_options::overwrite_existing, ec);
    alwaysLogAsInfo(simple_format("[copy_and_rename] copy to % done", tmp_dst), 0, ec.message());

    sync_file(tmp_dst);

    std::error_code ec2;
    alwaysLogAsInfo(simple_format("[copy_and_rename] rename % to %", tmp_dst, final_dst), 0, {});
    std::filesystem::rename(tmp_dst, final_dst, ec2);
    alwaysLogAsInfo(simple_format("[copy_and_rename] rename % to % done", tmp_dst, final_dst), 0, ec2.message());
    sync_file(final_dst);
    auto parent_path = std::filesystem::path(final_dst).parent_path().string();
    sync_dir(parent_path);
};

inline void CopyConfigurationAndSettings() {
    copy_and_rename(mdd::DeviceLayout::Data("configuration/configuration.json"), mdd::DeviceLayout::Efi("configuration_tmp.json"), mdd::DeviceLayout::Efi("configuration.json"));
    copy_and_rename(mdd::DeviceLayout::Data("settings/settings.json"), mdd::DeviceLayout::Efi("settings_tmp.json"), mdd::DeviceLayout::Efi("settings.json"));
}

namespace License {
enum class LicenseType {
    Community = 1,
    Business,
    Professional,
    Enterprise,
    Advanced,
    Premium,
    Unknown = -1
};

inline std::unordered_map<LicenseType, std::string> HumanNames() { return {
    { LicenseType::Advanced, "MetaDefender Drive - Advanced" },
    { LicenseType::Business, "MetaDefender Drive - Business" },
    { LicenseType::Community, "MetaDefender Drive - Community" },
    { LicenseType::Enterprise, "MetaDefender Drive - Enterprise" },
    { LicenseType::Professional, "MetaDefender Drive - Professional" },
    { LicenseType::Premium, "MetaDefender Drive - Premium" },
    { LicenseType::Unknown, "MetaDefender Drive" }
}; }

inline std::unordered_map<std::string, LicenseType> TypeComparator() { return {
    { "ADV", LicenseType::Advanced },
    { "BUS", LicenseType::Business },
    { "COM", LicenseType::Community },
    { "ENT", LicenseType::Enterprise },
    { "PRO", LicenseType::Professional },
    { "PRE", LicenseType::Premium }
}; }

inline std::string SkuPrefix() { return "MD-DRIVE-"; }
inline std::string UserLocation() { return mdd::DeviceLayout::Data("license/license.yml"); }

inline json11::Json::object ReadLicenseFile(std::string licensePath) // empty on failure
{
    // Open license file
    // Parse yaml
    // Retrieve keys
    // Return object with keys

    using namespace std;

    if (!FileExists(licensePath)) {
        logError("Cannot open license.yml to retrieve md.com keys.", errno);
        return {};
    }

    ifstream in(licensePath);
    if (!in.good()) {
        logError("Cannot open license.yml to retrieve md.com keys.", errno);
        return {};
    }

    return ParseYaml(in);
}

inline json11::Json::object ExtractLicenses(json11::Json::object doc) {
    if (!doc["mdd_com"].is_string()) { // validate values exist
        logWrite(LogLevel::error, 0, "No key or not string within license.yml for mdd_com", doc);
        return {};
    }

    if (!doc["mdd_com_sample"].is_string()) {
        logWrite(LogLevel::error, 0, "No key or not string within license.yml for mdd_com_sample", doc);
        return {};
    }

    return json11::Json::object{
        { "mdd_com", doc["mdd_com"].string_value() },
        { "mdd_com_sample", doc["mdd_com_sample"].string_value() }
    };
}

inline json11::Json::object GetLicenses() { return ExtractLicenses(ReadLicenseFile(UserLocation())); }

inline json11::Json::object ExtractProductId(json11::Json::object doc) {
    if (!doc["product_id"].is_string()) { // validate values exist
        logWrite(LogLevel::error, 0, "No key or not string within license.yml for mdd_com", doc);
        return {};
    }

    auto product_id = doc["product_id"].string_value();
    bool valid = product_id.rfind(SkuPrefix(), 0) == 0;
    if (!valid) {
        logWrite(LogLevel::info, 0, "license is not valid for mdd", doc);
    }

    return json11::Json::object{
        { "product_id", product_id },
        { "valid_for_mdd", valid }
    };
}

inline LicenseType GetProductType() {
    auto doc = ExtractProductId(ReadLicenseFile(UserLocation()));
    if (!doc["valid_for_mdd"].bool_value()) {
        return LicenseType::Unknown;
    }

    // product_id: MSCL-MDD-ADVx or product_id: MSCL-MDD-ADV-X
    auto code = doc["product_id"].string_value().substr(SkuPrefix().length(), 3);
    auto compare = TypeComparator();
    return compare[code];
}
inline std::string GetProductTypeString() {
    auto doc = ExtractProductId(ReadLicenseFile(UserLocation()));
    if (!doc["valid_for_mdd"].bool_value()) {
        return "";
    }

    // product_id: MSCL-MDD-ADVx or product_id: MSCL-MDD-ADV-X
    auto code = doc["product_id"].string_value().substr(SkuPrefix().length(), 3);
    return code;
}

inline LicenseType GetProductTypeByCoreReq() {
    auto licenseInfo = RetrieveLicenseInfo(RetrieveAPIKey());
    auto productId = licenseInfo["product_id"].string_value();
    if (productId.empty()) {
        return LicenseType::Unknown;
    }
    auto code = productId.substr(SkuPrefix().length(), 3);
    auto compare = TypeComparator();
    return compare[code];
}

inline bool LicenseContainsCOO() {
    // user can mutate data in license.yml, so we need to get license info from core to get the correct license type
    constexpr std::array<LicenseType, 3> cooLicenseType = { LicenseType::Advanced, LicenseType::Enterprise, LicenseType::Professional };
    auto productType = GetProductType();
    auto productTypeCoreReq = GetProductTypeByCoreReq();
    return (std::count(cooLicenseType.begin(), cooLicenseType.end(), productType) || std::count(cooLicenseType.begin(), cooLicenseType.end(), productTypeCoreReq));
}
} //namespace License

//FD-3913 Get Location of Scan
inline json11::Json GetScanLocation() {
    std::string cmd = R"END(curl -s -H "Accept: application/json" http://ip-api.com/json)END";
    std::string output;
    Utils::SimpleSpawn(cmd, output);
    alwaysLogAsInfo(simple_format("Curl Get Location of Scan cmd: %, output: %", cmd, output), 0, {});
    std::string err;
    auto parsedLocation = json11::Json::parse(output, err);
    if (!err.empty()) {
        return json11::Json(json11::Json::object{}); //Cannot get location
    }
    return parsedLocation;
}

// return {matched name, file type}
inline std::pair<std::string, std::filesystem::file_type> FileExists(std::string dir, std::string file, bool ignoreCase) {
    namespace fs = std::filesystem;
    std::error_code err;

    std::pair<std::string, std::filesystem::file_type> result = { "", std::filesystem::file_type::not_found };
    if (!ignoreCase) {
        if (fs::exists(dir + "/" + file, err)) {
            result.first = file;
            result.second = fs::status(dir + "/" + file, err).type();
        }
    } else {
        std::transform(file.begin(), file.end(), file.begin(), ::tolower);
        for (const auto &entry : fs::directory_iterator(dir, err)) {
            auto filename = entry.path().filename().string();
            std::transform(filename.begin(), filename.end(), filename.begin(), ::tolower);
            if (filename == file) {
                result.first = entry.path().filename().string();
                result.second = entry.status(err).type();
                break;
            }
        }
    }
    return result;
}

// eg: search in base directory "/media/Disk1" for "windows/*/system32/config/*"
inline strings SearchFile(std::string baseDir, std::string file, bool ignoreCase) {
    namespace fs = std::filesystem;
    std::error_code err;

    if (!fs::exists(baseDir, err) || !fs::is_directory(baseDir, err)) {
        alwaysLogAsInfo("base directory not exists", 0, (json11::Json::object{ { "baseDir", baseDir }, { "error", err.message() } }));
        return {};
    }

    strings files;

    fs::path path(file);
    bool isFile = (path.filename() == path.string());
    if (isFile) {
        if (file == "*") {
            for (const auto &entry : fs::directory_iterator(baseDir, err)) {
                if (entry.is_regular_file()) {
                    files.push_back(entry.path().string());
                }
            }
        } else {
            auto [name, type] = FileExists(baseDir, file, ignoreCase);
            if (type == std::filesystem::file_type::regular) {
                files.push_back(baseDir + "/" + name);
            }
        }
    } else {
        strings subDirs;

        auto it = path.begin();
        auto rootDir = it->string();

        std::string remainPath;
        for (it++; it != path.end(); it++) {
            if (!remainPath.empty())
                remainPath += "/";
            remainPath += it->string();
        }

        if (rootDir == "*") {
            for (const auto &entry : fs::directory_iterator(baseDir, err)) {
                if (entry.is_directory()) {
                    subDirs.push_back(entry.path().string());
                }
            }
        } else {
            if (baseDir.back() != '/')
                baseDir += "/";
            auto [name, type] = FileExists(baseDir, rootDir, ignoreCase);
            if (type == std::filesystem::file_type::directory) {
                subDirs.push_back(baseDir + name);
            }
        }

        for (const auto &subDir : subDirs) {
            auto filesInSubDir = SearchFile(subDir, remainPath, ignoreCase);
            files.insert(files.end(), filesInSubDir.begin(), filesInSubDir.end());
        }
    }

    return files;
}

inline bool ForceCopyFile(const std::string src, const std::string dst) {
    alwaysLogAsInfo("force copy file", 0, src + " to " + dst);
    namespace fs = std::filesystem;
    std::error_code err;
    if (!fs::exists(src, err)) {
        alwaysLogAsInfo("Source does not exist", 0, err.message());
        return false;
    }

    if (fs::path(dst).has_parent_path()) {
        fs::create_directories(fs::path(dst).parent_path(), err);
        if (err) {
            alwaysLogAsInfo("create parent directory failed", 0, err.message());
            return false;
        }
    }

    auto ret = fs::copy_file(src, dst, fs::copy_options::overwrite_existing, err);
    if (err) {
        alwaysLogAsInfo("copy file failed", 0, err.message());
        return false;
    }

    return ret;
}

// Copy src to dst in 4-MB chunks, calling onChunk(bytesJustWritten) after each
// write. Caller uses this to update byte-level progress counters so the UI
// progress bar advances smoothly even when individual files are hundreds of MB.
// Falls back to fs::copy_file for files ≤ 4 MB (avoids open/read/write overhead).
// Returns true on success. Creates parent directories automatically.
inline bool CopyFileChunked(
        const std::string &src,
        const std::string &dst,
        const std::function<void(int64_t)> &onChunk = {},
        const std::function<bool()> &shouldCancel = {}) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(src, ec))
        return false;
    if (fs::path(dst).has_parent_path()) {
        fs::create_directories(fs::path(dst).parent_path(), ec);
        if (ec)
            return false;
    }
    constexpr int64_t kChunkSize = 4LL * 1024 * 1024; // 4 MB
    auto srcSize = static_cast<int64_t>(fs::file_size(src, ec));
    if (ec)
        srcSize = 0;
    if (srcSize <= kChunkSize) {
        auto ok = fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
        if (ok && onChunk)
            onChunk(srcSize);
        return ok && !ec;
    }
    std::ifstream in(src, std::ios::binary);
    if (!in)
        return false;
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    std::vector<char> buf(static_cast<size_t>(kChunkSize));
    while (in) {
        in.read(buf.data(), kChunkSize);
        auto n = in.gcount();
        if (n <= 0)
            break;
        out.write(buf.data(), n);
        if (!out)
            return false;
        if (onChunk)
            onChunk(static_cast<int64_t>(n));
        if (shouldCancel && shouldCancel())
            return false;
    }
    return true;
}

// Read a metafile from a raw NTFS devnode and write it to outputPath. Use this
// for entries that ntfs-3g exposes via readdir (with `show_sys_files`) but
// can't be read through fs::copy_file / copy_file_range — e.g. $MFT itself, or
// $Extend/$ObjId, $Extend/$Quota, $Extend/$Reparse, $Extend/$UsnJrnl. ntfscat
// reads them directly from the raw device and is safe on a mounted volume.
inline bool ExtractNtfsMetafile(const std::string &devNode,
        const std::string &ntfsPath,
        const std::string &outputPath) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::path(outputPath).has_parent_path()) {
        fs::create_directories(fs::path(outputPath).parent_path(), ec);
        if (ec) {
            alwaysLogAsInfo("create parent directory failed", 0, ec.message());
            return false;
        }
    }
    // -f/--force: the source volume is mounted (ro,show_sys_files), so ntfscat
    // refuses by default ("volume is already exclusively opened"). The mount is
    // read-only, so reading the raw device is safe — force past the check.
    //
    // Redirect order is deliberate: `2>&1 1>file` points ntfscat's stderr at the
    // captured pipe (so failures show up in the log) and its stdout — the file
    // data — at outputPath. The reverse (`>file 2>&1`) dumps the error text INTO
    // the artifact file and leaves the captured output empty.
    auto cmd = simple_format(R"END(ntfscat -f '%' '%' 2>&1 1>'%')END",
            devNode, ntfsPath, outputPath);
    std::string output;
    auto error = Utils::SimpleSpawn(cmd, output);
    if (error != 0) {
        alwaysLogAsInfo("extract ntfs metafile failed",
                0,
                (json11::Json::object{ { "devNode", devNode },
                        { "ntfsPath", ntfsPath },
                        { "outputPath", outputPath },
                        { "error", error },
                        { "output", output } }));
        // Drop the empty file the shell redirect created so a metafile that
        // doesn't exist on this volume (e.g. $UsnJrnl with journaling off)
        // doesn't leave a 0-byte artifact behind.
        std::error_code rmEc;
        fs::remove(outputPath, rmEc);
        return false;
    }
    return true;
}

inline bool ExtractMftFile(const std::string devNode, const std::string outputPath) {
    namespace fs = std::filesystem;
    // Prefer the deployment script if ops shipped it (lets them customize the
    // extraction); otherwise fall back to ntfscat which is part of ntfsprogs
    // and bundled with the live OS. The script is missing on dev builds and
    // would otherwise leave $MFT silently uncaptured.
    std::string cmd;
    if (fs::exists(mdd::DeviceLayout::Scripts("extract-mft.sh"))) {
        cmd = simple_format(R"END(% '%' '%')END", mdd::DeviceLayout::Scripts("extract-mft.sh"),
                devNode, outputPath);
    } else {
        std::error_code ec;
        if (fs::path(outputPath).has_parent_path())
            fs::create_directories(fs::path(outputPath).parent_path(), ec);
        // -f: source volume is mounted read-only (ro,show_sys_files); ntfscat
        // refuses a mounted volume by default. Reading raw from an RO mount is
        // safe, so force past the exclusive-open check. Redirect order matters:
        // `2>&1 1>file` captures stderr for the log and writes the $MFT data to
        // file; `>file 2>&1` would dump error text into the artifact instead.
        cmd = simple_format(R"END(ntfscat -f '%' '$MFT' 2>&1 1>'%')END",
                devNode, outputPath);
    }
    std::string output;
    auto error = Utils::SimpleSpawn(cmd, output);
    if (error != 0) {
        alwaysLogAsError("extract mft file failed", 0, (json11::Json::object{ { "devNode", devNode }, { "outputPath", outputPath }, { "error", error }, { "output", output } }));
        std::error_code rmEc;
        fs::remove(outputPath, rmEc);
        return false;
    }
    return true;
}

namespace Encoding {
inline std::string Base32_encode(const unsigned char *data, size_t length) {
    static const char base32Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    std::string encoded;
    encoded.reserve((length + 4) / 5 * 8);

    unsigned int buffer = 0;
    int bitsLeft = 0;
    for (size_t i = 0; i < length; ++i) {
        buffer <<= 8;
        buffer |= data[i] & 0xFF;
        bitsLeft += 8;
        while (bitsLeft >= 5) {
            encoded += base32Alphabet[(buffer >> (bitsLeft - 5)) & 0x1F];
            bitsLeft -= 5;
        }
    }

    if (bitsLeft > 0) {
        buffer <<= (5 - bitsLeft);
        encoded += base32Alphabet[buffer & 0x1F];
    }

    while (encoded.size() % 8 != 0) {
        encoded += '=';
    }

    return encoded;
}

// Base32 decoding function
inline std::string Base32_decode(const std::string &encoded) {
    size_t len = encoded.size();
    if (len == 0 || len % 8 != 0) {
        //throw std::invalid_argument("Invalid Base32 string length.");
        return "";
    }

    std::string decoded;
    decoded.reserve(len * 5 / 8);

    int buffer = 0;
    int bits_left = 0;
    auto base32_char_to_value = [](char c) {
        const std::string base32_chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
        c = std::toupper(c);
        size_t pos = base32_chars.find(c);
        if (pos == std::string::npos) {
            return -1;
        }
        return static_cast<int>(pos);
    };
    for (char c : encoded) {
        if (std::isspace(c))
            continue; // Skip whitespace
        int value = base32_char_to_value(c);
        if (value < 0) {
            return "";
        }
        buffer <<= 5;
        buffer |= value;
        bits_left += 5;

        if (bits_left >= 8) {
            bits_left -= 8;
            decoded.push_back((buffer >> bits_left) & 0xFF);
        }
    }

    return decoded;
}
} //namespace Encoding

inline std::string GetTempDirectoryFromConfig() {
    std::ifstream file("/etc/ometascan/ometascan.conf");
    if (!file.is_open())
        return "";

    std::string line;
    while (std::getline(file, line)) {
        line = trim(line);

        if (line.rfind("tempdirectory=", 0) == 0) {
            std::string value = line.substr(std::string("tempdirectory=").length());
            return trim(value);
        }
    }
    return "";
}

inline bool ClearTempFolder() {
    namespace fs = std::filesystem;

    bool success = true;

    std::vector<fs::path> tempDirs;
    std::string baseDir = GetTempDirectoryFromConfig();

    if (!baseDir.empty()) {
        tempDirs.emplace_back(fs::path(baseDir) / "resources");
    } else {
        tempDirs.emplace_back("/var/tmp/ometascan/resources");
    }

    // whitelist prefixes
    static const std::vector<std::string_view> whitelist = {
        "dlp_", // keep any folder starting with dlp
        "7z_"
    };

    for (const auto &dir : tempDirs) {
        if (!fs::exists(dir) || !fs::is_directory(dir))
            continue;

        for (const auto &entry : fs::directory_iterator(dir)) {
            const auto name = entry.path().filename().string();

            const bool keep = std::any_of(whitelist.begin(), whitelist.end(), [&](std::string_view prefix) {
                return name.rfind(prefix, 0) == 0;
            });

            if (keep)
                continue;

            std::error_code ec;
            fs::remove_all(entry.path(), ec);

            if (ec) {
                alwaysLogAsError(simple_format("Failed to remove %, error: %", entry.path().string(), ec.message()), 0, {});
                success = false;
            }
        }
    }

    return success;
}

} // namespace Utils
