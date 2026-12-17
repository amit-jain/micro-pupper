#include "remote_server.h"

#include "application.h"
#include "mcp_server.h"
#include "remote_command.h"

#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_timer.h>

#define TAG "SantaRemote"

static esp_err_t Reply(httpd_req_t* req, const char* status, const char* text) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, text);
}

static bool Allowed(httpd_req_t* req) {
    char value[128] = "";
    if (httpd_req_get_hdr_value_str(req, "Authorization", value, sizeof(value)) == ESP_OK &&
        RemotePasswordMatches(value, SANTA_REMOTE_PASSWORD)) {
        return true;
    }
    ESP_LOGW(TAG, "Refused: wrong password");
    Reply(req, "401 Unauthorized", "wrong password");
    return false;
}

// The cleaned body. Empty if a reply has already been sent.
static std::string Body(httpd_req_t* req) {
    if (req->content_len > kRemoteTextLimit) {
        Reply(req, "413 Payload Too Large", "too long");
        return "";
    }
    std::string body(req->content_len, '\0');
    for (size_t got = 0; got < body.size();) {
        int n = httpd_req_recv(req, &body[got], body.size() - got);
        if (n <= 0) {
            Reply(req, "408 Request Timeout", "incomplete");
            return "";
        }
        got += n;
    }
    body = CleanRemoteText(body);
    if (body.empty()) {
        Reply(req, "400 Bad Request", "nothing to say");
    }
    return body;
}

static const char* StateName() {
    switch (Application::GetInstance().GetDeviceState()) {
        case kDeviceStateIdle: return "idle";
        case kDeviceStateConnecting: return "connecting";
        case kDeviceStateListening: return "listening";
        case kDeviceStateSpeaking: return "speaking";
        default: return "starting";
    }
}

static bool Ready(httpd_req_t* req) {
    if (std::string(StateName()) != "starting") {
        return true;
    }
    Reply(req, "503 Service Unavailable", "still starting");
    return false;
}

static esp_err_t HandleState(httpd_req_t* req) {
    return Allowed(req) ? Reply(req, "200 OK", StateName()) : ESP_FAIL;
}

static std::string start_report_text;
static std::function<void()> wake_up;

static esp_err_t HandleStart(httpd_req_t* req) {
    if (!Allowed(req)) {
        return ESP_FAIL;
    }
    std::string text = start_report_text + "; up " + std::to_string(esp_timer_get_time() / 1000000) + " s";
    return Reply(req, "200 OK", text.c_str());
}

static esp_err_t HandleSay(httpd_req_t* req) {
    if (!Allowed(req) || !Ready(req)) {
        return ESP_FAIL;
    }
    std::string text = Body(req);
    if (text.empty()) {
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Say: %s", text.c_str());
    Application::GetInstance().HearText(text);
    return Reply(req, "200 OK", "ok");
}

static esp_err_t HandleDo(httpd_req_t* req) {
    if (!Allowed(req) || !Ready(req)) {
        return ESP_FAIL;
    }
    std::string action = Body(req);
    if (action.empty()) {
        return ESP_FAIL;
    }
    if (action == "wake") {
        ESP_LOGI(TAG, "Do: wake");
        wake_up();
        return Reply(req, "200 OK", "ok");
    }
    const char* tool = RemoteActionTool(action);
    if (tool == nullptr) {
        Reply(req, "404 Not Found", "unknown action");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Do: %s", action.c_str());
    std::string call = std::string("{\"jsonrpc\":\"2.0\",\"id\":0,\"method\":\"tools/call\",\"params\":{\"name\":\"") +
                       tool + "\",\"arguments\":{}}}";
    Application::GetInstance().Schedule([call]() { McpServer::GetInstance().ParseMessage(call); });
    return Reply(req, "200 OK", "ok");
}

void StartRemoteServer(const std::string& start_report, std::function<void()> wake) {
    static httpd_handle_t server = nullptr;
    if (server != nullptr || SANTA_REMOTE_PASSWORD[0] == '\0') {
        return;
    }
    start_report_text = start_report;
    wake_up = std::move(wake);
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    config.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;  // internal RAM is nearly used up
    config.max_open_sockets = 2;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 3;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi commands are off: %s", esp_err_to_name(err));
        server = nullptr;
        return;
    }
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = HandleState, .user_ctx = nullptr},
        {.uri = "/start", .method = HTTP_GET, .handler = HandleStart, .user_ctx = nullptr},
        {.uri = "/say", .method = HTTP_POST, .handler = HandleSay, .user_ctx = nullptr},
        {.uri = "/do", .method = HTTP_POST, .handler = HandleDo, .user_ctx = nullptr},
    };
    for (const auto& route : routes) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(httpd_register_uri_handler(server, &route));
    }
    ESP_LOGI(TAG, "Ready for Wi-Fi commands");
}
