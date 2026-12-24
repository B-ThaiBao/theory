#include "csv_scan_rpt.h"
#include "Quarantine/QuarantineRecord.h"
#include "ReportFiles.h"
#include "ReportLayout.h"
#include "Utils.h"
#include "database/ReportInstance.h"
#include "session.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <sstream>
using namespace Utils;
namespace fs = std::filesystem;

namespace {
bool HasThreatName(const std::string &threat_name) {
    return std::any_of(threat_name.begin(), threat_name.end(), [](unsigned char ch) {
        return !std::isspace(ch);
    });
}
} //namespace

EngineStat::EngineStat(const std::string engineName, json11::Json engineDetails) {
    _mengineName = engineName;
    _mthreatName = engineDetails["threat_found"].string_value();
    _mavDefTime = engineDetails["def_time"].string_value();
}

void CsvReport::write_to_file(std::ofstream &out_stream, const std::vector<std::string> &values) {
    for (int i = 0; i < values.size(); i++) {
        out_stream << values[i] << ",";
    }

    out_stream << std::endl;
}

std::string CsvReport::format_data(const std::string &input) const {
    auto contain_comma = [](const std::string &input) -> bool {
        return (input.find(',') != std::string::npos);
    };

    return (contain_comma(input) ? ("\"" + input + "\"") : input);
}

CsvReport::CsvReport(const std::string &scan_rpt_name) :
        CsvReportInterface(scan_rpt_name) {
    auto infected_csv_name = scan_rpt_name + "_infected.csv";
    _csv_file_names.push_back(infected_csv_name);
    _infected_csv.open(infected_csv_name, std::ofstream::out);
    write_to_file(_infected_csv, { "Filename", "SHA256", "Result", "Engines" });

    auto dlp_csv_name = scan_rpt_name + "_dlp.csv";
    _csv_file_names.push_back(dlp_csv_name);
    _dlp_csv.open(dlp_csv_name, std::ofstream::out);
    write_to_file(_dlp_csv, { "Filename", "SHA256", "Result", "Details" });

    auto coo_csv_name = scan_rpt_name + "_coo.csv";
    _csv_file_names.push_back(coo_csv_name);
    _coo_csv.open(coo_csv_name, std::ofstream::out);
    write_to_file(_coo_csv, { "Filename", "SHA256", "Country of Origin Determination" });

    auto vulnerabilities_csv_name = scan_rpt_name + "_vulnerabilities.csv";
    _csv_file_names.push_back(vulnerabilities_csv_name);
    _vulnerabilities_csv.open(vulnerabilities_csv_name, std::ofstream::out);
    write_to_file(_vulnerabilities_csv, { "Filename", "SHA256", "Result", "Vulnerability CVE List (See appendix for details)" });

    auto clean_file_csv_name = scan_rpt_name + "_clean_file.csv";
    _csv_file_names.push_back(clean_file_csv_name);
    _clean_file_csv.open(clean_file_csv_name, std::ofstream::out);
    write_to_file(_clean_file_csv, { "Filename", "SHA256" });

    auto engine_status_csv_name = scan_rpt_name + "_engine_status.csv";
    _csv_file_names.push_back(engine_status_csv_name);
    _engine_status_csv.open(engine_status_csv_name, std::ofstream::out);
    write_to_file(_engine_status_csv, { "Engine Name", "Engine Version", "Definition Date" });

    /* FD-8312: the in-place quarantine outcome of every file it applied to -- the CSV twin of the
     * report's "Quarantine Result:" lines. A file quarantined successfully names its ZIP and the
     * hash of what the ZIP holds; one that was not names why. */
    auto quarantine_csv_name = scan_rpt_name + "_quarantine.csv";
    _csv_file_names.push_back(quarantine_csv_name);
    _quarantine_csv.open(quarantine_csv_name, std::ofstream::out);
    write_to_file(_quarantine_csv, { "Filename", "SHA256", "Quarantine Result", "Quarantined File", "Quarantined SHA256" });
}

CsvReport::~CsvReport() {
    _infected_csv.close();
    _dlp_csv.close();
    _coo_csv.close();
    _vulnerabilities_csv.close();
    _clean_file_csv.close();
    _quarantine_csv.close();
}

void CsvReport::InfectedWrite(const std::string &filename, const std::string &sha256, const std::string &result_a, const json11::Json &json) {
    auto scan_details_obj = json.object_items();
    bool first_entry = true;
    for (auto iter = scan_details_obj.begin(); iter != scan_details_obj.end(); ++iter) {
        EngineStat engineStat(iter->first, iter->second);
        if (!HasThreatName(engineStat.threatName())) {
            continue;
        }

        if (first_entry) {
            write_to_file(_infected_csv, { format_data(filename), sha256, result_a, "Engine: " + engineStat.engineName() });
            first_entry = false;
        } else {
            write_to_file(_infected_csv, { "", "", "", "Engine: " + engineStat.engineName() });
        }

        write_to_file(_infected_csv, { "", "", "", "AV definition date: " + engineStat.avDefTime() });
        write_to_file(_infected_csv, { "", "", "", "Threatname: " + engineStat.threatName() });
        write_to_file(_infected_csv, { "", "", "", "" });
    }
}
void CsvReport::DlpWrite(const std::string &display_name, const std::string &certainty, const std::string &location, const std::string &actual_hit) {
    // FD-7390: the same layout the txt report prints -- keep the two in step.
    using ReportLayout::DLP_VALUE_COLUMN;
    using ReportLayout::INDENT_UNIT;
    write_to_file(_dlp_csv, { "", "", "", std::string(INDENT_UNIT, ' ') + PostAppendSpaces("Type: " + display_name, DLP_VALUE_COLUMN - INDENT_UNIT) + "Certainty: " + certainty });
    write_to_file(_dlp_csv, { "", "", "", format_data(std::string(INDENT_UNIT * 2, ' ') + PostAppendSpaces("Location: " + location, DLP_VALUE_COLUMN - INDENT_UNIT * 2) + "Hit: " + actual_hit) });
}

void CsvReport::DlpWrite(const std::string &filename, const std::string &sha256, const std::string &result_a) {
    write_to_file(_dlp_csv, { format_data(filename), sha256, result_a, "" });
}

void CsvReport::CooWrite(const std::string &filename, const std::string &sha256, const json11::Json &json) {
    auto company_name = json["coo"]["company_name"].string_value();
    auto coo = json["coo"]["coo"].string_value();
    auto forbidden = json["coo"]["forbidden"].bool_value();

    write_to_file(_coo_csv, { format_data(filename), sha256, "Company Name: " + company_name });
    write_to_file(_coo_csv, { "", "", "Country of Origin: " + coo });
    write_to_file(_coo_csv, { "", "", "Violates Coo Policy: " + std::string(forbidden ? "Yes" : "No") });
    write_to_file(_coo_csv, { "", "", "" });
}

void CsvReport::VulWrite(const std::string &filename, const std::string &sha256, const std::string &result_a, const json11::Json &data) {
    write_to_file(_vulnerabilities_csv, { format_data(filename), sha256, result_a, "" });
    auto multiple = 0;
    std::stringstream local_stringstream{};
    auto vultArr = data.array_items();
    for (auto it : vultArr) {
        auto cve = it["details"]["cve"].string_value();

        if (!cve.empty()) {
            local_stringstream << std::string(4, ' ') << cve;
            multiple++;
        }

        // Every 3 CVEs print a newline
        if (multiple == 4) {
            write_to_file(_vulnerabilities_csv, { "", "", "", local_stringstream.str() });
            local_stringstream.str(std::string());
            multiple = 0;
        }
    }
}

void CsvReport::CleanFileWrite(const std::string &filename, const json11::Json &data) {
    write_to_file(_clean_file_csv, { format_data(filename), data["sha256"].string_value() });
}

void CsvReport::EngineStatusWrite(const json11::Json::array &data) {
    if (data.empty()) {
        return;
    }

    for (const auto &status : data) {
        write_to_file(_engine_status_csv,
                { status["eng_name"].string_value(), status["eng_ver"].string_value(), status["def_time"].string_value() });
    }
}

void CsvReport::QuarantineWrite(const std::string &filename, const std::string &sha256, const json11::Json &quarantine) {
    const auto &path = quarantine["quarantine_path"].string_value();
    write_to_file(_quarantine_csv, { format_data(filename), sha256, format_data(quarantine["result"].string_value()), path.empty() ? std::string() : format_data(Quarantine::DisplayPath(path)), quarantine["quarantined_sha256"].string_value() });
}

void CsvReport::close_ofstream() {
    _infected_csv.close();
    _dlp_csv.close();
    _coo_csv.close();
    _vulnerabilities_csv.close();
    _clean_file_csv.close();
    _engine_status_csv.close();
    _quarantine_csv.close();
}

void CsvReport::add_to_zip_rpt() {
    auto scan_rpt_name = MdSettingsProxy::Instance().GetReportPath() + CurrentScan()->ReportName();
    auto zip_rpt = scan_rpt_name + "_csv.zip";
    for (const auto &rpt_name : _csv_file_names) {
        if (fs::exists(rpt_name) && (fs::file_size(rpt_name) > 0)) {
            /* FD-8570: no shell -- the report name in both paths may hold shell characters. */
            std::string output;
            if (ReportFiles::RunCommand({ "zip", "-uj", zip_rpt, rpt_name }, output)) {
                alwaysLogAsError(simple_format("Cannot zip scan report csv rpt, err: %", output), 0, {});
            }
            Utils::RemoveFile(rpt_name);
        }
    }
}
