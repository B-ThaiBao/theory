#pragma once
#include "../../xplat/3rdparty/json11/json11.hpp"
#include <boost/asio/thread_pool.hpp>
#include <mutex>
#include <string>
#include <vector>
#include <filesystem>
namespace fs = std::filesystem;
class ScanReport {
private:
    std::string _drive; /* dos_drive: ntfs partition */
    std::string _mpoint;
    std::string _serial;
    std::atomic_bool _interrupt;
    boost::asio::thread_pool _small_rpt_worker; /* small report worker */
    boost::asio::thread_pool _large_rpt_worker; /* large report worker */
    mutable std::mutex _mResult;
    std::vector<std::pair<fs::file_time_type, json11::Json>> _reports;
    void ReadDB(const std::string& file_path);
    // FD-8633: ReadDB's work; ReadDB runs it on the report thread pools and catches what it throws.
    void ReadOneReport(const std::string& file_path);
    json11::Json SelectReport(const std::string& file_path);
    json11::Json Accumulate();
    json11::Json ScanResultSummary(const json11::Json& report_info);
    json11::Json ReadInSessionJson(const std::string& file_path);
public:
    ScanReport(std::string drive, std::string serial);
    ~ScanReport();
    json11::Json GetInfo();
    json11::Json GetInfo(std::string report_name);
    json11::Json SelectDrive();
    std::string FindInSessionJsonPath(const std::string& report_name) const;
};