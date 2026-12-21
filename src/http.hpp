#pragma once

#include <curl/curl.h>
#include <memory>
#include <string>

namespace gmd {
// One nonblocking request, driven by the terminal loop. Dropping it cancels
// the transfer, including while waiting for the first byte.
class HttpRequest {
    std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)> multi{curl_multi_init(), curl_multi_cleanup};
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> easy{curl_easy_init(), curl_easy_cleanup};
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers{nullptr, curl_slist_free_all};
    std::string service, body;
    size_t remaining;
    static size_t receive(char*, size_t, size_t, void*) noexcept;

public:
    std::string incoming;
    long status = 0;
    HttpRequest(const char* name, size_t limit);
    ~HttpRequest();
    void header(const std::string& value);
    void start(const std::string& url, long timeout, std::string data = {});
    bool poll();
};
}
