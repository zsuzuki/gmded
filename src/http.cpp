#include "http.hpp"

#include <stdexcept>

namespace gmd {
using Error = std::runtime_error;

size_t HttpRequest::receive(char* p, size_t size, size_t n, void* data) noexcept {
    auto& t = *static_cast<HttpRequest*>(data);
    size_t len = size * n;
    if (len > t.remaining) return 0;
    t.remaining -= len;
    try { t.incoming.append(p, len); } catch (...) { return 0; }
    return len;
}

HttpRequest::HttpRequest(const char* name, size_t limit) : service(name), remaining(limit) {
    if (!multi || !easy) throw Error("HTTP 通信を初期化できません");
}

HttpRequest::~HttpRequest() {
    curl_multi_remove_handle(multi.get(), easy.get());
}

void HttpRequest::header(const std::string& value) {
    auto* list = curl_slist_append(headers.get(), value.c_str());
    if (!list) throw Error("HTTP ヘッダーを設定できません");
    headers.release();
    headers.reset(list);
}

void HttpRequest::start(const std::string& url, long timeout, std::string data) {
    auto* h = easy.get();
    curl_easy_setopt(h, CURLOPT_URL, url.c_str());
    curl_easy_setopt(h, CURLOPT_PROXY, "");
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, 3000L);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, timeout);
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, this);
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers.get());
    if (!data.empty()) {
        body = std::move(data);
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    }
    if (curl_multi_add_handle(multi.get(), h) != CURLM_OK) throw Error(service + " に接続できません");
}

bool HttpRequest::poll() {
    int running = 0;
    if (curl_multi_perform(multi.get(), &running) != CURLM_OK) throw Error(service + " との通信に失敗しました");
    curl_easy_getinfo(easy.get(), CURLINFO_RESPONSE_CODE, &status);
    if (running) return false;
    int left = 0;
    auto* msg = curl_multi_info_read(multi.get(), &left);
    if (!msg || msg->msg != CURLMSG_DONE) throw Error(service + " の応答を取得できません");
    if (msg->data.result == CURLE_OPERATION_TIMEDOUT) throw Error(service + " の応答がタイムアウトしました");
    if (msg->data.result == CURLE_WRITE_ERROR) throw Error(service + " の応答が大きすぎます");
    if (msg->data.result != CURLE_OK) throw Error(service + " に接続できません。接続先を確認してください");
    return true;
}
}
