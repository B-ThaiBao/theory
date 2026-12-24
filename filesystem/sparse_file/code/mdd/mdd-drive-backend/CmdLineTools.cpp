#include "../xplat/3rdparty/json11/json11.hpp"
#include "../xplat/utils/Logging.h"
#include "../xplat/utils/StringUtils.h"
#include "../xplat/utils/Utils.h"
#include "../xplat/utils/json11help.h"
#include "Utils.h"
#include "SignYml.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdio.h>
#include <streambuf>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include "otp/otp.h"
#include "otp/dtkotpdb.h"

using namespace json11;
using namespace std;
using namespace std::chrono;

extern std::string g_driveDbPath;
namespace SparseFile {

string FindDataWithHoles(string file, std::function<bool(int begin, int end, int fd)> f)
{
    auto fd = open(file.c_str(), O_RDONLY, 0);
    if (fd == -1)
        return simple_format("open error on %: %, %", file, errno, strerror(errno));

    auto endOfDisk = lseek(fd, 0, SEEK_END);
    auto end = endOfDisk;

    for (off_t begin = 0; begin < endOfDisk;) {

        begin = lseek(fd, begin, SEEK_DATA);
        if (begin == static_cast<off_t>(-1) && errno != ENXIO) {
            return simple_format("lseek error on begin: %, %", errno, strerror(errno));
        } else if (begin == static_cast<off_t>(-1) && errno == ENXIO) {
            return {}; // no more data to the end of the disk
        } else {
            end = lseek(fd, begin + 1, SEEK_HOLE);
            if (end == static_cast<off_t>(-1) && errno == ENXIO) { // nothing all the way to the end
                end = endOfDisk;
            } else if (end == static_cast<off_t>(-1)) {
                return simple_format("lseek error on end: %, %", errno, strerror(errno));
            }
        }

        if ((begin / 512) * 512 != begin) {
            return simple_format("alignment error on begin: %", begin);
        }

        if ((end / 512) * 512 != end) {
            return simple_format("alignment error on end: %", end);
        }

        if (!f(static_cast<int>(begin / 512), static_cast<int>(end / 512) - 1, fd))
            return {};

        begin = end;
    }

    return {};
}

json11::Json::array FindDataWithHoles(string file)
{
    json11::Json::array data;

    auto f = [&data](int begin, int end, int fd) -> bool {
        json11::Json::array range;
        range.resize(2);
        range[0] = begin;
        range[1] = end;
        data.push_back(range);
        return true;
    };

    auto err = FindDataWithHoles(file, f);
    if (!err.empty()) {
        cerr << err << std::endl;
        return {};
    }

    return data;
}

// write to device: find $1 -type f -name seek\* -exec bash -c 'dd if="$2" of=/dev/sdb status=progress $(basename "$2")' $1 sh {}  \;
// find . -type f -exec bash -c 'dd if="$1" of=/dev/sdb status=progress conv=fsync oflag=dsync bs=16M if=$(basename "$1")' sh {}  \;
bool WriteImageWithHoles(std::string devName)
{
    auto f = [](int begin, int end, int dev) -> bool {
        const auto bs = 512;
        constexpr auto permission = S_IRUSR | S_IWUSR | S_IRGRP;
        auto of = open(string_cast<string>(begin).c_str(), O_WRONLY | O_CREAT, permission);

        if (of == -1) {
            cerr << "open error on write: " << strerror(errno) << std::endl;
            return false;
        }

        if (lseek(dev, static_cast<off_t>(begin) * bs, SEEK_SET) == static_cast<off_t>(-1)) {
            cerr << "lseek error on setting begin: " << errno << " " << strerror(errno) << std::endl;
            return false;
        }

        for (auto count = end - begin + 1; count > 0; --count) {
            uint8_t data[bs];

            if (read(dev, data, bs) != bs) {
                cerr << "read error on infile: " << errno << " " << strerror(errno) << std::endl;
                return false;
            }

            if (write(of, data, bs) != bs) {
                cerr << "write error on outfile: " << errno << " " << strerror(errno) << std::endl;
                return false;
            }
        }

        close(of);
        return true;
    };

    auto err = FindDataWithHoles(devName, f);

    if (!err.empty()) {
        cerr << err << std::endl;
        return false;
    }

    return true;
}

} // namespace

// return true if proccessed
std::pair<bool, int> RunCmdLineTools(int argc, const std::vector<std::string>& argv)
{
    auto CreateOTPDB = [](const std::string& serialNumber, bool checkDBExisting = false)-> bool {
        auto dbfolder = g_driveDbPath.substr(0, g_driveDbPath.find_last_of("/"));
        if (!fs::exists(dbfolder)) {
            system(simple_format("mkdir -p %", dbfolder).c_str());
        }
        auto dbExisting = fs::exists(g_driveDbPath);
        if (!checkDBExisting) {
            dbExisting = DTKOTPDatabase::Instance(g_driveDbPath).SetOTPDB(serialNumber);
        } else {
            if (!dbExisting || !DTKOTPDatabase::Instance(g_driveDbPath).AdminModeRequired(serialNumber)) {
                DTKOTPDatabase::Instance(g_driveDbPath).SetOTPDB(serialNumber);
            }
        }
        return dbExisting;
    };
    switch (argc) {
        case 1:
            return { false, 0 };
        case 2:
            if (argv[1] == "GetProductType") {
                auto type = Utils::License::GetProductType();
                return { true, static_cast<int>(type) };
            }
            return { true, 0 };
        case 3:
            if (argv[1] == "GetProductType") {
                auto type = Utils::License::GetProductType();
                if (argv[2] == "-h")
                    cout << Utils::License::HumanNames()[type] << std::endl;
                return { true, static_cast<int>(type) };
            }
            if (argv[1] == "WriteImageWithHoles") {
                auto result = SparseFile::WriteImageWithHoles(argv[2]);
                if (!result)
                    cout << "failed: " << errno << endl;
                return { true, 0 };
            } else if (argv[1] == "FindDataWithHoles") {
                auto sparse = SparseFile::FindDataWithHoles(argv[2]);
                cout << Json(sparse).dump() << std::endl;
                return { true, sparse.empty() ? errno : 0 };
            } else if (argv[1] == "ListSerial") { // ./mdd ListSerial <path_to_database>
                auto otpdbTest = OTPDatabase(argv[2]);
                auto serials = otpdbTest.GetListSerialNumber();
                for (auto &serial : serials) {
                    std::cout << serial << std::endl;
                }
                return { true, 0 };
            }
            if (argv[1] == "GetSecretKey") {
                OTPDatabase test_otp = OTPDatabase(argv[2]);
                std::string serial = test_otp.GetSerialNumber();
                std::vector<std::string> secret_keys = test_otp.GetSecretKey(serial);
                if (!secret_keys.empty()) {
                    std::cout << secret_keys[0] << std::endl;
                } else {
                    cout << "Can't find secretKey in database:" << argv[2] << endl;
                }
                return { true, 0 };
            } else if (argv[1] == "GenOTPDatabase") {
                std::string serial = argv[2];
                bool checkDBExisting;
                if (argv[2] == "0") {
                    serial = Utils::GetDriveSerialNumberAndMpoint().first;
                    checkDBExisting = true;
                } else {
                    checkDBExisting = false;
                }
                auto dbExisting = CreateOTPDB(serial, checkDBExisting);
                return { true, dbExisting };
            }
            return { true, 0 };
        case 4:
            if (argv[1] == "UpdateSerial") { // ./mdd UpdateSerial <path_to_database> <serial>
                auto otpdbTest = OTPDatabase(argv[2]);
                auto [serial, mountpoint] = Utils::GetDriveSerialNumberAndMpoint();
                //cout << "SerialNumber: " << serial << endl;
                otpdbTest.UpdateSerialNumber(argv[3], serial);
                return { true, 0 };
            }
            if(argv[1] == "SignYml") {
                ExportYml(argv[2], argv[3]);
                return { true, 0};
            }
            return { true, 0 };
        default:
            if (argv[1] == "GetProductType") {
                auto type = Utils::License::GetProductType();
                if (argv[2] == "-h")
                    cout << Utils::License::HumanNames()[type] << std::endl;
                return { true, static_cast<int>(type) };
            }
            return { true, 0 };
    }
}