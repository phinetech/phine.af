/**
 * @file test_qod_handler.cpp
 * @brief QodHandler's CAMARA QoD answers on the REST path: each request goes through RestRouter
 * as the REST adapter sends it, and the answer comes back as the HTTP response the client gets.
 * No PCF is attached, so a create leaves its session UNAVAILABLE unless the test sets its status.
 */

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <memory>
#include <string>

#include "qod/qod_handler.h"
#include "qod/qod_session_manager.h"
#include "qod/qod_state_manager.h"
#include "rest_router.h"
#include "ue_state_manager.h"

namespace {

using af::common::qod::QosStatus;
using af::communication::HttpRequest;
using af::communication::HttpServerResponse;
using af::communication::MessagePtr;
using Handle = MessagePtr (af::qod::QodHandler::*)(const MessagePtr&);

constexpr const char* kSessions = "/quality-on-demand/v1/sessions";
constexpr const char* kSessionPattern = "/quality-on-demand/v1/sessions/{sessionId}";

// A create for one device and application server, valid with a 2-legged token.
std::string create_body(const std::string& server = "192.0.2.10") {
    return R"({"device": {"ipv4Address": {"publicAddress": "198.51.100.7", "privateAddress": "10.60.0.7"}}, )"
           R"("applicationServer": {"ipv4Address": ")" +
           server + R"("}, "qosProfile": "QOS_E", "duration": 600})";
}

class QodHandlerRestTest : public ::testing::Test {
protected:
    QodHandlerRestTest()
        : state_(std::make_shared<af::qod::QodStateManager>()),
          manager_(std::make_shared<af::qod::QodSessionManager>(std::make_shared<UeStateManager>(), state_)),
          handler_(manager_) {}

    // Sends a request as the REST adapter does: router to message, handler, message to response.
    // Without @p consumer, the request has no api_consumer_id header, so it acts for "default_consumer".
    // Its arguments are all strings; a test that swaps two of them fails.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    HttpServerResponse send(const std::string& method, const std::string& path, const std::string& body,
                            const std::string& message_type, const std::string& pattern, Handle handle,
                            const std::string& consumer = "") {
        HttpRequest request{method, path, {{"content-type", "application/json"}}, body};
        if (!consumer.empty()) {
            request.headers["api_consumer_id"] = consumer;
        }
        auto message = router_.http_request_to_message(request, message_type, pattern);
        return router_.message_to_http_response((handler_.*handle)(message));
    }

    HttpServerResponse create(const std::string& body) {
        return send("POST", kSessions, body, "qod_create_session", kSessions,
                    &af::qod::QodHandler::handle_create_session);
    }

    HttpServerResponse remove(const std::string& session_id, const std::string& consumer = "") {
        return send("DELETE", std::string(kSessions) + "/" + session_id, "", "qod_delete_session", kSessionPattern,
                    &af::qod::QodHandler::handle_delete_session, consumer);
    }

    // Creates a session and gives it the status the PCF's answer would; returns its sessionId.
    std::string create_with_status(QosStatus status, const std::string& server = "192.0.2.10") {
        auto response = create(create_body(server));
        EXPECT_EQ(response.status_code, 201) << response.body;
        auto session_id = nlohmann::json::parse(response.body).at("sessionId").get<std::string>();
        state_->update_session_status(session_id, status);
        return session_id;
    }

    std::shared_ptr<af::qod::QodStateManager> state_;
    std::shared_ptr<af::qod::QodSessionManager> manager_;
    af::qod::QodHandler handler_;
    af::core::rest::RestRouter router_;
};

// CAMARA QoD deleteSession: "204": "Session deleted", with no body
TEST_F(QodHandlerRestTest, DeleteIsAnswered204WithoutBody) {
    auto session_id = create_with_status(QosStatus::REQUESTED);

    auto response = remove(session_id);

    EXPECT_EQ(response.status_code, 204);
    EXPECT_TRUE(response.body.empty());
    EXPECT_EQ(response.headers.count("http_status"), 0u);
}

// CAMARA QoD deleteSession: "404": Generic404, "code: NOT_FOUND"
TEST_F(QodHandlerRestTest, DeleteOfAnUnknownSessionIsAnswered404) {
    auto response = remove("3fa85f64-5717-4562-b3fc-2c963f66afa6");

    ASSERT_EQ(response.status_code, 404) << response.body;
    EXPECT_EQ(nlohmann::json::parse(response.body).at("code"), "NOT_FOUND");
}

// The gRPC status code is internal metadata for the gRPC transport, not an HTTP header.
TEST_F(QodHandlerRestTest, ErrorAnswerCarriesNoGrpcStatusHeader) {
    auto response = remove("3fa85f64-5717-4562-b3fc-2c963f66afa6");

    ASSERT_EQ(response.status_code, 404) << response.body;
    EXPECT_EQ(response.headers.count("grpc_status"), 0u);
    EXPECT_EQ(response.headers.count("x-correlator"), 1u);
}

TEST_F(QodHandlerRestTest, DeleteOfAnotherConsumersSessionIsAnswered404) {
    auto session_id = create_with_status(QosStatus::REQUESTED);

    auto response = remove(session_id, "another-consumer");

    ASSERT_EQ(response.status_code, 404) << response.body;
    EXPECT_EQ(nlohmann::json::parse(response.body).at("code"), "NOT_FOUND");
}

// The session exists, so a failure to release it at the PCF is the server's, not a missing resource.
TEST_F(QodHandlerRestTest, DeleteThatFailsAtThePcfIsAnswered500Internal) {
    auto session_id = create_with_status(QosStatus::AVAILABLE);
    auto stored = state_->get_session_by_id(session_id);
    if (!stored) {
        FAIL() << "the created session is not stored";
    }
    auto session = *stored;
    session.pcf_session_id = "pcf-app-session-1"; // no PCF is attached, so releasing it fails
    state_->update_session(session);

    auto response = remove(session_id);

    ASSERT_EQ(response.status_code, 500) << response.body;
    EXPECT_EQ(nlohmann::json::parse(response.body).at("code"), "INTERNAL");
}

// CAMARA QoD createSession, SessionInConflict409: "code: CONFLICT", "message: Conflict with an existing session for the
// same device."
TEST_F(QodHandlerRestTest, CreateConflictingWithAnAvailableSessionIsAnswered409) {
    create_with_status(QosStatus::AVAILABLE);

    auto response = create(create_body());

    ASSERT_EQ(response.status_code, 409) << response.body;
    auto error = nlohmann::json::parse(response.body);
    EXPECT_EQ(error.at("status"), 409);
    EXPECT_EQ(error.at("code"), "CONFLICT");
    EXPECT_EQ(error.at("message"), "Conflict with an existing session for the same device.");
}

TEST_F(QodHandlerRestTest, CreateConflictingWithARequestedSessionIsAnswered409) {
    create_with_status(QosStatus::REQUESTED);

    EXPECT_EQ(create(create_body()).status_code, 409);
}

TEST_F(QodHandlerRestTest, CreateForAnotherApplicationServerIsNotAConflict) {
    create_with_status(QosStatus::AVAILABLE);

    EXPECT_EQ(create(create_body("192.0.2.20")).status_code, 201);
}

TEST_F(QodHandlerRestTest, CreateAfterTheSessionIsDeletedIsNotAConflict) {
    auto session_id = create_with_status(QosStatus::REQUESTED);
    ASSERT_LT(remove(session_id).status_code, 300);

    EXPECT_EQ(create(create_body()).status_code, 201);
}

TEST_F(QodHandlerRestTest, OtherCreateFailuresKeepTheir400) {
    auto body = nlohmann::json::parse(create_body());
    body["qosProfile"] = "QOS_UNKNOWN";

    auto response = create(body.dump());

    ASSERT_EQ(response.status_code, 400) << response.body;
    EXPECT_EQ(nlohmann::json::parse(response.body).at("code"), "INVALID_ARGUMENT");
}

// A field of the wrong type is the client's error, CAMARA's 400 INVALID_ARGUMENT: "Client specified an invalid
// argument, request body or query param."
class WrongFieldTypeTest : public QodHandlerRestTest {
protected:
    // Expects 400 INVALID_ARGUMENT, with a message that names @p field when it is not empty.
    static void expect_invalid_argument(const HttpServerResponse& response, const std::string& field) {
        ASSERT_EQ(response.status_code, 400) << response.body;
        auto error = nlohmann::json::parse(response.body);
        EXPECT_EQ(error.at("code"), "INVALID_ARGUMENT");
        EXPECT_NE(error.at("message").get<std::string>().find(field), std::string::npos) << error.dump();
    }

    HttpServerResponse create_with(const std::string& field, const nlohmann::json& value) {
        auto body = nlohmann::json::parse(create_body());
        body[field] = value;
        return create(body.dump());
    }
};

TEST_F(WrongFieldTypeTest, DurationAsTextIsAnswered400) {
    expect_invalid_argument(create_with("duration", "600"), "duration");
}

TEST_F(WrongFieldTypeTest, QosProfileAsNumberIsAnswered400) {
    expect_invalid_argument(create_with("qosProfile", 5), "qosProfile");
}

TEST_F(WrongFieldTypeTest, DeviceAsTextIsAnswered400) {
    expect_invalid_argument(create_with("device", "198.51.100.7"), "device");
}

TEST_F(WrongFieldTypeTest, NestedFieldOfTheWrongTypeIsAnswered400) {
    expect_invalid_argument(create_with("device", {{"phoneNumber", 34600000041}}), "");
}

TEST_F(WrongFieldTypeTest, BodyThatIsNotAnObjectIsAnswered400) {
    expect_invalid_argument(create("[]"), "");
}

TEST_F(WrongFieldTypeTest, AdditionalDurationAsTextIsAnswered400) {
    auto session_id = create_with_status(QosStatus::AVAILABLE);

    auto response = send("POST", std::string(kSessions) + "/" + session_id + "/extend",
                         R"({"requestedAdditionalDuration": "60"})", "qod_extend_session",
                         std::string(kSessionPattern) + "/extend", &af::qod::QodHandler::handle_extend_session);

    expect_invalid_argument(response, "requestedAdditionalDuration");
}

TEST_F(WrongFieldTypeTest, RetrieveWithDeviceAsTextIsAnswered400) {
    auto response = send("POST", "/quality-on-demand/v1/retrieve-sessions", R"({"device": "198.51.100.7"})",
                         "qod_retrieve_sessions", "/quality-on-demand/v1/retrieve-sessions",
                         &af::qod::QodHandler::handle_retrieve_sessions);

    expect_invalid_argument(response, "device");
}

} // namespace
