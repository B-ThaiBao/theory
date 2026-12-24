/* FD-8748: the signing-key password the Operator types must not reach a core dump of mdd (the
 * Support Package runs gcore on it): it is lifted out of the request before parsing, held in
 * memory a core dump leaves out, and every copy of the request text is cleared. */
#include <gtest/gtest.h>
#define USE_STANDALONE_ASIO
#define ASIO_HAS_STD_ADDRESSOF
#define ASIO_HAS_STD_ARRAY
#define ASIO_HAS_CSTDINT
#define ASIO_HAS_STD_SHARED_PTR
#define ASIO_HAS_STD_TYPE_TRAITS
#include "../../xplat/3rdparty/Simple-WebSocket-Server/client_ws.hpp"
#include "../MsgServer.h"
#include "../SecretText.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <chrono>
#include <cstdint>
#include <fstream>
#include <future>
#include <sstream>
#include <thread>

namespace {

/* The VmFlags line /proc/self/smaps shows for the mapping holding `address`. */
std::string VmFlagsOf(const void *address) {
    const auto at = reinterpret_cast<std::uintptr_t>(address);
    std::ifstream smaps("/proc/self/smaps");
    std::string line;
    bool inside = false;
    while (std::getline(smaps, line)) {
        std::uintptr_t from = 0, to = 0;
        char dash = 0;
        std::istringstream header(line);
        if (header >> std::hex >> from >> dash >> to && dash == '-' && line.find(' ') != std::string::npos &&
                line.find(':') > line.find(' ')) {
            inside = from <= at && at < to;
            continue;
        }
        if (inside && line.rfind("VmFlags:", 0) == 0)
            return line;
    }
    return {};
}

bool HasVmFlag(const std::string &flags, const char *flag) {
    std::istringstream words(flags);
    std::string word;
    while (words >> word)
        if (word == flag)
            return true;
    return false;
}

std::string Request(const std::string &payloadMembers) {
    return R"({"msg_type":"StartForensicCollection","payload":{)" + payloadMembers + "}}";
}

} // namespace

TEST(FD8748SecretText, ItsBytesAreLeftOutOfCoreDumpsAndNeverSwapped) {
    SecretText secret(32);
    ASSERT_TRUE(secret.Append('x'));
    const auto flags = VmFlagsOf(secret.c_str());
    ASSERT_FALSE(flags.empty()) << "no mapping found for the secret";
    EXPECT_TRUE(secret.ExcludedFromCoreDumps());
    EXPECT_TRUE(HasVmFlag(flags, "dd")) << flags; // VM_DONTDUMP: gcore and kernel dumps skip it
    if (secret.Locked())
        EXPECT_TRUE(HasVmFlag(flags, "lo")) << flags;
}

TEST(FD8748SecretText, HoldsAtMostItsCapacityAndStaysTerminated) {
    SecretText secret(3);
    EXPECT_TRUE(secret.empty());
    EXPECT_STREQ(secret.c_str(), "");
    EXPECT_TRUE(secret.Append('a'));
    EXPECT_TRUE(secret.Append('b'));
    EXPECT_TRUE(secret.Append('c'));
    EXPECT_FALSE(secret.Append('d'));
    EXPECT_EQ(secret.size(), 3u);
    EXPECT_STREQ(secret.c_str(), "abc");
}

TEST(FD8748SecretText, MovingHandsOverTheSamePages) {
    SecretText first(8);
    first.Append('p');
    const char *pages = first.c_str();
    SecretText second(std::move(first));
    EXPECT_EQ(second.c_str(), pages);
    EXPECT_STREQ(second.c_str(), "p");
    EXPECT_TRUE(first.empty());
    EXPECT_STREQ(first.c_str(), "");
    SecretText third;
    third = std::move(second);
    EXPECT_EQ(third.c_str(), pages);
    EXPECT_TRUE(second.empty());
}

TEST(FD8748TakePayloadSecret, TheRequestKeepsAnEmptyPasswordAndEverythingElse) {
    auto frame = Request(R"("artifacts":["ntfs","target"],"keyPassword":"<redacted>","engines":["ahnlab_1_linux"],"continueUnsigned":false)");
    SecretText password;
    ASSERT_TRUE(TakePayloadSecret(frame, "keyPassword", password));
    EXPECT_STREQ(password.c_str(), "<redacted>");
    EXPECT_TRUE(password.ExcludedFromCoreDumps());
    EXPECT_EQ(frame.find("<redacted>"), std::string::npos);
    std::string err;
    const auto parsed = json11::Json::parse(frame, err);
    ASSERT_TRUE(err.empty()) << err << " in " << frame;
    EXPECT_EQ(parsed["payload"]["keyPassword"].string_value(), "");
    EXPECT_EQ(parsed["payload"]["artifacts"].array_items().size(), 2u);
    EXPECT_EQ(parsed["payload"]["engines"][0].string_value(), "ahnlab_1_linux");
    EXPECT_FALSE(parsed["payload"]["continueUnsigned"].bool_value());
    EXPECT_EQ(parsed["msg_type"].string_value(), "StartForensicCollection");
}

TEST(FD8748TakePayloadSecret, EscapesAreDecodedTheWayAJsonParseDecodesThem) {
    const std::string typed = "a\"b\\c/\t\xC3\xA9\xF0\x9F\x94\x91z";
    const std::string encoded = json11::Json(typed).dump(); // "..." with JSON escapes
    auto frame = Request(R"("keyPassword":)" + encoded);
    SecretText password;
    ASSERT_TRUE(TakePayloadSecret(frame, "keyPassword", password));
    EXPECT_EQ(std::string(password.c_str(), password.size()), typed);

    auto unicode = Request(R"("keyPassword":"Aé🔑\/")");
    SecretText fromEscapes;
    ASSERT_TRUE(TakePayloadSecret(unicode, "keyPassword", fromEscapes));
    EXPECT_EQ(std::string(fromEscapes.c_str(), fromEscapes.size()), "A\xC3\xA9\xF0\x9F\x94\x91/");
}

TEST(FD8748TakePayloadSecret, EveryDuplicateIsEmptiedAndTheLastOneWins) {
    auto frame = Request(R"("keyPassword":"first-one","x":1,"keyPassword":"second-one")");
    SecretText password;
    ASSERT_TRUE(TakePayloadSecret(frame, "keyPassword", password));
    EXPECT_STREQ(password.c_str(), "second-one");
    EXPECT_EQ(frame.find("first-one"), std::string::npos);
    EXPECT_EQ(frame.find("second-one"), std::string::npos);
    std::string err;
    EXPECT_TRUE(json11::Json::parse(frame, err).is_object()) << err;
}

TEST(FD8748TakePayloadSecret, OnlyThePayloadMemberIsTaken) {
    const auto outside = std::string(R"({"keyPassword":"top","msg_type":"X","payload":{"nested":{"keyPassword":"deep"},"note":"\"keyPassword\":\"in-a-string\""}})");
    auto frame = outside;
    SecretText password;
    EXPECT_FALSE(TakePayloadSecret(frame, "keyPassword", password));
    EXPECT_EQ(frame, outside);
    EXPECT_TRUE(password.empty());
}

TEST(FD8748TakePayloadSecret, NothingChangesWithoutAPasswordOrForABrokenRequest) {
    for (const std::string original : {
                 Request(R"("keyPassword":"")"),
                 Request(R"("keyPassword":null)"),
                 Request(R"("engines":["a"])"),
                 std::string(R"({"msg_type":"X","payload":{"keyPassword":"unterminated)"),
                 std::string(R"({"msg_type":"X","payload":[1,2]})"),
                 std::string("not json"),
         }) {
        auto frame = original;
        SecretText password;
        EXPECT_FALSE(TakePayloadSecret(frame, "keyPassword", password)) << original;
        EXPECT_EQ(frame, original);
        EXPECT_TRUE(password.empty()) << original;
    }
}

TEST(FD8748TakePayloadSecret, WhitespaceAroundTheMembersIsAccepted) {
    auto frame = std::string("{ \"msg_type\" : \"X\" ,\n \"payload\" : { \"a\" : [ 1 , {\"b\":\"}\"} ] ,\t\"keyPassword\" : \"pw 1\" } }");
    SecretText password;
    ASSERT_TRUE(TakePayloadSecret(frame, "keyPassword", password));
    EXPECT_STREQ(password.c_str(), "pw 1");
    std::string err;
    const auto parsed = json11::Json::parse(frame, err);
    ASSERT_TRUE(err.empty()) << err;
    EXPECT_EQ(parsed["payload"]["a"][1]["b"].string_value(), "}");
}

TEST(FD8748ParseFrame, TheParsedRequestHoldsNoPasswordAndTheTextIsCleared) {
    auto frame = Request(R"("keyPassword":"<redacted>","engines":["ahnlab_1_linux"])");
    const auto size = frame.size();
    const auto parsed = MsgServer::ParseFrame(frame);
    ASSERT_TRUE(parsed.error.empty()) << parsed.error;
    ASSERT_NE(parsed.keyPassword, nullptr);
    EXPECT_STREQ(parsed.keyPassword->c_str(), "<redacted>");
    EXPECT_EQ(parsed.json["payload"]["keyPassword"].string_value(), "");
    EXPECT_EQ(parsed.json.dump().find("<redacted>"), std::string::npos);
    EXPECT_EQ(frame, std::string(frame.size(), '\0'));
    EXPECT_LT(frame.size(), size); // the password's bytes were removed before the parse
}

TEST(FD8748ParseFrame, ARequestWithoutAPasswordCarriesNone) {
    auto frame = std::string(R"({"msg_type":"Session","payload":{}})");
    const auto parsed = MsgServer::ParseFrame(frame);
    EXPECT_TRUE(parsed.error.empty());
    EXPECT_EQ(parsed.keyPassword, nullptr);
    EXPECT_EQ(parsed.json["msg_type"].string_value(), "Session");
}

TEST(FD8748ParseFrame, ABrokenRequestIsRefusedAndCleared) {
    auto frame = std::string(R"({"msg_type":"X","payload":{"keyPassword":"pw"},)");
    const auto parsed = MsgServer::ParseFrame(frame);
    EXPECT_FALSE(parsed.error.empty());
    EXPECT_EQ(parsed.keyPassword, nullptr);
    EXPECT_EQ(frame, std::string(frame.size(), '\0'));
}

/* Through the real server: a UI sends the request over the WebSocket and the handler gets the
 * password only as the message's SecretText, of which it is the only owner. */
namespace {

std::promise<std::string> g_seenPassword;
std::promise<std::string> g_seenPayload;
std::promise<long> g_seenOwners;

void SecretProbeHandler(MsgServer::Message message) {
    g_seenOwners.set_value(message.keyPassword.use_count());
    g_seenPassword.set_value(message.keyPassword ? std::string(message.keyPassword->c_str()) : std::string("<none>"));
    g_seenPayload.set_value(json11::Json(message.inPayload).dump());
}

uint16_t WaitForServer() {
    MsgServer::Instance();
    const auto port = MsgServer::Instance().GetPort();
    for (int attempt = 0; attempt < 500; ++attempt) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const bool listening = fd >= 0 && ::connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0;
        if (fd >= 0)
            ::close(fd);
        if (listening)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds{ 10 });
    }
    return port;
}

} // namespace

TEST(FD8748MsgServer, TheHandlerGetsThePasswordOnlyAsItsOwnSecretText) {
    constexpr const char *kProbe = "FD8748SecretProbe";
    const auto port = WaitForServer();
    MsgServer::Instance().AddHandlers({ { kProbe, &SecretProbeHandler } });
    auto password = g_seenPassword.get_future();
    auto payload = g_seenPayload.get_future();
    auto owners = g_seenOwners.get_future();

    using WsClient = SimpleWeb::SocketClient<SimpleWeb::WS>;
    WsClient client(simple_format("127.0.0.1:%/ws", port));
    client.on_open = [kProbe](std::shared_ptr<WsClient::Connection> connection) {
        connection->send(std::string(R"({"msg_type":")") + kProbe + R"(","payload":{"keyPassword":"<redacted>","engines":["e1"]}})");
    };
    std::thread runner([&client] { client.start(); });
    const bool arrived = password.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    client.stop();
    runner.join();
    ASSERT_TRUE(arrived) << "the handler never ran";
    EXPECT_EQ(password.get(), "<redacted>");
    EXPECT_EQ(owners.get(), 1); // dropping it in the handler clears it at once
    const auto seen = payload.get();
    EXPECT_EQ(seen.find("<redacted>"), std::string::npos) << seen;
    EXPECT_NE(seen.find("\"engines\""), std::string::npos) << seen;
}
