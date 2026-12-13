#include "engine/net/Http.h"
#include <curl/curl.h>
#include <memory>

namespace mvr::net {
namespace {

size_t receiveBody(char* bytes, size_t size, size_t count, void* context) {
    auto& body = *static_cast<std::string*>(context);
    if (!size || count > (kMaxBody - body.size()) / size) return 0;
    body.append(bytes, size * count);
    return size * count;
}

}  // namespace

HttpResponse httpRequest(const std::string& method, const std::string& url, const std::string& body,
                         const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs) {
    if ((!url.starts_with("https://") && !url.starts_with("http://")) || url.find('\0') != std::string::npos)
        return {0, {}, "bad URL"};
    // These requests can outlive the screen that started them. Initialise once for the process
    // and give each worker its own handle. Keep certificate and hostname checks enabled.
    static const auto init = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (init != CURLE_OK) return {0, {}, curl_easy_strerror(init)};
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
    CURL* curl = handle.get();
    if (!curl) return {0, {}, "no network stack"};

    curl_slist* list = nullptr;
    for (const auto& [name, value] : headers) {
        auto* next = curl_slist_append(list, (name + ": " + value).c_str());
        if (!next) {
            curl_slist_free_all(list);
            return {0, {}, "cannot create request headers"};
        }
        list = next;
    }
    HttpResponse response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "MultiverseRevival/1.0");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeoutMs));
    // Don't forward the level server's device key to another host on a redirect.
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    if (!body.empty() || method == "POST") {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receiveBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
    const CURLcode result = curl_easy_perform(curl);
    curl_slist_free_all(list);
    if (result == CURLE_OPERATION_TIMEDOUT) return {0, {}, "no answer (timeout)"};
    if (result == CURLE_WRITE_ERROR) return {0, {}, "response too large"};
    if (result != CURLE_OK) return {0, {}, curl_easy_strerror(result)};
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    response.status = static_cast<int>(status);
    return response;
}

}  // namespace mvr::net
