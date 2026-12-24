#pragma once

#include "../xplat/3rdparty/json11/json11.hpp"

#include "GenerateJson.h"
#include "MdCoreFuncs.h"
#include "coo/coo.h"
#include "database/database.h"
#include "scan.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wordexp.h>
#include <chrono>
#include <string>
#include <thread>
using namespace std::chrono;

class ScannedRetAct {
protected:
    json11::Json _result;

public:
    explicit ScannedRetAct(json11::Json ret) :
            _result(ret) {}

    virtual ~ScannedRetAct() = default;

    virtual void Process() = 0;

    json11::Json GetResult() { return _result; }

protected:
    void UpdateResult(json11::Json result) { _result = result; }
};

/* The findings a scan result is counted for -- the predicates CountingResult applies, kept in one
 * place so FD-2454 can take a quarantined file's findings back out of the verdict exactly as
 * they were put in. */
struct CountedFindings {
    bool infected = false;
    bool vulnerable = false;
    bool dlp = false;
    bool coo = false;
    bool skipped = false;
    bool operator_skipped = false;

    static CountedFindings Of(const json11::Json &result) {
        CountedFindings f;
        const auto scan_result = result["scan_results"]["scan_all_result_i"].int_value();
        f.infected = Utils::is_infected(scan_result);
        f.vulnerable = Utils::is_vulnerable(result["vulnerability_info"]["verdict"].int_value());
        f.dlp = result["dlp_info"]["verdict"].int_value() == 1;
        f.coo = result.object_items().count("coo") > 0;
        // FD-6065 / FD-7608: see Utils::is_skipped_or_error and is_blocked_without_verdict.
        f.skipped = Utils::is_skipped_or_error(scan_result) || Utils::is_blocked_without_verdict(result);
        f.operator_skipped = f.skipped && result["operator_skipped"].bool_value();
        return f;
    }
};

class CountingResult : public ScannedRetAct {
    scan::ScanCounts &_scanCounts;
    const int VULN_FAILED = 3;
    const int VULN_TIMEOUT = 16;
    const int VULN_NOTFOUND = 0;
    const int VULN_FOUND = 1;

public:
    CountingResult(json11::Json ret, scan::ScanCounts &counter) :
            ScannedRetAct(ret),
            _scanCounts(counter) {}

    void Process() override {
        auto result = _result["process_info"]["result"].string_value();
        const auto found = CountedFindings::Of(_result);

        if (result == "Allowed") {
            _scanCounts.allowed++;
        } else if (result == "Blocked") {
            _scanCounts.blocked++;
        } else {
            alwaysLogAsInfo(simple_format("Unexpected scan result: %", result), 0, _result["scan_results"]["scan_all_result_i"].int_value());
        }

        // FD-6065: one shared predicate with InsertFiles and GenerateJson -- see
        // Utils::is_skipped_or_error. FD-7608 adds the blocked-without-verdict case.
        if (found.skipped) {
            _scanCounts.skipped++;
            /* FD-5530: and again into the operator subset when mdproxy marked it. Inside the same
             * branch on purpose -- the subset can never exceed the total it is subtracted from,
             * whatever shape a future result takes. */
            if (found.operator_skipped) {
                _scanCounts.operator_skipped++;
            }
        }

        if (found.infected) {
            _scanCounts.infected++;
        }
        if (found.vulnerable) {
            _scanCounts.vulnerable++;
        }
        if (found.dlp) {
            _scanCounts.dlp++;
        }
        _scanCounts.files++;

        if (found.coo) {
            _scanCounts.coo++;
        }
    }
};

class TransformResult : public ScannedRetAct {
    std::string _file_path;

public:
    TransformResult(json11::Json ret, std::string path) :
            ScannedRetAct(ret),
            _file_path(path) {}

    void Process() override {
        // Mdproxy error, we need to stub data so UI / Reports has something to show user
        auto error_msg = _result["infect_error"]["error_msg"].string_value();
        if (!_result["err"].is_null()) {
            error_msg = _result["err"].string_value();
        }

        // Real Result Example
        //  "file_info":{
        //     "display_name":"Triton.gz",
        //     "file_size":10728,
        //     "file_type":"application/gzip",
        //     "file_type_description":"GNU Zipped Archive",
        //     "md5":"9ae8416e979b0fb34e0f726e4aec9eb5",
        //     "sha1":"bf686d6e0732e37020031aa495ca063b15d2c4ef",
        //     "sha256":"7de323fafb0c3ca6b81f116b85fb80fa4808bcfa203b08f451d38b2e274acdf2",
        //     "upload_timestamp":"2020-04-29T18:44:26.043Z"
        //     },

        // integrity check need md5 hash so we need to manually calculate it here
        // auto md5Hash = Utils::GetMD5FromFile(_file_path);
        // std::for_each(md5Hash.begin(), md5Hash.end(), [](char& c) {
        //     c = ::tolower(c);
        // });
        auto file_size = static_cast<double>(Utils::GetFileSize(_file_path));
        json11::Json::object tmp_log{ { "file_size", file_size } };
        tmp_log.insert(_result.object_items().begin(), _result.object_items().end());
        alwaysLogAsInfo(_file_path, 0, tmp_log);
        auto now_seconds = std::chrono::duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
        auto start_time = Utils::format_utc_time_from_seconds(now_seconds);
        auto display_name = fs::path(_file_path).filename().string();
        std::string hash;
        if (_result["file_info"]["sha256"].is_null()) {
            hash = Utils::GetSHA256FromFile(_file_path);
            std::transform(hash.begin(), hash.end(), hash.begin(),
                    [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        } else {
            hash = _result["file_info"]["sha256"].string_value();
        }

        auto file_info = json11::Json::object({ { "display_name", display_name },
                { "file_size", file_size },
                { "file_type", "Not Determined" },
                { "file_type_description", "Not Determined" },
                { "md5", "Not Calculated" },
                { "sha1", "Not Calculated" },
                { "sha256", hash },
                { "upload_timestamp", "" } });

        // Real Result Example
        // "scan_results":{
        //     "data_id":"a85d3dff0df14d41b0019c8bd78a40db",
        //     "last_file_scanned":"[Content]",
        //     "progress_percentage":100,
        //     "scan_all_result_a":"Infected",
        //     "scan_all_result_i":1,
        //     "scan_details":{
        //     }
        // },

        auto scan_results = json11::Json::object({ { "data_id", "N/A" },
                { "last_file_scanned", "N/A" },
                { "progress_percentage", 100 },
                { "scan_all_result_a", error_msg },
                { "scan_all_result_i", 1000 },
                { "start_time", start_time },
                { "scan_details", json11::Json::object({}) } });

        auto process_info = json11::Json::object({ { "result", "mdproxy_error" } });

        alwaysLogAsInfo(simple_format("TransformResult for file %, error_msg: %, result lable file path %", _file_path, error_msg, _result["label_filepath"].string_value()), 0, nullptr);

        UpdateResult(json11::Json(json11::Json::object({ { "label_filepath", _result["label_filepath"].string_value().empty() ? _file_path : _result["label_filepath"].string_value() },
                { "scan_results", scan_results },
                { "infect_error", _result["infect_error"].object_items() },
                { "file_info", file_info },
                { "process_info", process_info } })));
    }
};

class WorstFileResult : public ScannedRetAct {
public:
    explicit WorstFileResult(json11::Json ret) :
            ScannedRetAct(ret) {}

    void Process() override {
        auto fakeArchiveDLP = json11::Json::object({ { "certainty", "N/A" },
                { "hits", json11::Json::object({ { "archive", json11::Json::object({ { "display_name", "Archive content likely has sensitive data" }, { "hits", json11::Json::array({ json11::Json::object({ { "certainty", "N/A" }, { "before", "" }, { "after", "" }, { "certainty_score", 0 }, { "hit", "N/A" }, { "severity", 0 } }) }) } }) } }) },
                { "verdict", 1 } });

        auto fakeArchiveVuln = json11::Json::object({ { "result", json11::Json::object({ { "detected_product", json11::Json::object({ { "vulnerabilities", json11::Json::array({ json11::Json::object({ { "description", "Archive content likely has vulnerabilities" }, { "details", json11::Json::object({ { "cve", "N/A" } }) }, { "severity_index", 0 }, { "severity", "N/A" } }) }) } }) } }) },
                { "verdict", 1 } });

        auto vulnerable = Utils::is_vulnerable(_result["vulnerability_info"]["verdict"].int_value());
        auto dlp = _result["dlp_info"]["verdict"].int_value() == 1 ? 1 : 0;

        std::chrono::nanoseconds recheckResultWait = 10ms;
        while (true) {
            auto worstFileResults = RetrieveWorstFileResults(_result);

            // If root node had vuln or DLP then use it
            auto rootHadVulns = _result["vulnerability_info"]["result"]["detected_product"]["vulnerabilities"].array_items().size() > 0;
            auto rootHadDLP = _result["dlp_info"]["hits"].object_items().size() > 0;

            // If worst from archive has vuln or DLP then use it, otherwise make entry saying content has DLP/Vuln
            auto worstHadVulns = worstFileResults["vulnerability_info"]["result"]["detected_product"]["vulnerabilities"].array_items().size() > 0;
            auto worstHadDLPs = worstFileResults["dlp_info"]["hits"].object_items().size() > 0;

            alwaysLogAsTrace("Worst Result", 0, worstFileResults);

            if (worstFileResults["infect_error"].is_null()) { // No http / curl error
                auto worstObject = worstFileResults.object_items();

                worstObject["file_info"] = _result["file_info"].object_items();

                if (vulnerable && rootHadVulns) {
                    worstObject["vulnerability_info"] = _result["vulnerability_info"].object_items();
                } else if (vulnerable && !worstHadVulns) {
                    // Set to default info
                    worstObject["vulnerability_info"] = fakeArchiveVuln;
                }

                if (dlp && rootHadDLP) {
                    worstObject["dlp_info"] = _result["dlp_info"].object_items();
                } else if (dlp && !worstHadDLPs) {
                    worstObject["dlp_info"] = fakeArchiveDLP;
                }

                worstFileResults = json11::Json(worstObject);

                // override archive's json result with worst file's results
                _result = worstFileResults;

                break;
            }

            recheckResultWait *= 2;
            if (recheckResultWait > 2s)
                break; // Cannot retrieve worst file result, go ahead and report root of archive results

            std::this_thread::sleep_for(recheckResultWait);
        }
    }
};

class ReduceResult : public ScannedRetAct {
public:
    explicit ReduceResult(json11::Json ret) :
            ScannedRetAct(ret) {}

    void Process() override {
        auto result = _result["process_info"]["result"].string_value();
        auto vulnerable = Utils::is_vulnerable(_result["vulnerability_info"]["verdict"].int_value());
        auto dlp = _result["dlp_info"]["verdict"].int_value() == 1 ? 1 : 0;
        json11::Json::object reduced_file_info;
        // FD-295: check http response code to different actions from UI processing
        if (_result["infect_error"].is_null()) {
            // FD-192. remove scan_details from "allowed" json before putting to
            // database
            if (result == "Allowed") {
                for (auto fileDetail : _result.object_items()) {
                    if (fileDetail.second.is_null()) {
                        ; // Ignore entries that are null, seems to be a bug with an uppercase HASH of file with null body
                    } else if (fileDetail.first == "process_info") {
                        json11::Json::object slim_process_info;
                        slim_process_info["result"] = fileDetail.second["result"].string_value();
                        slim_process_info["verdicts"] = fileDetail.second["verdicts"].array_items();
                        slim_process_info["processing_time"] = fileDetail.second["processing_time"].int_value();
                        reduced_file_info["process_info"] = slim_process_info;
                    } else if (fileDetail.first != "scan_results") {
                        reduced_file_info[fileDetail.first] = fileDetail.second;
                    } else {
                        json11::Json::object scanResultKeys;
                        for (auto it : fileDetail.second.object_items()) {
                            if (it.first != "scan_details") {
                                scanResultKeys[it.first] = it.second;
                            }
                        }
                        reduced_file_info[fileDetail.first] = json11::Json(scanResultKeys);
                    }
                }
            } else {
                for (auto fileDetail : _result.object_items()) {
                    reduced_file_info[fileDetail.first] = fileDetail.second;
                }
            }

            if (!vulnerable)
                reduced_file_info.erase("vulnerability_info");

            if (!dlp)
                reduced_file_info.erase("dlp_info");

            reduced_file_info.erase("complete_percentage");
            reduced_file_info.erase("data_id");
            reduced_file_info.erase("yara_info");

            _result = json11::Json(reduced_file_info);
        }
    }
};

class EvaluateCoo : public ScannedRetAct {
    std::string _filename;
    scan::ScanCounts &_scanCounts;
    std::string _uuid;
    json11::Json::array _forbiddenList;

public:
    EvaluateCoo(json11::Json ret, std::string filename, scan::ScanCounts &counter, std::string scan_uuid, json11::Json::array forbiddenList) :
            ScannedRetAct(ret),
            _filename(filename),
            _scanCounts(counter),
            _uuid(scan_uuid),
            _forbiddenList(forbiddenList) {}

    void Process() override {
        json11::Json::object fileData;
        fileData["file_path"] = _filename;
        fileData["file_info"] = _result["file_info"];
        auto cooData = OsUtils::EvaluateCOO(fileData).object_items();

        if (cooData.count("cert_info") == 1 && cooData.count("pe") == 1) {
            auto cert_info = cooData["cert_info"].object_items();
            auto pe_info = cooData["pe"].object_items();

            // Check for errors from external tools (GetCertInfo/GetPeInfo)
            bool certHasError = cert_info.count("err") > 0;
            bool peHasError = pe_info.count("err") > 0;

            if (certHasError || peHasError) {
                // External tools failed (e.g., osslsigncode segfault, exiftool error)
                // Log detailed error information - THIS IS A FAILURE/CRASH
                if (cert_info["err"].string_value().find("No organization regex match found!") != std::string::npos) {
                    alwaysLogAsError(simple_format("[COO] External tool failure - skipping COO evaluation for: %", _filename), 0,
                            json11::Json::object({ { "file_path", _filename },
                                    { "cert_info_error", cert_info["err"].string_value() },
                                    { "pe_info_error", pe_info["err"].string_value() },
                                    { "cert_has_error", certHasError },
                                    { "pe_has_error", peHasError } }));
                }
                return;
            }

            auto result = _result.object_items();
            auto cooObj = CreateCooObj(cert_info, pe_info);

            if (cooObj["forbidden"].bool_value()) {
                result["coo"] = cooObj;
                UpdateResult(result);
            }
        }
    }

private:
    json11::Json::object CreateCooObj(json11::Json::object cert_info, json11::Json::object pe_info) {
        vector<string> patterns;
        patterns.push_back(pe_info["LegalCopyright"].string_value());
        patterns.push_back(pe_info["CompanyName"].string_value());
        patterns.push_back(cert_info["company"].string_value());

        std::string companyName = "Unknown";
        std::string coo = "Unknown";
        bool forbidden = false;

        auto cooDb = Coo::Instance()->GetCooDb();
        for (auto entry : cooDb.array_items()) {
            regex keyRgx(entry["pattern"].string_value(), std::regex::icase);
            smatch matches; // Regex groups
            for (auto pattern : patterns) {
                auto found = std::regex_match(pattern, matches, keyRgx);

                if (found) {
                    companyName = entry["company_name"].string_value();
                    coo = entry["coo"].string_value();
                    break;
                }
            }

            if (companyName != "Unknown" || coo != "Unknown") {
                break;
            }
        }

        for (const auto &country : _forbiddenList) {
            if (coo.find(country.string_value()) != string::npos) {
                forbidden = true;
                break;
            }
        }

        return json11::Json::object({ { "company_name", companyName },
                { "coo", coo },
                { "forbidden", forbidden } });
    }
};

class SplitToVuln : public ScannedRetAct {
    std::string _scannedUuid;

public:
    SplitToVuln(json11::Json ret, std::string uuid) :
            ScannedRetAct(ret),
            _scannedUuid(uuid) {}
    void Process() override;

private:
    bool ShouldIncludeVuln(std::string vulnSeverity) const;
    json11::Json Preprocess() const;
};

class SplitToDlp : public ScannedRetAct {
    std::string _scannedUuid;

public:
    SplitToDlp(json11::Json ret, std::string uuid) :
            ScannedRetAct(ret),
            _scannedUuid(uuid) {}

    void Process() override {
        _result = Preprocess();
    }

private:
    json11::Json Preprocess() const;
};

class InsertDatabase : public ScannedRetAct {
    std::string _scannedUuid;
    std::string _filename;

public:
    InsertDatabase(json11::Json ret, std::string uuid, std::string filename) :
            ScannedRetAct(ret),
            _scannedUuid(uuid),
            _filename(filename) {}

    void Process() override {
        json11::Json::object json;
        auto tmp = _result.object_items();
        //tmp["last_modified"] = Utils::modified_time(_filename);
        json[_filename] = tmp;
        Database::Instance()->InsertFiles(_scannedUuid, json);
    }
};

class ExportJson : public ScannedRetAct {
    JsonGenerator *_generator;
    std::string _filename;
    std::string ReportKey() const {
        if (_result["label_filepath"].is_string()) {
            auto label = _result["label_filepath"].string_value();
            if (!label.empty())
                return label;
        }
        return _filename;
    }

public:
    ExportJson(json11::Json ret, std::string filename, JsonGenerator *generator) :
            ScannedRetAct(ret),
            _generator(generator),
            _filename(filename) {}

    void Process() override {
        _generator->AddResource(Resource(ReportKey(), _result));
    }

    void ProcessCleanFile() {
        _generator->AddResourceCleanFile(Resource(ReportKey(), _result));
    }
    void ProcessInfectedBootSector() {
        _generator->AddResourceInfectedBootSector(Resource(ReportKey(), _result));
    }
    // FD-7496: write this result into one named section, for a verdict MDD had to propagate
    // itself because MD Core does not carry it up to the archive.
    void ProcessToSection(DatabaseModel::FileSection fs) {
        _generator->AddResourceToSection(fs, Resource(ReportKey(), _result));
    }
    // FD-7339: a file inside an archive goes to its own section, never to the verdict
    // sections -- the archive holding it is the file those sections list.
    void ProcessArchiveChild() {
        _generator->AddResourceArchiveChild(Resource(ReportKey(), _result));
    }
};

class DetectedEngine : public ScannedRetAct {
public:
    DetectedEngine(json11::Json ret, json11::Json::array selected_engine_snapshot) :
            ScannedRetAct(ret), _selected_engines(std::move(selected_engine_snapshot)) {}
    void Process() override;

private:
    json11::Json::array _selected_engines;
};

class InsertEngineVersion : public ScannedRetAct {
public:
    explicit InsertEngineVersion(json11::Json ret) :
            ScannedRetAct(ret) {}
    void Process() override;
};
