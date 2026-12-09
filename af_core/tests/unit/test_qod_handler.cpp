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
    HttpServerResponse send(const std::string& method, const std::string& path, const std::string& body,
                            const std::string& message_type, const std::string& pattern, Handle handle) {
        HttpRequest request{method, path, {{"content-type", "application/json"}}, body};
        auto message = router_.http_request_to_message(request, message_type, pattern);
        return router_.message_to_http_response((handler_.*handle)(message));
    }

    HttpServerResponse create(const std::string& body) {
        return send("POST", kSessions, body, "qod_create_session", kSessions,
                    &af::qod::QodHandler::handle_create_session);
    }

    HttpServerResponse remove(const std::string& session_id) {
        return send("DELETE", std::string(kSessions) + "/" + session_id, "", "qod_delete_session", kSessionPattern,
                    &af::qod::QodHandler::handle_delete_session);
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

} // namespace
