#include "TelemetryIdentity.h"

#include "../Utils.h"
#include <sys/sysinfo.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <thread>

namespace mdd::telemetry {

std::vector<IdentityAttribute> IdentityAttributes(const IdentityFacts &facts) {
    return {
        { "deployment_id", facts.deployment_id },
        /* A drive is a single-node deployment: the deployment IS the instance. Not the host's
         * serial number -- the host is whichever computer the drive was plugged into. */
        { "instance_id", facts.deployment_id },
        { "product_id", std::string("mdd-drive") },
        { "version", facts.version },
        { "service.version", facts.version },
        { "os_type", std::string("linux") },
        { "os", facts.os },
        { "total_logical_cpu_count", static_cast<int64_t>(facts.logical_cpus) },
        { "total_memory_in_bytes", static_cast<int64_t>(facts.memory_bytes) },
        { "license_class", LicenseClassOf(facts.license_product_id) },
    };
}

std::string LicenseClassOf(const std::string &license_product_id) {
    std::string upper = license_product_id;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return upper.find("-EVAL") != std::string::npos ? "evaluation" : "commercial";
}

std::string LicenseProductIdOf(const std::string &license_path) {
    return Utils::License::ReadLicenseFile(license_path)["product_id"].string_value();
}

std::string OsPrettyName(const std::string &os_release) {
    std::istringstream lines(os_release);
    std::string line;
    const std::string key = "PRETTY_NAME=";
    while (std::getline(lines, line)) {
        if (line.rfind(key, 0) != 0) {
            continue;
        }
        auto value = line.substr(key.size());
        if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') && value.back() == value.front()) {
            value = value.substr(1, value.size() - 2);
        }
        return value;
    }
    return "";
}

IdentityFacts CurrentIdentityFacts() {
    IdentityFacts facts;
    facts.deployment_id = Utils::GetDeploymentId();
    facts.version = Utils::GetMddVersion();
    facts.license_product_id = LicenseProductIdOf(Utils::License::UserLocation());

    std::ifstream os_release("/etc/os-release");
    std::stringstream content;
    content << os_release.rdbuf();
    facts.os = OsPrettyName(content.str());

    facts.logical_cpus = std::thread::hardware_concurrency();
    struct sysinfo info {};
    if (::sysinfo(&info) == 0) {
        facts.memory_bytes = static_cast<uint64_t>(info.totalram) * info.mem_unit;
    }
    return facts;
}

} // namespace mdd::telemetry
