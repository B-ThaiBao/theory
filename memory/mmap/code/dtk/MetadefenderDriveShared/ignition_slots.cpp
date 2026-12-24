#include "ignition_internal.h"

#include "../NewMetaDefender-Drive-Creator/CmSettingsApplyLogic.h"
#include "../NewMetaDefender-Drive-Creator/CmSlotDefaults.h"
#include "../NewMetaDefender-Drive-Creator/CmSlotLogic.h"
#include "../../xplat/mdd/slots/ConfigSlots.h"
#include "otp_internal.h"
#include "sharedlog.h"
#include <sqlite3.h>

#include <array>
#include <exception>
#include <system_error>
#include <unordered_set>

// FD-8135: CM's config slots 2-4, which the Toolkit publishes at enrollment right after slot 1 (FD-8180), and the
// one pass of its slot 4 sync that In-Session makes when it starts on an enrolled drive. FD-8478: the same for the rows of
// xplat's slot table. FD-8732.1: that pass is one beat of the Toolkit's heartbeat, slots 1-6.

namespace MetadefenderDriveShared {
namespace ignition {
namespace {

namespace fs = std::filesystem;

constexpr char kMinCmVersionForDriveSlots[] = "10.7.26092";
constexpr char kMinDriveVersionForDriveSlots[] = "4.4.10";
constexpr int kMergeDepth = 10; // the Toolkit's MergeJson depth
constexpr int kHashListSchemaVersion = 2; // mdd-drive-backend's HashListDatabase owns the schema
constexpr std::size_t kInlineHashListMaxRows = 1000;
constexpr double kMillisecondsPerSecond = 1000.0;
constexpr char kHashListFileName[] = "skip_by_hash.json";

struct HashList {
	cm_slot_logic::HashDbState state = cm_slot_logic::HashDbState::ReadError;
	json11::Json::array rows;
	std::string error;
};

json11::Json ParseJson(const std::string &text) {
	std::string error;
	const json11::Json parsed = json11::Json::parse(text, error);
	return error.empty() ? parsed : json11::Json();
}

bool IsMissing(const HttpResponse &response) {
	return cm_slot_logic::IsMissingOnCm(response.transportOk ? 0 : -1, static_cast<int>(response.status));
}

// The Toolkit's gate: an unknown version is not new enough, so the list then rides in slot 1.
bool CmServesDriveSlots(const std::string &cmVersion, const std::string &driveVersion) {
	return IsAtLeast(cmVersion, kMinCmVersionForDriveSlots) && IsAtLeast(driveVersion, kMinDriveVersionForDriveSlots);
}

bool HasTable(sqlite3 *db, const char *table) {
	SqliteStatement query;
	return sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?1", -1, &query.handle, nullptr) == SQLITE_OK &&
			sqlite3_bind_text(query.handle, 1, table, -1, SQLITE_STATIC) == SQLITE_OK && sqlite3_step(query.handle) == SQLITE_ROW;
}

// The Toolkit's wire format (DriveHashList::ReadRows): uppercase hash, milliseconds where the table keeps seconds.
bool ReadRows(sqlite3 *db, json11::Json::array &rows) {
	SqliteStatement query;
	if (sqlite3_prepare_v2(db, "SELECT hash_type, hash, file_name, reason, action, updated_at FROM hash_list", -1, &query.handle, nullptr) !=
			SQLITE_OK) {
		return false;
	}
	int step = sqlite3_step(query.handle);
	const auto text = [&query](int column) { return DriveOtpDatabase::ColumnText(query.handle, column); };
	for (; step == SQLITE_ROW; step = sqlite3_step(query.handle)) {
		const std::string hash = text(1);
		rows.push_back(json11::Json::object{
				{ "id", text(0) + ":" + hash },
				{ "action", text(4) },
				{ "file_name", text(2) },
				{ "skip_reason", text(3) },
				{ "hash", Digest::ToUpperAscii(hash) },
				{ "date_added", static_cast<double>(sqlite3_column_int64(query.handle, 5)) * kMillisecondsPerSecond },
		});
	}
	return step == SQLITE_DONE;
}

// Read only here: settings\hashes.db3 and its schema belong to mdd-drive-backend (FD-8732.1's MirrorHashList writes it).
// The state is the Toolkit's HashDbState, so its DecideHashListPublish says what goes to CM.
HashList ReadHashList(const fs::path &driveRoot) {
	HashList list;
	const fs::path path = driveRoot / "settings" / "hashes.db3";
	std::error_code ec;
	const bool exists = fs::exists(path, ec);
	if (ec) {
		list.error = ec.message();
		return list;
	}
	if (!exists) {
		list.state = cm_slot_logic::HashDbState::NoFile;
		return list;
	}
	if (fs::file_size(path, ec) == 0 && !ec) {
		list.state = cm_slot_logic::HashDbState::ZeroSize;
		return list;
	}
	SqliteDatabase db;
	SqliteStatement version;
	if (sqlite3_open_v2(path.u8string().c_str(), &db.handle, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK ||
			sqlite3_prepare_v2(db.handle, "PRAGMA user_version", -1, &version.handle, nullptr) != SQLITE_OK ||
			sqlite3_step(version.handle) != SQLITE_ROW) {
		list.error = db.handle != nullptr ? sqlite3_errmsg(db.handle) : "it cannot be opened";
		return list;
	}
	const int schema = sqlite3_column_int(version.handle, 0);
	if (schema != kHashListSchemaVersion || !HasTable(db.handle, "hash_list")) {
		list.state = cm_slot_logic::HashDbState::OtherSchema;
		list.error = "hashes.db3 is schema v" + std::to_string(schema) + ", this build reads v" + std::to_string(kHashListSchemaVersion);
		return list;
	}
	if (!ReadRows(db.handle, list.rows)) {
		list.rows.clear();
		list.error = sqlite3_errmsg(db.handle);
		return list;
	}
	list.state = cm_slot_logic::HashDbState::Readable;
	return list;
}

// The Toolkit's SlotDefaultSettings: the defaults the drive ships (FD-8027), else the Toolkit's compiled copy.
json11::Json::object SlotDefault(const fs::path &driveRoot, cm_slot::Slot slot) {
	const auto shipped = ReadJsonFile(driveRoot / "configuration" / "cm_default_settings.json", false);
	return cm_slot::SlotDefaultFrom(shipped.value_or(json11::Json()), slot).value.object_items();
}

std::string FileIdOf(const HttpResponse &response) {
	return response.Ok() ? ParseJson(response.body)["fileID"].string_value() : std::string();
}

void DiscardCmFile(CmSession &session, const std::string &fileId) {
	const HttpResponse removed = session.RemoveFile(fileId);
	if (!removed.Ok() && !IsMissing(removed)) {
		logging::Write(logging::Level::Warn, "[Ignition] CM file " + fileId + " could not be deleted (" + Describe(removed) + ")");
	}
}

// Best effort, once the reference to `keepFileId` is live: the store has no replace, and an owner holds five files at most.
void PruneCmFiles(CmSession &session, const std::string &keepFileId) {
	const HttpResponse listed = session.ListFiles();
	const json11::Json files = ParseJson(listed.body)["files"];
	if (!listed.Ok() || !files.is_array()) {
		logging::Write(logging::Level::Warn, "[Ignition] the drive's files on CM could not be listed (" + Describe(listed) + "), none pruned");
		return;
	}
	for (const json11::Json &file : files.array_items()) {
		const std::string id = file["fileID"].string_value();
		if (!id.empty() && id != keepFileId) {
			DiscardCmFile(session, id);
		}
	}
}

// The Toolkit's UploadHashListFile: a refusal that may mean a full owner clears the drive's other files and tries once
// more. The file slot 2 names is kept, so CM never points at a deleted file.
std::string UploadHashList(CmSession &session, const std::string &content, std::string &error) {
	HttpResponse uploaded = session.UploadFile(kHashListFileName, content);
	std::string fileId = FileIdOf(uploaded);
	// A dead link or a refused credential says nothing about a full owner, and a retry cannot help.
	const bool mayBeFull = uploaded.transportOk && uploaded.status != 401 && uploaded.status != 403;
	if (fileId.empty() && mayBeFull) {
		const HttpResponse live = session.GetSlot(cm_slot::Slot::HashList);
		if (live.Ok()) {
			logging::Write(logging::Level::Info, "[Ignition] Skip by Hash upload refused (" + Describe(uploaded) + "), clearing older files");
			PruneCmFiles(session, ParseJson(live.body)["skip_by_hash_file"]["fileID"].string_value());
			uploaded = session.UploadFile(kHashListFileName, content);
			fileId = FileIdOf(uploaded);
		}
	}
	if (fileId.empty()) {
		error = "Central Management refused the Skip by Hash list (" + Describe(uploaded) + ")";
	}
	return fileId;
}

// The Toolkit's PushHashList: no list publishes an empty one, a schema this build does not know publishes nothing, and
// only a list that cannot be read fails the enrollment.
bool PublishHashList(CmSession &session, const DriveFacts &drive, std::string &error) {
	const HashList list = ReadHashList(drive.root);
	switch (cm_slot_logic::DecideHashListPublish(list.state)) {
		case cm_slot_logic::Publish::Skip:
			logging::Write(logging::Level::Info, "[Ignition] Skip by Hash list not published: " + list.error);
			return true;
		case cm_slot_logic::Publish::Error:
			error = "the drive's Skip by Hash list could not be read (" + list.error + ")";
			return false;
		default:
			break; // its rows, or an empty list for a drive that has none yet
	}
	const std::string content = json11::Json(json11::Json::object{ { "skip_by_hash_list", list.rows } }).dump();
	const std::string fileId = UploadHashList(session, content, error);
	if (fileId.empty()) {
		return false;
	}
	const json11::Json::object reference{
		{ "skip_by_hash_file", json11::Json::object{ { "fileID", fileId }, { "fileSize", static_cast<double>(content.size()) } } },
	};
	// Accept */*, as the Toolkit's slot 2 write sends.
	const HttpResponse put = session.PutSlot(cm_slot::Slot::HashList, reference, "*/*");
	if (!put.Ok()) {
		DiscardCmFile(session, fileId); // nothing will read it, and it counts against the owner's five
		error = "Central Management refused the Skip by Hash list (" + Describe(put) + ")";
		return false;
	}
	PruneCmFiles(session, fileId);
	logging::Write(logging::Level::Info, "[Ignition] Skip by Hash list published, " + std::to_string(list.rows.size()) + " row(s)");
	return true;
}

// The Toolkit's UploadKioskSettings: what CM holds is kept, and the default goes up only when CM has nothing (404).
bool PublishKiosk(CmSession &session, const DriveFacts &drive, std::string &error) {
	const HttpResponse held = session.GetSlot(cm_slot::Slot::Kiosk);
	if (held.Ok() && ParseJson(held.body).is_object()) {
		logging::Write(logging::Level::Info, "[Ignition] CM already holds the kiosk settings, kept");
		return true;
	}
	if (!IsMissing(held)) {
		error = "Central Management's kiosk settings could not be read (" + Describe(held) + ")";
		return false;
	}
	const HttpResponse put = session.PutSlot(cm_slot::Slot::Kiosk, SlotDefault(drive.root, cm_slot::Slot::Kiosk));
	if (!put.Ok()) {
		error = "Central Management refused the kiosk settings (" + Describe(put) + ")";
		return false;
	}
	return true;
}

fs::path OperatorSettingsPath(const fs::path &driveRoot) {
	return driveRoot / "tools" / "CTR" / "config" / "operator_settings.json";
}

// The Toolkit's InSessionPayloadToPublish: the drive's settings, the default when it has none, and nothing when the
// file cannot be read, so a read error never erases CM's copy.
std::optional<json11::Json::object> InSessionPayload(const fs::path &driveRoot) {
	const fs::path path = OperatorSettingsPath(driveRoot);
	std::error_code ec;
	const bool exists = fs::exists(path, ec);
	const auto settings = exists ? ReadJsonObject(path) : std::nullopt;
	using cm_slot_logic::OperatorSettingsState;
	const OperatorSettingsState state = ec ? OperatorSettingsState::Unreadable
										   : (!exists ? OperatorSettingsState::Absent
													  : (settings ? OperatorSettingsState::Present : OperatorSettingsState::Unreadable));
	switch (cm_slot_logic::DecideInSessionPublish(state)) {
		case cm_slot_logic::Publish::Rows:
			if (!settings->empty()) {
				return *settings;
			}
			[[fallthrough]]; // a file holding {} says nothing more than no file
		case cm_slot_logic::Publish::Empty:
			return SlotDefault(driveRoot, cm_slot::Slot::InSession);
		default:
			return std::nullopt;
	}
}

// The Toolkit's MergeJson: objects merge key by key, and CM's value wins for anything else, arrays included.
json11::Json::object MergeJson(const json11::Json::object &from, json11::Json::object to, int depth) {
	if (depth == 0) {
		return to;
	}
	for (const auto &[key, value] : from) {
		const auto existing = to.find(key);
		if (existing == to.end()) {
			to.emplace(key, value);
		} else if (value.is_object()) {
			existing->second = MergeJson(value.object_items(), existing->second.object_items(), depth - 1);
		} else {
			existing->second = value;
		}
	}
	return to;
}

// The Toolkit's ApplyInSessionSettings; a file that is there and cannot be read is left alone rather than replaced.
// FD-8732: `applied`, when given, is false where it returns true without the drive holding CM's settings.
bool ApplyInSessionSettings(const fs::path &driveRoot, const json11::Json::object &fromCm, bool *applied = nullptr) {
	const fs::path path = OperatorSettingsPath(driveRoot);
	std::error_code ec;
	const bool hasFolder = fs::is_directory(path.parent_path(), ec);
	if (applied != nullptr) {
		*applied = hasFolder;
	}
	if (fromCm.empty()) {
		return true; // CM holds nothing for the drive yet
	}
	if (!hasFolder) {
		logging::Write(logging::Level::Info, "[Ignition] the drive has no In-Session config folder, CM's settings not applied");
		if (applied != nullptr) {
			*applied = false;
		}
		return true;
	}
	const bool exists = fs::exists(path, ec);
	const auto current = exists ? ReadJsonObject(path) : std::optional<json11::Json::object>(json11::Json::object{});
	if (ec || !current) {
		logging::Write(logging::Level::Error, "[Ignition] operator_settings.json cannot be read, CM's In-Session settings not applied");
		return false;
	}
	const json11::Json::object merged = MergeJson(fromCm, *current, kMergeDepth);
	if (merged == *current) {
		logging::Write(logging::Level::Info, "[Ignition] In-Session settings already match CM's");
		return true;
	}
	if (!WriteFileAtomically(path, json11::Json(merged).dump())) {
		logging::Write(logging::Level::Error, "[Ignition] could not write CM's In-Session settings to operator_settings.json");
		return false;
	}
	logging::Write(logging::Level::Info, "[Ignition] CM's In-Session settings merged into operator_settings.json");
	return true;
}

// The vPack CM converted a slot with (X-Vpack-Version); empty when it sent none.
std::string VpackOf(const HttpResponse &held) {
	const auto vpack = held.headers.find("x-vpack-version");
	return vpack != held.headers.end() ? vpack->second : std::string();
}

// The same, for the postback's log line.
std::string VpackForLog(const HttpResponse &held) {
	const std::string vpack = VpackOf(held);
	return vpack.empty() ? "none" : vpack;
}

void PostbackInSession(CmSession &session, const DriveFacts &drive, const std::string &cmVpack) {
	const auto payload = InSessionPayload(drive.root);
	if (!payload) {
		logging::Write(logging::Level::Warn, "[Ignition] operator_settings.json cannot be read, In-Session settings not posted back");
		return;
	}
	const HttpResponse posted = session.PostbackSlot(cm_slot::Slot::InSession, *payload);
	logging::Write(posted.Ok() ? logging::Level::Info : logging::Level::Warn,
			"[Ignition] In-Session settings posted back to CM (its vPack " + cmVpack + ", drive " + drive.version + "): " + Describe(posted));
}

bool PublishInSession(CmSession &session, const DriveFacts &drive, std::string &error) {
	const auto payload = InSessionPayload(drive.root);
	if (!payload) {
		logging::Write(logging::Level::Warn, "[Ignition] operator_settings.json cannot be read, In-Session settings not published");
		return true;
	}
	const HttpResponse put = session.PutSlot(cm_slot::Slot::InSession, *payload);
	if (!put.Ok()) {
		error = "Central Management refused the In-Session settings (" + Describe(put) + ")";
		return false;
	}
	return true;
}

// FD-8478: the DLL asks only CmServesSlot, which reads isAtLeast; an unknown version is not new enough.
const mdd::slots::VersionOrder kVersionOrder{
	[](const std::string &version) { return !version.empty(); },
	[](const std::string &version, const std::string &minimum) { return IsAtLeast(version, minimum); }
};

mdd::slots::CmSlotAnswer AnswerOf(const HttpResponse &held) {
	if (held.Ok() && ParseJson(held.body).is_object()) {
		return mdd::slots::CmSlotAnswer::Held;
	}
	return IsMissing(held) ? mdd::slots::CmSlotAnswer::Missing : mdd::slots::CmSlotAnswer::Unreadable;
}

// FD-8478.1: a slot table row at enrollment, as the Toolkit's UploadConfigSlot publishes it (DecideSlotPublish's rules).
// A row too new is skipped.
bool PublishConfigSlot(CmSession &session, const DriveFacts &drive, const mdd::slots::ConfigSlotRow &row,
		mdd::slots::SlotPublishCase when, std::string &error) {
	const std::string name = "slot " + std::to_string(row.slot) + " (" + row.logName + ")";
	if (!mdd::slots::CmServesSlot(row, session.CmVersion(), drive.version, kVersionOrder)) {
		logging::Write(logging::Level::Info, "[Ignition] " + name + " skipped: CM " + session.CmVersion() + " or drive " + drive.version + " does not serve it");
		return true;
	}
	const auto slot = static_cast<cm_slot::Slot>(row.slot);
	HttpResponse held;
	mdd::slots::CmSlotAnswer answer = mdd::slots::CmSlotAnswer::NotAsked;
	if (when == mdd::slots::SlotPublishCase::KeepCm) {
		held = session.GetSlot(slot);
		answer = AnswerOf(held);
	}
	const mdd::slots::DriveFile file = mdd::slots::ReadDriveFile(drive.root / fs::path(row.drivePath).make_preferred());
	const auto shippedList = ReadJsonFile(drive.root / "configuration" / "cm_default_settings.json", false);
	const cm_slot::SlotDefault shipped = cm_slot::SlotDefaultFrom(shippedList.value_or(json11::Json()), slot);
	const std::string shippedBody = shipped.shipped ? shipped.value.dump() : std::string();
	mdd::slots::SlotPublishDecision decision = mdd::slots::DecideSlotPublish(row, when, answer, file, shippedBody);
	// FD-8637: a row CM owns (slot 6) answers AskCm at an enrollment too; read CM's row and decide again with its answer.
	if (decision.action == mdd::slots::SlotPut::AskCm) {
		held = session.GetSlot(slot);
		answer = AnswerOf(held);
		decision = mdd::slots::DecideSlotPublish(row, when, answer, file, shippedBody);
	}
	if (decision.action == mdd::slots::SlotPut::Keep) {
		if (decision.note.empty()) {
			logging::Write(logging::Level::Info, "[Ignition] CM already holds " + name + ", kept");
		} else {
			logging::Write(logging::Level::Warn, "[Ignition] " + name + " not published: " + decision.note);
		}
		return true;
	}
	if (decision.action != mdd::slots::SlotPut::Put) {
		error = answer == mdd::slots::CmSlotAnswer::Unreadable
				? "Central Management's " + name + " could not be read (" + Describe(held) + ")"
				: "nothing to publish for Central Management's " + name + ": " + decision.note;
		return false;
	}
	const std::string source = decision.fromDriveFile ? "the drive's file" : "its default";
	const HttpResponse put = session.PutSlot(slot, ParseJson(decision.body).object_items());
	if (!put.Ok()) {
		error = "Central Management refused the " + name + " from " + source + " (" + Describe(put) + ")";
		return false;
	}
	logging::Write(logging::Level::Info, "[Ignition] " + name + " published from " + source);
	return true;
}

/* FD-8637: where the Drive OS reads the signing key at boot. In-Session runs from the drive itself, so this is the
 * last chance to put the key there before the drive is carried to a machine with no Central Management. */
fs::path SigningKeyPath(const DriveFacts &drive) {
	return drive.root / fs::path("forensics/signing_identity").make_preferred();
}

fs::path SigningRecordPath(const DriveFacts &drive) {
	return fs::path(SigningKeyPath(drive)).concat(".json");
}

// The file id the record beside the key says it came from; "" when there is none to read.
std::string InstalledKeyFileId(const DriveFacts &drive) {
	const std::optional<std::string> text = ReadFileBytes(SigningRecordPath(drive));
	if (!text) {
		return {};
	}
	const json11::Json record = ParseJson(*text);
	return record.is_object() ? record["file_id"].string_value() : std::string();
}

std::string IsoUtcOf(double epochSeconds) {
	if (epochSeconds <= 0) {
		return {};
	}
	const auto when = static_cast<std::time_t>(epochSeconds);
	std::tm utc{};
	if (gmtime_s(&utc, &when) != 0) {
		return {};
	}
	char buffer[32];
	return std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%SZ", &utc) == 0 ? std::string() : std::string(buffer);
}

bool RemoveSigningFile(const fs::path &path, bool &removedOut, std::string &error) {
	std::error_code ec;
	if (fs::remove(path, ec)) {
		removedOut = true;
		return true;
	}
	if (ec) {
		error = "the signing key could not be removed: " + ec.message();
		return false;
	}
	return true; // not there, which is the state being asked for
}

/* Slot 6 names a key in CM's file store rather than carrying it, and the drive must hold the key itself or it cannot
 * sign when it boots without CM. Nothing of the body or of CM's words about it is logged: the row is secret. */
bool InstallForensicSigningKey(CmSession &session, const DriveFacts &drive, const json11::Json &body, std::string &error) {
	const json11::Json &identity = body["forensic_signing"];
	if (!identity.is_null() && !identity.is_object()) {
		error = "slot 6 names a key this drive cannot read: forensic_signing is not an object";
		return false;
	}
	if (identity.is_null()) {
		bool removed = false;
		if (!RemoveSigningFile(SigningKeyPath(drive), removed, error) ||
				!RemoveSigningFile(SigningRecordPath(drive), removed, error)) {
			return false;
		}
		if (removed) {
			logging::Write(logging::Level::Info, "[Ignition] slot 6 names no key: the installed one is removed");
		}
		return true;
	}
	const std::string fileId = identity["file"]["fileID"].string_value();
	if (fileId.empty()) {
		error = "slot 6 names a key with no file id";
		return false;
	}
	const auto expectedSize = static_cast<std::uintmax_t>(identity["file"]["fileSize"].number_value());
	/* The id in the record beside the key, not the file's length: CM can name a different file of the same size. The
	 * key being there is the other half. */
	std::error_code ec;
	if (fileId == InstalledKeyFileId(drive) && fs::is_regular_file(SigningKeyPath(drive), ec)) {
		logging::Write(logging::Level::Info, "[Ignition] the key slot 6 names is already on the drive; nothing downloaded");
		return true;
	}
	const HttpResponse got = session.DownloadFile(fileId);
	if (!got.Ok()) {
		// FD-8732: a 404 (the console names a file it deleted) leaves the drive's key alone, and is not acknowledged.
		if (IsMissing(got)) {
			error = "the file it names is not in CM's store (404), the drive keeps what it has";
			return false;
		}
		error = "the key slot 6 names did not download (" + Describe(got) + ")";
		return false;
	}
	/* Copilot review: an empty 200 is not a key, and `fileSize` cannot be relied on to catch it -- a reference without
	 * one leaves nothing to compare against. Installed, it would replace a working key with an empty file and write a
	 * record naming it, and every later start would then skip, because the record matches and a file is there. The
	 * drive would never sign again, even once the store recovered. Refused before anything on the drive is touched. */
	if (got.body.empty()) {
		error = "the file slot 6 names came back empty; not installing it over the key the drive has";
		return false;
	}
	if (expectedSize != 0 && got.body.size() != expectedSize) {
		error = "the key file is not the length slot 6 said; not installing a file that may be truncated";
		return false;
	}
	/* The record goes before the key: the other way round, a key that landed and a record write that then failed would
	 * leave the drive holding one key while the record named another, and a console switching back would keep the
	 * wrong one. Cleared first, any failure below leaves no record and the next start downloads again. */
	bool cleared = false;
	if (!RemoveSigningFile(SigningRecordPath(drive), cleared, error)) {
		return false;
	}
	std::error_code dirEc;
	fs::create_directories(SigningKeyPath(drive).parent_path(), dirEc); // a failure shows as the write's own
	if (!WriteFileAtomically(SigningKeyPath(drive), got.body)) {
		error = "the key slot 6 names could not be written to the drive";
		return false;
	}
	/* The stub record: where the key came from, nothing about what it is. The Drive's boot build adds the rest from
	 * the bytes and keeps these; `format` is the body's word, which its reader requires. */
	json11::Json::object stub{ { "format", identity["format"].string_value() }, { "file_id", fileId } };
	if (const std::string fileName = identity["file"]["fileName"].string_value(); !fileName.empty()) {
		stub["file_name"] = fileName;
	}
	if (const std::string imported = IsoUtcOf(identity["time_import"].number_value()); !imported.empty()) {
		stub["imported_at"] = imported;
	}
	if (!WriteFileAtomically(SigningRecordPath(drive), json11::Json(stub).dump())) {
		error = "the key is on the drive but its record could not be written";
		return false;
	}
	logging::Write(logging::Level::Info, "[Ignition] the key slot 6 names is on the drive; the Drive builds its identity at boot");
	return true;
}

// FD-8478: the Toolkit's SyncConfigSlot for a row, once per In-Session start. The DLL keeps no ETag between starts, so CM's
// body is read every time; a file that already holds it is not rewritten. True once the drive holds CM's body.
bool SyncConfigSlot(CmSession &session, const DriveFacts &drive, const mdd::slots::ConfigSlotRow &row) {
	const std::string name = "slot " + std::to_string(row.slot) + " (" + row.logName + ")";
	if (!mdd::slots::CmServesSlot(row, session.CmVersion(), drive.version, kVersionOrder)) {
		logging::Write(logging::Level::Info, "[Ignition] " + name + " not synced: CM " + session.CmVersion() + " or drive " + drive.version + " does not serve it");
		return false;
	}
	const auto slot = static_cast<cm_slot::Slot>(row.slot);
	const HttpResponse held = session.GetSlot(slot);
	if (!held.Ok()) {
		logging::Write(logging::Level::Warn, "[Ignition] " + name + " not synced: CM answered " + Describe(held));
		return false;
	}
	/* FD-8637 (Copilot review): a row with no drivePath keeps no body on the drive, and its path would resolve to the
	 * drive root -- DecideSlotApply with nothing held is always a Write, so this wrote CM's body over the root and
	 * failed every start. Slot 6 is such a row. The DLL does not install the key (it has no file store client, and the
	 * Toolkit and the Drive both do), so there is nothing here to apply: the row is read, acknowledged by its postback
	 * below, and left to them. */
	const bool bodyOnDrive = *row.drivePath != '\0';
	mdd::slots::SlotApplyDecision decision;
	bool write = false;
	if (bodyOnDrive) {
		const fs::path path = drive.root / fs::path(row.drivePath).make_preferred();
		decision = mdd::slots::DecideSlotApply(row, held.body, ReadFileBytes(path));
		if (decision.action == mdd::slots::SlotWrite::Fail) {
			logging::Write(logging::Level::Warn, "[Ignition] " + name + " not applied: " + decision.note);
			return false;
		}
		write = decision.action == mdd::slots::SlotWrite::Write;
		if (write) {
			std::error_code ec;
			fs::create_directories(path.parent_path(), ec); // a failure shows as the write's own
			if (!WriteFileAtomically(path, decision.text)) {
				logging::Write(logging::Level::Error, "[Ignition] " + name + " could not be written to the drive");
				return false;
			}
		}
		logging::Write(logging::Level::Info, "[Ignition] " + name + (write ? " written onto the drive" : " unchanged on the drive"));
	} else {
		/* Copilot review: the body still has to be a JSON object before it is acknowledged. DecideSlotApply is what
		 * checks that for a file-backed row, and this branch does not run it, so malformed JSON, a null or an array
		 * read as "synced" and went back as an empty postback once object_items() was done with it. */
		const json11::Json body = ParseJson(held.body);
		if (!body.is_object()) {
			logging::Write(logging::Level::Warn, "[Ignition] " + name + " not applied: CM's body is not a JSON object");
			return false;
		}
		/* FD-8637: what this row installs is the key its body names, not the body. In-Session runs from the drive, so
		 * it is the last chance to put the key there before the drive is carried somewhere with no Central Management. */
		if (row.slot == mdd::slots::kForensicSigningSlot) {
			std::string keyError;
			if (!InstallForensicSigningKey(session, drive, body, keyError)) {
				logging::Write(logging::Level::Error, "[Ignition] " + name + " not applied, not posted back: " + keyError);
				return false;
			}
		}
		decision.postback = held.body; // acknowledged as served, now that what it names is on the drive
		logging::Write(logging::Level::Info, "[Ignition] " + name + " keeps no body on the drive: its key is installed");
	}
	// FD-8732: every slot read and applied is posted back, whatever vPack CM stamped it with: CM stays Pending otherwise.
	const HttpResponse posted = session.PostbackSlot(slot, ParseJson(decision.postback).object_items());
	logging::Write(posted.Ok() ? logging::Level::Info : logging::Level::Warn,
			"[Ignition] " + name + " posted back to CM (its vPack " + VpackForLog(held) + ", drive " + drive.version + "): " + Describe(posted));
	return true;
}

// ---------------------------------------------------------------------------
// FD-8732.1: slots 1-3 at an In-Session start as one beat of the Toolkit's heartbeat takes them: each read once, applied,
// then posted back (never PUT)
// ---------------------------------------------------------------------------

constexpr char kMinVpackForEmptyVaultServers[] = "4.4.10"; // the Toolkit's kMinVpackVersionForEmptyVaultServers (FD-8032)
constexpr char kMinVpackForHashListSlot[] = "4.4.10"; // the Toolkit's kMinDriveVersionForHashList, against slot 1's vPack (FD-7920)
constexpr char kMinDriveVersionForPostback[] = "4.4.5"; // the Toolkit's: an older drive never acknowledges
constexpr char kMinDriveVersionForHashDatabase[] = "4.4.9"; // the Toolkit's DriveHashList::kMinDriveVersionForDatabase
constexpr std::size_t kNoMaxHashRows = 0; // the Toolkit's DriveHashList::kNoMaxEntries
constexpr char kSkipByHashList[] = "skip_by_hash_list";
constexpr std::size_t kMaxHashReason = 255; // the backend's CHECK(length(reason) <= 255), in characters
constexpr unsigned char kUtf8ContinuationMask = 0xC0;
constexpr unsigned char kUtf8ContinuationBits = 0x80;
constexpr unsigned char kUtf8LeadMin = 0xC0;
constexpr std::size_t kMd5HexLength = 32;
constexpr std::size_t kSha1HexLength = 40;
constexpr std::size_t kSha256HexLength = 64;
constexpr char kHashActionSafe[] = "safe";
constexpr char kHashActionUnsafe[] = "unsafe";
constexpr std::array<const char *, 3> kSqliteSidecars{ "-journal", "-wal", "-shm" };

// FD-8646: mdd-drive-backend's kCreateHashListSql (HashListDatabase.cpp, 4.4.9-4.4.12), as the Toolkit's DriveHashList copies it.
constexpr char kCreateHashListSql[] = R"SQL(
        CREATE TABLE hash_list(
            hash_type TEXT NOT NULL COLLATE NOCASE
                CHECK(hash_type IN ('md5', 'sha1', 'sha256')),
            hash TEXT NOT NULL COLLATE NOCASE
                CHECK(
                    hash NOT GLOB '*[^0-9a-f]*' AND (
                        (hash_type = 'md5' AND length(hash) = 32) OR
                        (hash_type = 'sha1' AND length(hash) = 40) OR
                        (hash_type = 'sha256' AND length(hash) = 64)
                    )
                ),
            file_name TEXT NOT NULL DEFAULT '' COLLATE NOCASE,
            reason TEXT NOT NULL DEFAULT '' CHECK(length(reason) <= 255),
            source TEXT NOT NULL CHECK(source IN ('ui', 'auto')),
            action TEXT NOT NULL DEFAULT 'safe' CHECK(action IN ('safe', 'unsafe')),
            updated_at INTEGER NOT NULL,
            PRIMARY KEY(hash_type, hash)
        ) WITHOUT ROWID
    )SQL";
constexpr char kCreateHashIndexSql[] = "CREATE INDEX IF NOT EXISTS idx_hash_list_updated_at ON hash_list(updated_at DESC, hash)";

// Why a slot's GET left nothing to apply, for the log; empty when CM served a JSON object.
std::string UnusableAnswer(const HttpResponse &held, const json11::Json &body) {
	if (!held.Ok()) {
		return "CM answered " + Describe(held);
	}
	return body.is_object() ? std::string() : "CM's body is not a JSON object";
}

void PostbackLogged(CmSession &session, const DriveFacts &drive, cm_slot::Slot slot, const std::string &name,
		const json11::Json::object &payload, const HttpResponse &held) {
	const HttpResponse posted = session.PostbackSlot(slot, payload);
	logging::Write(posted.Ok() ? logging::Level::Info : logging::Level::Warn,
			"[Ignition] " + name + " posted back to CM (its vPack " + VpackForLog(held) + ", drive " + drive.version + "): " + Describe(posted));
}

// The Toolkit's MergeAndSave: `from` merged over the file, written only when that changes it. A file that is there and
// cannot be read is left alone; a missing one is created.
bool MergeIntoJsonFile(const fs::path &path, const json11::Json::object &from) {
	std::error_code ec;
	const bool exists = fs::exists(path, ec);
	const auto current = exists ? ReadJsonObject(path) : std::optional<json11::Json::object>(json11::Json::object{});
	if (ec || !current) {
		return false;
	}
	const json11::Json::object merged = MergeJson(from, *current, kMergeDepth);
	return merged == *current || WriteFileAtomically(path, json11::Json(merged).dump());
}

// The Toolkit's AcceptVaultServersFromCm: an empty list from a vPack older than 4.4.10 is its default, not a removal.
bool AcceptVaultServers(const json11::Json &servers, const std::string &cmVpack) {
	return !servers.array_items().empty() || IsAtLeast(cmVpack, kMinVpackForEmptyVaultServers);
}

// The keys of CM's profile the drive keeps in configuration.json, taken out of `profile` (the Toolkit's
// ApplyCentralMgmtSettings): auto_pilot, log_level as general_settings.log_level, and vault_servers.
json11::Json::object TakeConfigurationKeys(json11::Json::object &profile, const std::string &cmVpack) {
	json11::Json::object configuration;
	if (const auto autoPilot = profile.find("auto_pilot"); autoPilot != profile.end()) {
		configuration["auto_pilot"] = autoPilot->second;
		profile.erase(autoPilot);
	}
	if (const auto level = profile.find("log_level"); level != profile.end()) {
		if (level->second.is_number()) { // merged into general_settings, so the drive's other keys there stay
			configuration["general_settings"] = json11::Json::object{ { "log_level", level->second } };
		}
		profile.erase(level);
	}
	if (const auto vault = profile.find("vault_servers"); vault != profile.end()) {
		if (AcceptVaultServers(vault->second, cmVpack)) {
			configuration["vault_servers"] = vault->second;
		} else {
			logging::Write(logging::Level::Info, "[Ignition] keeping the drive's MFT servers: an empty vault_servers from vPack " + (cmVpack.empty() ? std::string("none") : cmVpack) + " is its default, not a removal");
		}
		profile.erase(vault);
	}
	return configuration;
}

/* The Toolkit's ApplyCentralMgmtSettings: CM's OTP applied, its profile merged into settings.json, and the keys the drive
 * keeps in configuration.json merged there. All are written, as the Toolkit does; false when any failed. */
bool ApplyCmSettings(const DriveFacts &drive, const json11::Json::object &fromCm, const std::string &cmVpack) {
	const auto settings = ReadJsonObject(SettingsPath(drive.root));
	if (!settings) {
		logging::Write(logging::Level::Error, "[Ignition] settings.json cannot be read, CM's settings not applied");
		return false;
	}
	json11::Json::object profile = fromCm;
	KeepDriveStateOut(profile, drive);
	cm_settings_apply::KeepDriveOwnedFields(profile, json11::Json(*settings));
	const bool otpApplied = ApplyCmOtp(drive, fromCm);
	profile.erase("otp");
	profile.erase(kSkipByHashList); // hashes.db3 holds the list (slot 2, or the inline mirror); the Drive OS drops it too
	profile.erase("serial_number");
	if (!drive.serial.empty()) {
		profile["serial_number"] = drive.serial;
	}
	const json11::Json::object configuration = TakeConfigurationKeys(profile, cmVpack);
	const bool configured = configuration.empty() || MergeIntoJsonFile(drive.root / "configuration" / "configuration.json", configuration);
	const bool merged = MergeIntoJsonFile(SettingsPath(drive.root), profile);
	if (!configured) {
		logging::Write(logging::Level::Error, "[Ignition] CM's settings could not be written to configuration.json");
	}
	if (!merged) {
		logging::Write(logging::Level::Error, "[Ignition] CM's settings could not be written to settings.json");
	}
	return configured && merged && otpApplied;
}

// The backend's CHECK, as the Toolkit's HashTypeFor: lower-case hex, with a length its hash_type agrees with.
std::string HashTypeOf(const std::string &hash) {
	if (hash.empty() || hash.find_first_not_of("0123456789abcdef") != std::string::npos) {
		return {};
	}
	switch (hash.size()) {
		case kMd5HexLength:
			return "md5";
		case kSha1HexLength:
			return "sha1";
		case kSha256HexLength:
			return "sha256";
		default:
			return {};
	}
}

/* The rows a mirror never deletes: every hash of settings\whitelist.csv (the Toolkit's ProvisionedHashes; a hash is its
 * first column, quoted or not) and those the Drive OS still owes CM (its whitelist_pending_cm.json exemption). */
std::unordered_set<std::string> ProvisionedHashes(const fs::path &driveRoot) {
	std::unordered_set<std::string> hashes;
	const std::string csv = ReadFileBytes(driveRoot / "settings" / "whitelist.csv").value_or(std::string());
	for (std::size_t start = 0; start < csv.size();) {
		std::size_t end = csv.find('\n', start);
		end = (end == std::string::npos) ? csv.size() : end;
		const std::string line = csv.substr(start, end - start);
		std::string hash = TrimAscii(line.substr(0, line.find(',')));
		if (hash.size() > 1 && hash.front() == '"' && hash.back() == '"') {
			hash = hash.substr(1, hash.size() - 2);
		}
		hash = ToLowerAscii(hash);
		if (!HashTypeOf(hash).empty()) {
			hashes.insert(hash);
		}
		start = end + 1;
	}
	const auto pending = ReadJsonObject(driveRoot / "configuration" / "whitelist_pending_cm.json");
	for (const json11::Json &hash : json11::Json(pending.value_or(json11::Json::object{}))["pending_cm_hashes"].array_items()) {
		if (!hash.string_value().empty()) {
			hashes.insert(ToLowerAscii(hash.string_value()));
		}
	}
	return hashes;
}

// The Toolkit's HoldsNoHashDatabase: no hashes.db3, or an empty one, in a settings folder this can see.
bool HoldsNoHashDatabase(const fs::path &path) {
	std::error_code ec;
	if (!fs::is_directory(path.parent_path(), ec)) {
		return false;
	}
	if (!fs::exists(path, ec)) {
		return !ec;
	}
	const auto size = fs::file_size(path, ec);
	return !ec && size == 0;
}

void RemoveWithSidecars(const fs::path &path) {
	std::error_code ec;
	fs::remove(path, ec);
	for (const char *suffix : kSqliteSidecars) {
		fs::remove(fs::path(path) += suffix, ec);
	}
}

// The Toolkit's CreateEmptyDatabase: built whole beside the drive's path and moved over it. Empty when created.
std::string CreateEmptyHashDatabase(const fs::path &path) {
	for (const char *suffix : kSqliteSidecars) {
		std::error_code ec;
		if (fs::exists(fs::path(path) += suffix, ec) || ec) {
			return "a journal beside it may still hold rows, left for the Drive OS to recover on boot";
		}
	}
	const fs::path staging = fs::path(path) += ".part";
	RemoveWithSidecars(staging); // a hot journal from a staging cut short would be rolled back into this one
	std::string error;
	{
		SqliteDatabase db;
		const std::string sql = std::string("PRAGMA journal_mode=DELETE; BEGIN; ") + kCreateHashListSql + "; " + kCreateHashIndexSql +
				"; PRAGMA user_version = " + std::to_string(kHashListSchemaVersion) + "; COMMIT;";
		if (sqlite3_open_v2(staging.u8string().c_str(), &db.handle, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK ||
				sqlite3_exec(db.handle, sql.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK) {
			error = db.handle != nullptr ? sqlite3_errmsg(db.handle) : "it cannot be created";
		}
	}
	std::error_code ec;
	if (error.empty()) {
		fs::rename(staging, path, ec);
		error = ec ? "the new database could not be moved into place" : std::string();
	}
	if (!error.empty()) {
		RemoveWithSidecars(staging);
	}
	return error;
}

struct HashEntry {
	std::string hashType;
	std::string hash;
	std::string fileName;
	std::string reason;
	std::string action;
	sqlite3_int64 updatedAt = 0;
};

struct HashMirrorCounts {
	std::size_t written = 0; // inserted or changed
	std::size_t deleted = 0;
	std::size_t exempted = 0;
	std::size_t malformed = 0;
	std::size_t dropped = 0; // past the ceiling
};

// `text` cut to `maxChars` characters as SQLite's length() counts them for the backend's CHECK: a lead byte takes the
// continuation bytes after it, any other byte is one character. Never cut inside a character.
std::string TruncateUtf8(const std::string &text, std::size_t maxChars) {
	std::size_t characters = 0;
	std::size_t i = 0;
	while (i < text.size()) {
		if (characters == maxChars) {
			return text.substr(0, i);
		}
		const auto lead = static_cast<unsigned char>(text[i++]);
		while (lead >= kUtf8LeadMin && i < text.size() && (static_cast<unsigned char>(text[i]) & kUtf8ContinuationMask) == kUtf8ContinuationBits) {
			++i;
		}
		++characters;
	}
	return text;
}

/* CM's rows as the backend stores them. A hash CM has is never deleted, even one this schema cannot store; a row past
 * `maxRows` (the Toolkit's inline ceiling) is dropped and not CM's, so the drive's list ends at the bound. */
std::vector<HashEntry> HashEntriesOf(const json11::Json::array &rows, std::size_t maxRows, std::unordered_set<std::string> &cmHashes,
		HashMirrorCounts &counts) {
	std::vector<HashEntry> entries;
	entries.reserve(rows.size());
	for (const json11::Json &row : rows) {
		if (maxRows != kNoMaxHashRows && entries.size() >= maxRows) {
			++counts.dropped;
			continue;
		}
		HashEntry entry;
		entry.hash = ToLowerAscii(row["hash"].string_value());
		entry.hashType = HashTypeOf(entry.hash);
		entry.fileName = row["file_name"].string_value();
		entry.reason = TruncateUtf8(row["skip_reason"].string_value(), kMaxHashReason);
		entry.action = row["action"].string_value();
		entry.updatedAt = static_cast<sqlite3_int64>(row["date_added"].number_value() / kMillisecondsPerSecond);
		if (!entry.hash.empty()) {
			cmHashes.insert(entry.hash);
		}
		if (entry.hashType.empty() || (entry.action != kHashActionSafe && entry.action != kHashActionUnsafe)) {
			++counts.malformed;
			continue;
		}
		entries.push_back(std::move(entry));
	}
	return entries;
}

bool BindText(sqlite3_stmt *statement, int index, const std::string &value) {
	return sqlite3_bind_text(statement, index, value.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK;
}

/* The Toolkit's upsert: CM rows are the backend's 'ui' source, and a row's name is kept when CM sends none. A row that
 * already says what CM says is not rewritten, so a start whose list did not change writes nothing to the drive. */
bool UpsertHashRows(sqlite3 *db, const std::vector<HashEntry> &entries, HashMirrorCounts &counts) {
	SqliteStatement upsert;
	if (sqlite3_prepare_v2(db,
				"INSERT INTO hash_list(hash_type, hash, file_name, reason, source, action, updated_at) VALUES(?1, ?2, ?3, ?4, 'ui', ?5, ?6) "
				"ON CONFLICT(hash_type, hash) DO UPDATE SET "
				"file_name = CASE WHEN excluded.file_name <> '' THEN excluded.file_name ELSE hash_list.file_name END, "
				"reason = excluded.reason, source = excluded.source, action = excluded.action, updated_at = excluded.updated_at "
				"WHERE hash_list.reason IS NOT excluded.reason OR hash_list.source IS NOT excluded.source "
				"OR hash_list.action IS NOT excluded.action OR hash_list.updated_at IS NOT excluded.updated_at "
				"OR (excluded.file_name <> '' AND hash_list.file_name IS NOT excluded.file_name COLLATE BINARY)",
				-1, &upsert.handle, nullptr) != SQLITE_OK) {
		return false;
	}
	for (const HashEntry &entry : entries) {
		sqlite3_reset(upsert.handle);
		if (!BindText(upsert.handle, 1, entry.hashType) || !BindText(upsert.handle, 2, entry.hash) || !BindText(upsert.handle, 3, entry.fileName) ||
				!BindText(upsert.handle, 4, entry.reason) || !BindText(upsert.handle, 5, entry.action) ||
				sqlite3_bind_int64(upsert.handle, 6, entry.updatedAt) != SQLITE_OK || sqlite3_step(upsert.handle) != SQLITE_DONE) {
			return false;
		}
		counts.written += static_cast<std::size_t>(sqlite3_changes(db));
	}
	return true;
}

// The Toolkit's delete pass: every row CM does not have goes, unless it was provisioned.
bool DeleteHashRowsCmDropped(sqlite3 *db, const std::unordered_set<std::string> &cmHashes, HashMirrorCounts &counts, const fs::path &driveRoot) {
	const std::unordered_set<std::string> provisioned = ProvisionedHashes(driveRoot);
	std::vector<std::pair<std::string, std::string>> doomed;
	{
		SqliteStatement local;
		if (sqlite3_prepare_v2(db, "SELECT hash_type, hash FROM hash_list", -1, &local.handle, nullptr) != SQLITE_OK) {
			return false;
		}
		int step = sqlite3_step(local.handle);
		for (; step == SQLITE_ROW; step = sqlite3_step(local.handle)) {
			const std::string hash = ToLowerAscii(DriveOtpDatabase::ColumnText(local.handle, 1));
			if (cmHashes.count(hash) != 0) {
				continue;
			}
			if (provisioned.count(hash) != 0) {
				++counts.exempted;
				continue;
			}
			doomed.emplace_back(DriveOtpDatabase::ColumnText(local.handle, 0), hash);
		}
		if (step != SQLITE_DONE) {
			return false;
		}
	}
	SqliteStatement remove;
	if (sqlite3_prepare_v2(db, "DELETE FROM hash_list WHERE hash_type = ?1 AND hash = ?2", -1, &remove.handle, nullptr) != SQLITE_OK) {
		return false;
	}
	for (const auto &[hashType, hash] : doomed) {
		sqlite3_reset(remove.handle);
		if (!BindText(remove.handle, 1, hashType) || !BindText(remove.handle, 2, hash) || sqlite3_step(remove.handle) != SQLITE_DONE) {
			return false;
		}
		++counts.deleted;
	}
	return true;
}

// An existing hashes.db3 this build writes (schema v2, a hash_list table), opened read-write. Empty when open.
std::string OpenHashDatabase(const fs::path &path, SqliteDatabase &db) {
	SqliteStatement version;
	if (sqlite3_open_v2(path.u8string().c_str(), &db.handle, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK ||
			sqlite3_prepare_v2(db.handle, "PRAGMA user_version", -1, &version.handle, nullptr) != SQLITE_OK ||
			sqlite3_step(version.handle) != SQLITE_ROW) {
		return db.handle != nullptr ? sqlite3_errmsg(db.handle) : "hashes.db3 cannot be opened";
	}
	const int schema = sqlite3_column_int(version.handle, 0);
	if (schema != kHashListSchemaVersion || !HasTable(db.handle, "hash_list")) {
		return "hashes.db3 is schema v" + std::to_string(schema) + ", this build writes v" + std::to_string(kHashListSchemaVersion);
	}
	return {};
}

/* The Toolkit's DriveHashList::MirrorRows, in one transaction so a failure leaves the drive's list as it was; the drive's
 * provisioned rows are never deleted. Empty when mirrored, else why not. */
std::string MirrorHashList(const DriveFacts &drive, const json11::Json::array &rows, std::size_t maxRows) {
	const fs::path path = drive.root / "settings" / "hashes.db3";
	if (HoldsNoHashDatabase(path)) {
		if (rows.empty()) {
			return {}; // no list on the drive is CM's empty one already (the Toolkit's PushHashList rule)
		}
		if (!IsAtLeast(drive.version, kMinDriveVersionForHashDatabase)) { // FD-8646: the Drive OS makes it from 4.4.9
			return "the drive has no Skip by Hash database, and drive " + drive.version + " predates one";
		}
		const std::string created = CreateEmptyHashDatabase(path);
		if (!created.empty()) {
			return "the drive has no Skip by Hash database yet, and one could not be created: " + created;
		}
		logging::Write(logging::Level::Info, "[Ignition] the drive had no Skip by Hash database: created an empty one at schema v2");
	}
	SqliteDatabase db;
	if (std::string error = OpenHashDatabase(path, db); !error.empty()) {
		return error;
	}
	HashMirrorCounts counts;
	std::unordered_set<std::string> cmHashes;
	const std::vector<HashEntry> entries = HashEntriesOf(rows, maxRows, cmHashes, counts);
	const auto exec = [&db](const char *sql) { return sqlite3_exec(db.handle, sql, nullptr, nullptr, nullptr) == SQLITE_OK; };
	std::string error;
	if (!exec("BEGIN IMMEDIATE") || !UpsertHashRows(db.handle, entries, counts) ||
			!DeleteHashRowsCmDropped(db.handle, cmHashes, counts, drive.root) || !exec("COMMIT")) {
		error = sqlite3_errmsg(db.handle);
		exec("ROLLBACK");
	}
	exec("PRAGMA wal_checkpoint(TRUNCATE)"); // no hashes.db3-wal left behind on a drive about to be unplugged
	if (!error.empty()) {
		return error;
	}
	logging::Write(logging::Level::Info, "[Ignition] CM's Skip by Hash list mirrored onto the drive: " + std::to_string(counts.written) + " written, " + std::to_string(counts.deleted) + " deleted, " + std::to_string(counts.exempted) + " provisioned kept, " + std::to_string(counts.malformed) + " malformed, " + std::to_string(counts.dropped) + " past the ceiling");
	return {};
}

// The Toolkit's GetHashList: a file reference (the no-list one included) or the rows inline. nullopt for anything that
// cannot be read, since an empty list applied on a failed read would delete the drive's.
std::optional<json11::Json::array> HashRowsOf(CmSession &session, const json11::Json &body, std::string &error) {
	const json11::Json &reference = body["skip_by_hash_file"];
	if (!reference.is_object()) {
		if (body[kSkipByHashList].is_array()) {
			return body[kSkipByHashList].array_items();
		}
		error = "CM's body holds neither a list nor a file reference";
		return std::nullopt;
	}
	const std::string fileId = reference["fileID"].string_value();
	if (cm_slot_logic::IsNoListReference(reference)) {
		return json11::Json::array{};
	}
	if (fileId.empty()) {
		error = "it names a file with no id";
		return std::nullopt;
	}
	const HttpResponse file = session.DownloadFile(fileId);
	if (!file.Ok()) {
		error = "the file it names did not download (" + Describe(file) + ")";
		return std::nullopt;
	}
	const json11::Json content = ParseJson(file.body);
	if (content.is_array()) {
		return content.array_items();
	}
	if (content[kSkipByHashList].is_array()) {
		return content[kSkipByHashList].array_items();
	}
	error = "the file it names holds neither a list nor a list object";
	return std::nullopt;
}

// The Toolkit's ProcessReport::InlineHashList: whether slot 1 carried the Skip by Hash list, and whether the drive took it.
enum class InlineHashList {
	NotPresent,
	Applied,
	Failed,
};

// Where slot 1 leaves the Skip by Hash list: the Toolkit's `inline_applied`, plus a slot 1 the drive did not take.
enum class SlotOneList {
	InSlotTwo, // slot 1 taken, and the list is slot 2's
	Taken, // slot 1 carried the list, and the drive took it
	Unknown, // slot 1 not taken where it may hold the live list: slot 2 is not mirrored over it
};

// The Toolkit's ApplyInlineHashList: slot 1's own list mirrored with the inline ceiling.
InlineHashList ApplyInlineHashList(const DriveFacts &drive, const json11::Json &body) {
	const json11::Json &rows = body[kSkipByHashList];
	if (!rows.is_array()) {
		return InlineHashList::NotPresent;
	}
	if (const std::string error = MirrorHashList(drive, rows.array_items(), kInlineHashListMaxRows); !error.empty()) {
		logging::Write(logging::Level::Warn, "[Ignition] CM's inline Skip by Hash list not applied: " + error);
		return InlineHashList::Failed;
	}
	return InlineHashList::Applied;
}

// Slot 1 posted back as the drive now holds it; a drive before 4.4.5 never acknowledges (the Toolkit's ShouldPostback).
void PostBackSettings(CmSession &session, const DriveFacts &drive, const HttpResponse &held) {
	const std::string name = "slot 1 (settings)";
	if (!IsAtLeast(drive.version, kMinDriveVersionForPostback)) {
		logging::Write(logging::Level::Info, "[Ignition] " + name + " not posted back: drive " + drive.version + " never acknowledges");
		return;
	}
	const auto payload = BuildSettingsPayload(drive, std::nullopt, session.CmVersion());
	if (!payload) {
		logging::Write(logging::Level::Warn, "[Ignition] settings.json cannot be read, " + name + " not posted back");
		return;
	}
	PostbackLogged(session, drive, cm_slot::Slot::Settings, name, *payload, held);
}

/* FD-8732.1: the Toolkit's SyncSettings for one beat. CM's slot 1 is merged onto the drive; the list it carries is
 * mirrored where CM keeps the list there (no slots 2-4, or a vPack before 4.4.10, FD-7920); then it is posted back. */
SlotOneList SyncSettingsSlot(CmSession &session, const DriveFacts &drive, bool slotsServed) {
	const std::string name = "slot 1 (settings)";
	const HttpResponse held = session.GetSlot(cm_slot::Slot::Settings);
	const json11::Json body = ParseJson(held.body);
	if (const std::string unusable = UnusableAnswer(held, body); !unusable.empty()) {
		logging::Write(logging::Level::Warn, "[Ignition] " + name + " not synced: " + unusable);
		return SlotOneList::Unknown;
	}
	const std::string vpack = VpackOf(held).empty() ? drive.version : VpackOf(held); // the Toolkit's VpackOr
	const bool listInSlotOne = !slotsServed || !IsAtLeast(vpack, kMinVpackForHashListSlot);
	if (!ApplyCmSettings(drive, body.object_items(), VpackOf(held))) {
		logging::Write(logging::Level::Warn, "[Ignition] " + name + " not applied, not posted back");
		return listInSlotOne ? SlotOneList::Unknown : SlotOneList::InSlotTwo;
	}
	logging::Write(logging::Level::Info, "[Ignition] CM's " + name + " merged onto the drive");
	const InlineHashList inlineList = listInSlotOne ? ApplyInlineHashList(drive, body) : InlineHashList::NotPresent;
	if (inlineList == InlineHashList::Failed) {
		logging::Write(logging::Level::Warn, "[Ignition] " + name + " not posted back: the list it carries is not on the drive");
		return SlotOneList::Unknown;
	}
	PostBackSettings(session, drive, held);
	return inlineList == InlineHashList::Applied ? SlotOneList::Taken : SlotOneList::InSlotTwo;
}

/* FD-8732.1: slot 2 as the Toolkit's SyncHashList and SyncNoListReference take it, except the postback: CM's body goes
 * back as served (a bare array as {skip_by_hash_list}), not as the new upload the Toolkit would make every start. */
void SyncHashListSlot(CmSession &session, const DriveFacts &drive, SlotOneList slotOne = SlotOneList::InSlotTwo) {
	const std::string name = "slot 2 (Skip by Hash)";
	if (slotOne == SlotOneList::Unknown) {
		logging::Write(logging::Level::Info, "[Ignition] " + name + " not synced: slot 1, which may hold the live list, was not taken");
		return;
	}
	const HttpResponse held = session.GetSlot(cm_slot::Slot::HashList);
	const json11::Json served = ParseJson(held.body);
	// The Toolkit's GetHashList also takes a bare array, the shape another writer of the slot may leave.
	const json11::Json body = served.is_array() ? json11::Json(json11::Json::object{ { kSkipByHashList, served } }) : served;
	if (const std::string unusable = UnusableAnswer(held, body); !unusable.empty()) {
		logging::Write(logging::Level::Warn, "[Ignition] " + name + " not synced: " + unusable);
		return;
	}
	if (slotOne == SlotOneList::Taken) { // the Toolkit acknowledges slot 2 after an inline apply; nothing is mirrored over it
		PostbackLogged(session, drive, cm_slot::Slot::HashList, name + ", its list taken from slot 1,", body.object_items(), held);
		return;
	}
	std::string error;
	const auto rows = HashRowsOf(session, body, error);
	if (rows) {
		error = MirrorHashList(drive, *rows, kNoMaxHashRows);
	}
	if (!rows || !error.empty()) {
		logging::Write(logging::Level::Warn, "[Ignition] " + name + " not applied, not posted back: " + error);
		return;
	}
	PostbackLogged(session, drive, cm_slot::Slot::HashList, name, body.object_items(), held);
}

// FD-8732.1: slot 3 as the Toolkit's SyncKioskSettings and the Drive OS take it: nothing on the drive reads it, so CM's
// body is acknowledged as served.
void SyncKioskSlot(CmSession &session, const DriveFacts &drive) {
	const std::string name = "slot 3 (kiosk)";
	const HttpResponse held = session.GetSlot(cm_slot::Slot::Kiosk);
	const json11::Json body = ParseJson(held.body);
	if (const std::string unusable = UnusableAnswer(held, body); !unusable.empty()) {
		logging::Write(logging::Level::Warn, "[Ignition] " + name + " not synced: " + unusable);
		return;
	}
	PostbackLogged(session, drive, cm_slot::Slot::Kiosk, name, body.object_items(), held);
}

// FD-8732.1: slots 1-3 never stop the start: what one of them throws is logged, and the start goes on with `fallback`.
template <typename Result, typename Sync>
Result SyncAside(const char *slot, Result fallback, Sync &&sync) {
	try {
		return sync();
	} catch (const std::exception &e) {
		logging::Write(logging::Level::Error, std::string("[Ignition] ") + slot + " not synced: " + e.what());
	}
	return fallback;
}

} // namespace

bool PublishDriveSlots(const DriveFacts &drive, CmSession &session, mdd::slots::SlotPublishCase configSlots, std::string &error) {
	if (!CmServesDriveSlots(session.CmVersion(), drive.version)) {
		logging::Write(logging::Level::Info, "[Ignition] CM " + session.CmVersion() + " or drive " + drive.version + " predates slots 2-4, the Skip by Hash list rides in slot 1");
	} else if (!(PublishHashList(session, drive, error) && PublishKiosk(session, drive, error) && PublishInSession(session, drive, error))) {
		return false;
	}
	// FD-8478: the slot table's rows, each behind its own gate.
	for (const mdd::slots::ConfigSlotRow &row : mdd::slots::ConfigSlotTable()) {
		if (!PublishConfigSlot(session, drive, row, configSlots, error)) {
			return false;
		}
	}
	return true;
}

void AddInlineHashList(json11::Json::object &payload, const DriveFacts &drive, const std::string &cmVersion) {
	if (CmServesDriveSlots(cmVersion, drive.version)) {
		return;
	}
	HashList list = ReadHashList(drive.root);
	if (list.state != cm_slot_logic::HashDbState::Readable) {
		return; // a list that cannot be read is left out, never sent as one that skips nothing
	}
	if (list.rows.size() > kInlineHashListMaxRows) {
		list.rows.resize(kInlineHashListMaxRows);
	}
	payload["skip_by_hash_list"] = list.rows;
}

bool SyncInSessionSlot(const DriveFacts &drive, const CmTarget &target, const IgnitionProgress &progress) {
	if (progress) {
		progress("Syncing the In-Session settings with Central Management");
	}
	std::string reason;
	std::optional<CmSession> session = ConnectToCm(drive, target, reason);
	if (!session) {
		logging::Write(logging::Level::Warn, "[Ignition] In-Session settings not synced, could not connect to CM: " + reason);
		return false;
	}
	// FD-8732.1: one beat of the Toolkit's heartbeat: slot 1 on every drive, slots 2-4 where CM and the drive have them,
	// the table's rows behind their own gates. A change made on CM is acknowledged without waiting for the drive to boot.
	const bool slotsServed = CmServesDriveSlots(session->CmVersion(), drive.version);
	const SlotOneList slotOne = SyncAside("slot 1", SlotOneList::Unknown, [&]() { return SyncSettingsSlot(*session, drive, slotsServed); });
	if (slotsServed) {
		SyncAside("slot 2", true, [&]() { SyncHashListSlot(*session, drive, slotOne); return true; });
		SyncAside("slot 3", true, [&]() { SyncKioskSlot(*session, drive); return true; });
	}
	// FD-8478: each row behind its own gate; a row that fails is only logged and leaves slot 4's outcome alone.
	for (const mdd::slots::ConfigSlotRow &row : mdd::slots::ConfigSlotTable()) {
		SyncConfigSlot(*session, drive, row);
	}
	if (!slotsServed) {
		logging::Write(logging::Level::Info, "[Ignition] CM " + session->CmVersion() + " or drive " + drive.version + " predates In-Session settings, slot 4 not synced");
		return false;
	}
	const HttpResponse held = session->GetSlot(cm_slot::Slot::InSession);
	const json11::Json body = ParseJson(held.body);
	if (!held.Ok() || !body.is_object()) {
		logging::Write(logging::Level::Warn, "[Ignition] CM's In-Session settings could not be read (" + Describe(held) + ")");
		return false;
	}
	bool applied = false;
	if (!ApplyInSessionSettings(drive.root, body.object_items(), &applied)) {
		return false;
	}
	if (applied) {
		PostbackInSession(*session, drive, VpackForLog(held)); // FD-8732: always once applied, as every row
	}
	return true;
}

} // namespace ignition
} // namespace MetadefenderDriveShared
