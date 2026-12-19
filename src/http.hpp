#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

struct HttpHeader {
    std::string name;
    std::string value;
};

// One reusable libcurl easy handle: keeps HTTP connections alive across requests.
class HttpClient {
public:
    HttpClient();
    ~HttpClient();
    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;

    // Returns true when the transfer completed; inspect `status` for HTTP errors.
    // Returning false from on_chunk aborts the transfer. Raw body is always accumulated.
    bool post(const std::string& url, const std::vector<HttpHeader>& headers, const std::string& body,
              int timeout_ms, const std::function<bool(const char*, size_t)>& on_chunk,
              std::string& raw_body, long& status, std::string& err);

private:
    void* curl_ = nullptr;
};
