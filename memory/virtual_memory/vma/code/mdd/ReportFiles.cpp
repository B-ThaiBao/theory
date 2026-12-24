#include "ReportFiles.h"

#include "OCM/action_log.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <set>
#include <system_error>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace ReportFiles {

namespace fs = std::filesystem;

const std::vector<std::string> &ArtifactSuffixes() {
    static const std::vector<std::string> kSuffixes{
        ".json.gz",
        ".pdf",
        ".rpt",
        ".txt",
        "_csv.zip",
        "_clean_file.txt",
        "_clean_file.pdf",
        ".data_integrity.json",
        "_post_action.zip", // TransferApi add_to_zip_rpt: post-action CSVs of this report
    };
    return kSuffixes;
}

const std::string &ReportMarkerSuffix() {
    static const std::string kMarker{ ".rpt" };
    return kMarker;
}

bool IsValidReportName(const std::string &name) {
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c == '\0' || std::iscntrl(c)) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> ArtifactPaths(const std::string &report_dir, const std::string &name) {
    std::vector<std::string> paths;
    if (!IsValidReportName(name)) {
        return paths;
    }
    const fs::path dir(report_dir);
    for (const auto &suffix : ArtifactSuffixes()) {
        paths.push_back((dir / (name + suffix)).string());
    }
    return paths;
}

namespace {

bool EndsWith(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

/* remove() alone tells the three cases apart: true = removed, false without an
 * error = never there, an error = present but not removable (EACCES, EIO, a
 * directory in its place...). exists() first would turn the last case into
 * "never there" and race with whatever else touches the directory. */
void RemoveOne(const std::string &path, DeleteResult &result) {
    std::error_code ec;
    const bool removed = fs::remove(path, ec);
    if (ec) {
        result.failed.push_back(path);
    } else if (removed) {
        result.removed.push_back(path);
    }
}

const std::string InSessionDirName{ "in_session_scan" };
const std::string InSessionReportPrefix{ "in_session_scan_report_" };
const std::string InSessionReportExtension{ ".json" };

void RemoveTree(const fs::path &path, DeleteResult &result) {
    std::error_code ec;
    fs::remove_all(path, ec);
    if (ec) {
        result.failed.push_back(path.string());
    } else {
        result.removed.push_back(path.string());
    }
}

bool IsRealDirectory(const fs::path &path) {
    std::error_code ec;
    return fs::is_directory(fs::symlink_status(path, ec));
}

bool IsRealFile(const fs::path &path) {
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(path, ec));
}

bool ListEntries(const fs::path &dir, std::vector<fs::path> &entries) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        entries.push_back(it->path());
    }
    return !ec;
}

std::vector<fs::path> SessionDirectories(const std::string &report_dir) {
    std::vector<fs::path> sessions;
    const auto root = fs::path(report_dir) / InSessionDirName;
    std::vector<fs::path> entries;
    if (!IsRealDirectory(root) || !ListEntries(root, entries)) {
        return sessions;
    }
    for (const auto &path : entries) {
        if (IsRealDirectory(path)) {
            sessions.push_back(path);
        }
    }
    std::sort(sessions.begin(), sessions.end());
    return sessions;
}

bool IsInSessionReportJson(const fs::path &path) {
    return path.extension() == InSessionReportExtension && IsInSessionReportName(path.stem().string());
}

bool BelongsToInSessionReport(const std::string &file_name, const std::string &name) {
    const auto pos = file_name.find(name);
    if (pos == std::string::npos) {
        return false;
    }
    const auto end = pos + name.size();
    return end == file_name.size() || file_name[end] == '.' || file_name[end] == '_';
}

void DeleteSessionsExcept(const fs::path &dir, const std::set<std::string> &kept_sessions, DeleteResult &result) {
    std::vector<fs::path> entries;
    if (!ListEntries(dir, entries)) {
        result.failed.push_back(dir.string());
        return;
    }
    for (const auto &path : entries) {
        if (kept_sessions.count(path.filename().string()) == 0) {
            RemoveTree(path, result);
        }
    }
}

} // namespace

DeleteResult DeleteArtifacts(const std::string &report_dir, const std::string &name) {
    DeleteResult result;
    const auto paths = ArtifactPaths(report_dir, name);
    if (paths.empty()) {
        return result;
    }
    const fs::path dir(report_dir);
    std::error_code ec;
    const bool clean_file_sibling = fs::exists(dir / (name + "_clean_file" + ReportMarkerSuffix()), ec);

    std::string marker;
    for (const auto &path : paths) {
        if (EndsWith(path, ReportMarkerSuffix())) {
            marker = path;
            continue;
        }
        if (clean_file_sibling && (EndsWith(path, "_clean_file.txt") || EndsWith(path, "_clean_file.pdf"))) {
            continue; // owned by the report named <name>_clean_file
        }
        RemoveOne(path, result);
    }
    if (!marker.empty() && result.failed.empty()) {
        RemoveOne(marker, result);
    }
    return result;
}

DeleteResult DeleteAllExcept(const std::string &report_dir, const std::vector<std::string> &kept_names) {
    DeleteResult result;
    std::set<std::string> kept;
    std::set<std::string> kept_sessions;
    for (const auto &name : kept_names) {
        for (const auto &path : ArtifactPaths(report_dir, name)) {
            kept.insert(fs::path(path).filename().string());
        }
        const auto in_session = FindInSessionReport(report_dir, name);
        if (!in_session.empty()) {
            kept_sessions.insert(fs::path(in_session).parent_path().filename().string());
        }
    }

    /* The listing is taken whole before anything is removed, so the walk never
     * depends on what the directory does with an entry deleted under it. */
    std::vector<fs::path> entries;
    std::error_code ec;
    for (fs::directory_iterator it(report_dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        entries.push_back(it->path());
    }
    if (ec) {
        result.failed.push_back(report_dir);
        return result;
    }

    for (const auto &path : entries) {
        if (kept.count(path.filename().string()) != 0) {
            continue;
        }
        /* FD-8185: the restore action logs live in this folder but are not a report -- they are
         * the drive's record of each quarantine restore, waiting there until Central Management
         * has them. Deleting reports, by the operator or after a sync with
         * remove_report_after_sync, never takes them along. */
        if (path.filename() == fs::path(mdd::ocm::action_log::ActionLogDir()).filename()) {
            continue;
        }
        if (!kept_sessions.empty() && path.filename() == InSessionDirName) {
            DeleteSessionsExcept(path, kept_sessions, result);
            continue;
        }
        std::error_code rec;
        fs::remove_all(path, rec);
        if (rec) {
            result.failed.push_back(path.string());
        } else {
            result.removed.push_back(path.string());
        }
    }
    return result;
}

bool IsInSessionReportName(const std::string &name) {
    if (name.size() <= InSessionReportPrefix.size() || name.compare(0, InSessionReportPrefix.size(), InSessionReportPrefix) != 0) {
        return false;
    }
    return std::all_of(name.begin() + InSessionReportPrefix.size(), name.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

std::vector<InSessionReport> InSessionReports(const std::string &report_dir) {
    std::vector<InSessionReport> reports;
    std::set<std::string> names;
    for (const auto &session : SessionDirectories(report_dir)) {
        std::vector<fs::path> entries;
        ListEntries(session, entries);
        std::sort(entries.begin(), entries.end());
        for (const auto &path : entries) {
            if (IsInSessionReportJson(path) && IsRealFile(path) && names.insert(path.stem().string()).second) {
                reports.push_back({ path.stem().string(), path.string() });
            }
        }
    }
    return reports;
}

std::string FindInSessionReport(const std::string &report_dir, const std::string &name) {
    if (!IsInSessionReportName(name)) {
        return {};
    }
    for (const auto &session : SessionDirectories(report_dir)) {
        const auto candidate = session / (name + InSessionReportExtension);
        if (IsRealFile(candidate)) {
            return candidate.string();
        }
    }
    return {};
}

DeleteResult DeleteInSessionReport(const std::string &report_dir, const std::string &name) {
    DeleteResult result;
    const auto json = FindInSessionReport(report_dir, name);
    if (json.empty()) {
        return result;
    }
    const fs::path marker(json);
    const auto session = marker.parent_path();
    std::vector<fs::path> entries;
    if (!ListEntries(session, entries)) {
        result.failed.push_back(session.string());
        return result;
    }
    const bool shared = std::any_of(entries.begin(), entries.end(), [&marker](const fs::path &path) {
        return path.filename() != marker.filename() && IsInSessionReportJson(path);
    });
    for (const auto &path : entries) {
        if (path.filename() == marker.filename() || (shared && !BelongsToInSessionReport(path.filename().string(), name))) {
            continue;
        }
        RemoveTree(path, result);
    }
    if (!result.failed.empty()) {
        return result;
    }
    RemoveOne(marker.string(), result);
    if (!shared && result.failed.empty()) {
        std::error_code ec;
        if (fs::remove(session, ec)) {
            result.removed.push_back(session.string());
        }
    }
    return result;
}

bool RenameArtifact(const std::string &from, const std::string &to, std::string &error) {
    std::error_code ec;
    fs::rename(from, to, ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    return true;
}

bool RemoveArtifact(const std::string &path, std::string &error) {
    std::error_code ec;
    if (fs::remove(path, ec)) {
        return true;
    }
    error = ec ? ec.message() : "No such file or directory";
    return false;
}

int RunCommand(const std::vector<std::string> &argv, std::string &output) {
    output.clear();
    if (argv.empty()) {
        return EINVAL;
    }
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0) {
        return errno;
    }
    std::vector<char *> args;
    for (const auto &arg : argv) {
        args.push_back(const_cast<char *>(arg.c_str()));
    }
    args.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    ::posix_spawn_file_actions_init(&actions);
    ::posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    pid_t child = -1;
    const int spawned = ::posix_spawnp(&child, args[0], &actions, nullptr, args.data(), environ);
    ::posix_spawn_file_actions_destroy(&actions);
    ::close(fds[1]);
    if (spawned != 0) {
        ::close(fds[0]);
        return spawned;
    }
    char buffer[256];
    for (;;) {
        const ssize_t count = ::read(fds[0], buffer, sizeof(buffer));
        if (count == 0) {
            break;
        }
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        output.append(buffer, static_cast<std::size_t>(count));
    }
    ::close(fds[0]);
    int status = 0;
    pid_t waited;
    do {
        waited = ::waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    return waited == child ? status : errno;
}

} // namespace ReportFiles
