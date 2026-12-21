#include "offsets/http.h"

#ifdef __linux__

#include <curl/curl.h>

#include <mutex>

namespace offsets::http {

namespace {

std::once_flag g_curl_once;

std::size_t write_callback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    const std::size_t bytes = size * nmemb;
    std::string* body = static_cast<std::string*>(userdata);
    if (body->size() + bytes > 32u * 1024u * 1024u) return 0; // abort oversized responses
    body->append(ptr, bytes);
    return bytes;
}

std::string curl_reason(CURLcode code) {
    switch (code) {
        case CURLE_OPERATION_TIMEDOUT: return "timeout";
        case CURLE_COULDNT_RESOLVE_HOST: return "host not found";
        case CURLE_COULDNT_CONNECT: return "cannot connect";
        case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_SSL_CACERT_BADFILE: return "TLS error";
        default: return curl_easy_strerror(code);
    }
}

} // namespace

bool get(const std::string& url, std::string& body, std::string& error, int timeout_ms) {
    body.clear();
    error.clear();
    std::call_once(g_curl_once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });

    CURL* curl = curl_easy_init();
    if (!curl) {
        error = "http init failed";
        return false;
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "x3d-offsets-updater/1.0");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 8000L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout_ms));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);

    const CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        error = curl_reason(rc);
        curl_easy_cleanup(curl);
        body.clear();
        return false;
    }

    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    if (status != 200) {
        error = "http " + std::to_string(status);
        body.clear();
        return false;
    }
    if (body.empty()) {
        error = "empty response";
        return false;
    }
    return true;
}

} // namespace offsets::http

#endif // __linux__
