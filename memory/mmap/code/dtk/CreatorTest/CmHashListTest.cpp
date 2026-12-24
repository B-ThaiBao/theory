#include "pch.h"

/* FD-8417: Central Management slot 2 (the Skip by Hash list) as an enrollment brings it down onto a drive CM already holds
 * at 4.4.10, against a FakeCm. The slot can be the list itself (an array, or {"skip_by_hash_list": [...]}) or a reference
 * to a file in CM's store holding either shape; what CM answers otherwise -- a body that is neither, a reference without
 * an id, a file that is neither -- is a failure that leaves the drive's own list untouched, and a reference to a file CM
 * no longer has is a missing slot, taken as an empty list (FD-5895). */

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <SQLiteCpp/SQLiteCpp.h>

#include "DriveHashList.h"
#include "Fusion/Fusion.h"
#include "utils.h"

#include "fakes/FakeCm.h"
#include "fakes/FakeDrive.h"

using namespace fake;
using namespace std::chrono_literals;

namespace {

const std::string kCmHash(64, 'c');
const std::string kDriveHash(64, 'd');

json11::Json Row(const std::string &hash, const std::string &name)
{
	return json11::Json::object{ { "hash", hash }, { "file_name", name }, { "skip_reason", "approved by IT" },
		{ "action", "safe" }, { "date_added", 1700000000000.0 } };
}

std::string Upper(std::string s)
{
	for (auto &c : s)
		c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
	return s;
}

class CmHashListSlot : public ::testing::Test {
protected:
	FakeDrive drive;
	FakeCm cm;
	ProcessReport report;

	void SetUp() override
	{
		drive.AddHash(kDriveHash, "added-on-the-drive.exe");
		report.SetMDDrivePhysicalDisk(drive.Disk());
		report.SetHeartbeatInterval(100ms);
	}
	void TearDown() override { report.StopSyncSettings(); }

	const std::string &Dep() const { return drive.Info().deploymentId; }
	// CM holding this drive at 4.4.10 (the drive keeps CM's settings), slot 2 answering `slot2`.
	void CmHoldsTheDrive(const json11::Json &slot2)
	{
		auto settings = FakeDrive::FactorySettings("4.4.10").object_items();
		settings["serial_number"] = drive.Info().serial;
		cm.SetSlot(Dep(), 1, settings, "4.4.10");
		cm.SetSlot(Dep(), 2, slot2, "4.4.10");
		cm.SetSlot(Dep(), 3, json11::Json::object{ { "kiosk", json11::Json::array{} }, { "wifi", json11::Json::array{} } }, "4.4.10");
		cm.SetSlot(Dep(), 4, json11::Json::object{ { "scan_timeout", 30 } }, "4.4.10");
		cm.SetRecordedVersion(Dep(), "4.4.10");
	}
	json11::Json FileReference(const json11::Json &content)
	{
		const auto id = cm.AddFile(Dep(), content);
		return json11::Json::object{ { "skip_by_hash_file", json11::Json::object{ { "fileID", id },
			{ "fileSize", static_cast<double>(content.dump().size()) } } } };
	}
	json11::Json Enroll()
	{
		return report.EnrollDrive(json11::Json::object{ { "url", cm.Url() },
			{ "registration_code", cm.Config().registrationCode }, { "auto_sync_report_after_scan", false } });
	}
	bool DriveHolds(const std::string &hash) const
	{
		for (const auto &row : DriveHashList::ReadRows(drive.DosDrive()).rows) {
			if (row["hash"].string_value() == Upper(hash))
				return true;
		}
		return false;
	}
};

} // namespace

TEST_F(CmHashListSlot, ASlotThatIsTheListItselfIsWrittenOntoTheDrive)
{
	CmHoldsTheDrive(json11::Json::array{ Row(kCmHash, "from-cm.msi") });

	const auto enrolled = Enroll();

	ASSERT_TRUE(enrolled["successful"].bool_value()) << enrolled.dump();
	EXPECT_TRUE(DriveHolds(kCmHash));
	EXPECT_FALSE(DriveHolds(kDriveHash)) << "the drive mirrors CM's list";
}

TEST_F(CmHashListSlot, ASlotHoldingAListObjectIsWrittenOntoTheDrive)
{
	CmHoldsTheDrive(json11::Json::object{ { "skip_by_hash_list", json11::Json::array{ Row(kCmHash, "from-cm.msi") } } });

	const auto enrolled = Enroll();

	ASSERT_TRUE(enrolled["successful"].bool_value()) << enrolled.dump();
	EXPECT_TRUE(DriveHolds(kCmHash));
}

TEST_F(CmHashListSlot, AFileHoldingABareListIsWrittenOntoTheDrive)
{
	CmHoldsTheDrive(FileReference(json11::Json::array{ Row(kCmHash, "from-cm.msi") }));

	const auto enrolled = Enroll();

	ASSERT_TRUE(enrolled["successful"].bool_value()) << enrolled.dump();
	EXPECT_TRUE(DriveHolds(kCmHash));
}

TEST_F(CmHashListSlot, ASlotThatIsNeitherAListNorAReferenceFailsTheEnrollment)
{
	CmHoldsTheDrive(json11::Json::object{ { "something_else", 1 } });

	const auto enrolled = Enroll();

	EXPECT_FALSE(enrolled["successful"].bool_value());
	EXPECT_NE(enrolled["error"].string_value().find("neither a list nor a file reference"), std::string::npos) << enrolled.dump();
	EXPECT_TRUE(DriveHolds(kDriveHash)) << "the drive's own list is left as it was";
}

TEST_F(CmHashListSlot, AReferenceWithoutAnIdFailsTheEnrollment)
{
	CmHoldsTheDrive(json11::Json::object{ { "skip_by_hash_file", json11::Json::object{ { "fileID", "" }, { "fileSize", 120 } } } });

	const auto enrolled = Enroll();

	EXPECT_FALSE(enrolled["successful"].bool_value());
	EXPECT_NE(enrolled["error"].string_value().find("with no id"), std::string::npos) << enrolled.dump();
	EXPECT_TRUE(DriveHolds(kDriveHash));
}

TEST_F(CmHashListSlot, AFileThatIsNeitherShapeFailsTheEnrollment)
{
	CmHoldsTheDrive(FileReference(json11::Json::object{ { "rows", 3 } }));

	const auto enrolled = Enroll();

	EXPECT_FALSE(enrolled["successful"].bool_value());
	EXPECT_NE(enrolled["error"].string_value().find("neither a list nor a list object"), std::string::npos) << enrolled.dump();
	EXPECT_TRUE(DriveHolds(kDriveHash));
}

// FD-5895: the slot names a file CM no longer has -- the slot is missing, applied as an empty list, and the drive's list
// is published back so CM stops pointing at nothing.
TEST_F(CmHashListSlot, AReferenceToAFileCmNoLongerHasEmptiesTheList)
{
	CmHoldsTheDrive(json11::Json::object{ { "skip_by_hash_file", json11::Json::object{ { "fileID", "gone-0001" }, { "fileSize", 120 } } } });

	const auto enrolled = Enroll();

	ASSERT_TRUE(enrolled["successful"].bool_value()) << enrolled.dump();
	EXPECT_FALSE(DriveHolds(kDriveHash)) << "missing is applied as an empty list";
	EXPECT_NE(cm.GetSlot(Dep(), 2).body["skip_by_hash_file"]["fileID"].string_value(), "gone-0001") << "and the slot is put back";
}

// FD-8646: a drive CM holds at 4.4.10 that has not booted since it was flashed takes CM's list into a new hashes.db3.
TEST_F(CmHashListSlot, AListOntoANeverBootedDriveIsWrittenIntoANewDatabase)
{
	ASSERT_TRUE(std::filesystem::remove(DriveHashList::HashDatabasePath(drive.DosDrive())));
	CmHoldsTheDrive(FileReference(json11::Json::array{ Row(kCmHash, "from-cm.msi") }));

	const auto enrolled = Enroll();

	ASSERT_TRUE(enrolled["successful"].bool_value()) << enrolled.dump();
	EXPECT_TRUE(DriveHolds(kCmHash));
}

namespace {

FakeDrive::Options NeverBooted()
{
	FakeDrive::Options options;
	options.withHashDatabase = false;
	return options;
}

} // namespace

// FD-8646: what DTK gives a never-booted drive is the backend's v2 table, whole, as SMC gives an image.
TEST(DriveHashListCreate, ANeverBootedDriveGetsTheBackendsTable)
{
	FakeDrive drive(NeverBooted());
	const auto path = DriveHashList::HashDatabasePath(drive.DosDrive());

	const auto mirrored = DriveHashList::MirrorRows(
		drive.DosDrive(), json11::Json::array{ Row(kCmHash, "from-cm.msi") }, {}, DriveHashList::kNoMaxEntries, "4.4.11");

	ASSERT_TRUE(mirrored.ok) << mirrored.error;
	EXPECT_EQ(mirrored.upserted, 1u);
	SQLite::Database db(path, SQLite::OPEN_READONLY);
	EXPECT_EQ(db.execAndGet("PRAGMA user_version").getInt(), DriveHashList::kSupportedSchemaVersion);
	EXPECT_EQ(db.execAndGet("PRAGMA journal_mode").getString(), "delete") << "mdproxy opens it read-only";
	const std::string table = db.execAndGet("SELECT sql FROM sqlite_master WHERE name = 'hash_list'").getString();
	EXPECT_NE(table.find("hash TEXT NOT NULL COLLATE NOCASE"), std::string::npos) << table;
	EXPECT_NE(table.find("WITHOUT ROWID"), std::string::npos) << table;
	EXPECT_EQ(db.execAndGet("SELECT count(*) FROM sqlite_master WHERE name = 'idx_hash_list_updated_at'").getInt(), 1);
	EXPECT_FALSE(std::filesystem::exists(path + ".part")) << "the staging file was left on the drive";
}

TEST(DriveHashListCreate, AnEmptyFileIsReplaced)
{
	FakeDrive drive(NeverBooted());
	const auto path = DriveHashList::HashDatabasePath(drive.DosDrive());
	std::ofstream(path, std::ios::binary).close();

	const auto mirrored = DriveHashList::MirrorRows(drive.DosDrive(), json11::Json::array{}, {}, DriveHashList::kNoMaxEntries, "4.4.10");

	ASSERT_TRUE(mirrored.ok) << mirrored.error;
	EXPECT_TRUE(DriveHashList::ReadRows(drive.DosDrive()).ok);
}

// MDD migrates a schema it knows on boot: DTK never touches one it does not (FD-7888).
TEST(DriveHashListCreate, ADatabaseAtAnotherSchemaIsLeftAlone)
{
	FakeDrive drive(NeverBooted());
	const auto path = DriveHashList::HashDatabasePath(drive.DosDrive());
	{
		SQLite::Database db(path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
		db.exec("CREATE TABLE hash_list(hash TEXT PRIMARY KEY)");
		db.exec("PRAGMA user_version = 1");
	}

	const auto mirrored = DriveHashList::MirrorRows(
		drive.DosDrive(), json11::Json::array{ Row(kCmHash, "from-cm.msi") }, {}, DriveHashList::kNoMaxEntries, "4.4.11");

	EXPECT_FALSE(mirrored.ok);
	EXPECT_TRUE(mirrored.absent);
	SQLite::Database db(path, SQLite::OPEN_READONLY);
	EXPECT_EQ(db.execAndGet("PRAGMA user_version").getInt(), 1);
}

TEST(DriveHashListCreate, NoneForADriveTooOldOrOfUnknownVersion)
{
	for (const std::string version : { "4.4.8", "", "<release-version-placeholder>" }) {
		FakeDrive drive(NeverBooted());

		const auto mirrored = DriveHashList::MirrorRows(drive.DosDrive(), json11::Json::array{}, {}, DriveHashList::kNoMaxEntries, version);

		EXPECT_FALSE(mirrored.ok) << version;
		EXPECT_TRUE(mirrored.absent) << version;
		EXPECT_FALSE(std::filesystem::exists(DriveHashList::HashDatabasePath(drive.DosDrive()))) << version;
	}
}

/* FD-8799: the 4.4.9 boundary (kMinDriveVersionForDatabase), below, at and above it, with hotfix letters (FD-8794: a letter
 * counts after the number, as Utils::IsNewer reads it). Every mirror -- enrollment, heartbeat, inline list -- decides here. */
TEST(DriveHashListCreate, NoneForADriveBelow449)
{
	for (const std::string version : { "4.4.8", "4.4.8.99999", "4.4.8a", "4.4.8z.15000", "4.3.20", "3.9.9" }) {
		SCOPED_TRACE(version);
		FakeDrive drive(NeverBooted());

		const auto mirrored = DriveHashList::MirrorRows(drive.DosDrive(), json11::Json::array{}, {}, DriveHashList::kNoMaxEntries, version);

		EXPECT_FALSE(mirrored.ok);
		EXPECT_TRUE(mirrored.absent);
		EXPECT_FALSE(std::filesystem::exists(DriveHashList::HashDatabasePath(drive.DosDrive())));
	}
}

TEST(DriveHashListCreate, OneForADriveAtOrAbove449)
{
	for (const std::string version : { "4.4.9", "4.4.9.0", "4.4.9.13544", "4.4.9a", "4.4.10", "4.4.10a", "4.4.10a.15000",
			 "4.4.11.15000", "4.5", "5.0.0" }) {
		SCOPED_TRACE(version);
		FakeDrive drive(NeverBooted());

		const auto mirrored = DriveHashList::MirrorRows(
			drive.DosDrive(), json11::Json::array{ Row(kCmHash, "from-cm.msi") }, {}, DriveHashList::kNoMaxEntries, version);

		ASSERT_TRUE(mirrored.ok) << mirrored.error;
		EXPECT_EQ(mirrored.upserted, 1u);
		SQLite::Database db(DriveHashList::HashDatabasePath(drive.DosDrive()), SQLite::OPEN_READONLY);
		EXPECT_EQ(db.execAndGet("PRAGMA user_version").getInt(), DriveHashList::kSupportedSchemaVersion);
	}
}

// FD-8799: the order behind the boundary, as the ticket states it: "4.4.10a" is above 4.4.9 and at or above 4.4.10.
TEST(DriveHashListCreate, AHotfixLetterCountsAfterItsNumber)
{
	EXPECT_TRUE(Utils::IsNewer("4.4.10a", DriveHashList::kMinDriveVersionForDatabase, false));
	EXPECT_TRUE(Utils::IsNewer("4.4.10a", "4.4.10", true));
	EXPECT_TRUE(Utils::IsNewer("4.4.10a", "4.4.10", false)) << "a hotfix follows its release";
	EXPECT_FALSE(Utils::IsNewer("4.4.10", "4.4.10a", true));
	EXPECT_TRUE(Utils::IsNewer("4.4.9a", DriveHashList::kMinDriveVersionForDatabase, false));
	EXPECT_TRUE(Utils::IsNewer("4.4.9", DriveHashList::kMinDriveVersionForDatabase, true));
	EXPECT_FALSE(Utils::IsNewer("4.4.9", DriveHashList::kMinDriveVersionForDatabase, false));
	EXPECT_FALSE(Utils::IsNewer("4.4.8z", DriveHashList::kMinDriveVersionForDatabase, true));
	EXPECT_FALSE(Utils::IsNewer("4.4.8.99999", DriveHashList::kMinDriveVersionForDatabase, true));
}

namespace {

// FD-8791: the files a test left beside hashes.db3 whose names start with `prefix`.
std::vector<std::filesystem::path> FilesStartingWith(const std::string &prefix)
{
	std::vector<std::filesystem::path> found;
	const std::filesystem::path start(prefix);
	for (const auto &entry : std::filesystem::directory_iterator(start.parent_path())) {
		if (entry.path().filename().string().rfind(start.filename().string(), 0) == 0)
			found.push_back(entry.path());
	}
	return found;
}

std::string ReadAll(const std::filesystem::path &path)
{
	std::ifstream in(path, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

} // namespace

/* FD-8791: why a journal beside a missing database does not stop the Toolkit creating one. SQLite itself takes such a journal
 * for the remnant of a deleted database and deletes it on the next open (MDD's on boot), rolling nothing back. */
TEST(DriveHashListCreate, SqliteDeletesAJournalBesideAMissingDatabase)
{
	FakeDrive drive(NeverBooted());
	const auto path = DriveHashList::HashDatabasePath(drive.DosDrive());
	std::ofstream(path + "-journal", std::ios::binary) << "pages of a database that is gone";

	{
		SQLite::Database db(path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
		EXPECT_EQ(db.execAndGet("PRAGMA user_version").getInt(), 0);
	}

	EXPECT_FALSE(std::filesystem::exists(path + "-journal")) << "SQLite kept it: then it may be recovered, and must not be moved aside";
}

// Review (FD-8646) refused to create the database beside a journal, "left for MDD to recover on boot"; MDD cannot (above).
// FD-8791: the journal is moved aside, its bytes kept, and the database is created.
TEST(DriveHashListCreate, AJournalBesideAMissingDatabaseIsMovedAsideAndTheDatabaseCreated)
{
	FakeDrive drive(NeverBooted());
	const auto path = DriveHashList::HashDatabasePath(drive.DosDrive());
	std::ofstream(path + "-journal", std::ios::binary) << "pages of a database that is gone";
	std::ofstream(path + "-wal", std::ios::binary) << "frames of a database that is gone";

	const auto mirrored = DriveHashList::MirrorRows(drive.DosDrive(), json11::Json::array{}, {}, DriveHashList::kNoMaxEntries, "4.4.11");

	ASSERT_TRUE(mirrored.ok) << mirrored.error;
	EXPECT_FALSE(mirrored.absent);
	SQLite::Database db(path, SQLite::OPEN_READONLY);
	EXPECT_EQ(db.execAndGet("PRAGMA user_version").getInt(), DriveHashList::kSupportedSchemaVersion);
	EXPECT_FALSE(std::filesystem::exists(path + "-journal"));
	const auto journals = FilesStartingWith(path + "-journal.orphaned-");
	ASSERT_EQ(journals.size(), 1u) << "the journal was not kept under another name";
	EXPECT_EQ(ReadAll(journals[0]), "pages of a database that is gone");
	const auto wals = FilesStartingWith(path + "-wal.orphaned-");
	ASSERT_EQ(wals.size(), 1u) << "the write-ahead log was not kept under another name";
	EXPECT_EQ(ReadAll(wals[0]), "frames of a database that is gone");
}

// FD-8791: a journal that cannot be moved aside leaves everything as it was, and says so.
TEST(DriveHashListCreate, NoneBesideAJournalThatCannotBeMovedAside)
{
	FakeDrive drive(NeverBooted());
	const auto path = DriveHashList::HashDatabasePath(drive.DosDrive());
	std::ofstream(path + "-journal", std::ios::binary) << "pages of a database that is gone";
	HANDLE held = CreateFileW(std::filesystem::path(path + "-journal").wstring().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	ASSERT_NE(held, INVALID_HANDLE_VALUE);

	const auto mirrored = DriveHashList::MirrorRows(drive.DosDrive(), json11::Json::array{}, {}, DriveHashList::kNoMaxEntries, "4.4.11");
	CloseHandle(held);

	EXPECT_FALSE(mirrored.ok);
	EXPECT_TRUE(mirrored.absent);
	EXPECT_NE(mirrored.error.find("could not be moved aside"), std::string::npos) << mirrored.error;
	EXPECT_FALSE(std::filesystem::exists(path));
	EXPECT_TRUE(std::filesystem::exists(path + "-journal"));
	EXPECT_TRUE(FilesStartingWith(path + "-journal.orphaned-").empty());
}

// Review (FD-8646): what a staging cut short left behind is not rolled back into the next one.
TEST(DriveHashListCreate, AStagingCutShortIsStartedAgain)
{
	FakeDrive drive(NeverBooted());
	const auto path = DriveHashList::HashDatabasePath(drive.DosDrive());
	std::ofstream(path + ".part", std::ios::binary) << "half a database";
	std::ofstream(path + ".part-journal", std::ios::binary) << "a journal from the run that was cut short";

	const auto mirrored = DriveHashList::MirrorRows(drive.DosDrive(), json11::Json::array{}, {}, DriveHashList::kNoMaxEntries, "4.4.11");

	ASSERT_TRUE(mirrored.ok) << mirrored.error;
	EXPECT_FALSE(std::filesystem::exists(path + ".part"));
	EXPECT_FALSE(std::filesystem::exists(path + ".part-journal"));
}
