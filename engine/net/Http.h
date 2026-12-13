#pragma once
#include <string>
#include <utility>
#include <vector>

namespace mvr::net {

struct HttpResponse {
    int status = 0;     // 0 = no answer at all (offline, DNS failure, timeout, or no HTTP support in this build)
    std::string body;   // at most kMaxBody bytes
    std::string error;  // why status is 0
    bool ok() const { return status >= 200 && status < 300; }
};

constexpr size_t kMaxBody = 8u << 20;

// One blocking HTTP(S) request with hard timeouts. Safe to call from a worker thread (the game always does). Per platform:
//   Windows  WinHTTP (system certificates).
//   macOS    system libcurl (HttpMac.cpp).
//   Android  java.net.HttpURLConnection over JNI (HttpAndroid.cpp + HttpBridge.java), system certificates, INTERNET permission.
//   Wii U    sockets + the console's NSSL TLS stack (HttpWiiU.cpp), HTTP/1.1 from HttpWire.cpp; roots in HttpWiiUCerts.h.
//   3DS      the console's httpc service + TLS (HttpN3ds.cpp), ISRG roots from HttpWiiUCerts.h.
//   others   plain-HTTP sockets (HttpSockets.cpp); https returns status 0 with an error.
// Any failure (offline, DNS, timeout, bad TLS) is status 0 with `error` set; the online code shows its friendly offline text.
HttpResponse httpRequest(const std::string& method, const std::string& url, const std::string& body,
                         const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs = 5000);

}  // namespace mvr::net
