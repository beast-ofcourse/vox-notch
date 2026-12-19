#include "http.hpp"

#include <mutex>

// libcurl ships at runtime (required by curl) but its -devel headers are not
// installed. These are the stable public C ABI symbols and option ids used here.
namespace {

extern "C" {
struct curl_slist {
    char* data;
    curl_slist* next;
};
void* curl_easy_init(void);
void curl_easy_cleanup(void* curl);
int curl_easy_setopt(void* curl, int option, ...);
int curl_easy_perform(void* curl);
int curl_easy_getinfo(void* curl, int info, ...);
const char* curl_easy_strerror(int code);
curl_slist* curl_slist_append(curl_slist* list, const char* data);
void curl_slist_free_all(curl_slist* list);
int curl_global_init(long flags);
}

constexpr int kOptWriteData = 10001;
constexpr int kOptUrl = 10002;
constexpr int kOptErrorBuffer = 10010;
constexpr int kOptPostFields = 10015;
constexpr int kOptHttpHeader = 10023;
constexpr int kOptPost = 47;
constexpr int kOptPostFieldSize = 60;
constexpr int kOptNoSignal = 99;
constexpr int kOptTimeoutMs = 155;
constexpr int kOptConnectTimeoutMs = 156;
constexpr int kOptWriteFunction = 20011;
constexpr int kOptAcceptEncoding = 10102;
constexpr int kInfoResponseCode = 0x200002;
constexpr long kGlobalDefault = 3;

struct WriteContext {
    const std::function<bool(const char*, size_t)>* on_chunk;
    std::string* raw;
};

size_t write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<WriteContext*>(userdata);
    size_t n = size * nmemb;
    if (ctx->raw) ctx->raw->append(ptr, n);
    if (ctx->on_chunk && *ctx->on_chunk) {
        if (!(*ctx->on_chunk)(ptr, n)) return 0;
    }
    return n;
}

}  // namespace

HttpClient::HttpClient() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(kGlobalDefault); });
    curl_ = curl_easy_init();
}

HttpClient::~HttpClient() {
    if (curl_) curl_easy_cleanup(curl_);
}

bool HttpClient::post(const std::string& url, const std::vector<HttpHeader>& headers,
                      const std::string& body, int timeout_ms,
                      const std::function<bool(const char*, size_t)>& on_chunk,
                      std::string& raw_body, long& status, std::string& err) {
    if (!curl_) {
        err = "curl_easy_init failed";
        return false;
    }
    curl_slist* hdrs = curl_slist_append(nullptr, "Content-Type: application/json");
    for (const auto& h : headers) {
        std::string line = h.name + ": " + h.value;
        hdrs = curl_slist_append(hdrs, line.c_str());
    }

    raw_body.clear();
    char errbuf[256] = {0};
    WriteContext ctx{&on_chunk, &raw_body};
    long timeout = timeout_ms > 0 ? static_cast<long>(timeout_ms) : 0L;
    curl_easy_setopt(curl_, kOptUrl, url.c_str());
    curl_easy_setopt(curl_, kOptPost, 1L);
    curl_easy_setopt(curl_, kOptPostFields, body.data());
    curl_easy_setopt(curl_, kOptPostFieldSize, static_cast<long>(body.size()));
    curl_easy_setopt(curl_, kOptHttpHeader, hdrs);
    curl_easy_setopt(curl_, kOptWriteFunction, &write_cb);
    curl_easy_setopt(curl_, kOptWriteData, &ctx);
    curl_easy_setopt(curl_, kOptErrorBuffer, errbuf);
    curl_easy_setopt(curl_, kOptNoSignal, 1L);
    curl_easy_setopt(curl_, kOptAcceptEncoding, "");
    curl_easy_setopt(curl_, kOptTimeoutMs, timeout);
    curl_easy_setopt(curl_, kOptConnectTimeoutMs, timeout);

    int rc = curl_easy_perform(curl_);
    curl_slist_free_all(hdrs);

    status = 0;
    curl_easy_getinfo(curl_, kInfoResponseCode, &status);
    if (rc != 0) {
        err = errbuf[0] ? errbuf : curl_easy_strerror(rc);
        return false;
    }
    err.clear();
    return true;
}
