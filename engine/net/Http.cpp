#include "engine/net/Http.h"

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>

namespace mvr::net {
namespace {
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
// WinHTTP error numbers worth telling apart. The words "certificate" / "secure" make the online code say it is a certificate problem
// (game/levels/ServerList.cpp tlsProblemMessage) instead of "offline".
std::string winhttpReason(DWORD e) {
    switch (e) {
        case 12037: return "certificate has expired (date invalid)";
        case 12038: return "certificate name does not match the address (CN invalid)";
        case 12044: return "the server wants a client certificate";
        case 12045: return "certificate not trusted (invalid CA)";
        case 12157: case 12175: return "secure connection failed (TLS / certificate problem)";
        case 12007: return "cannot find the server (name not resolved)";
        case 12029: return "cannot connect";
        case 12002: case 12152: return "no answer (timeout)";
        default: return "no answer (error " + std::to_string(e) + ")";
    }
}
struct Handle {
    HINTERNET h = nullptr;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};
}  // namespace

HttpResponse httpRequest(const std::string& method, const std::string& url, const std::string& body,
                         const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs) {
    HttpResponse res;
    const std::wstring wurl = widen(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    uc.dwSchemeLength = uc.dwHostNameLength = uc.dwUrlPathLength = uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc) || (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS)) {
        res.error = "bad URL";
        return res;
    }
    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    const std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength + uc.dwExtraInfoLength);
    Handle session;
    session.h = WinHttpOpen(L"MultiverseRevival/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.h) { res.error = "no network stack"; return res; }
    WinHttpSetTimeouts(session.h, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    Handle conn;
    conn.h = WinHttpConnect(session.h, host.c_str(), uc.nPort, 0);
    if (!conn.h) { res.error = "cannot connect"; return res; }
    Handle req;
    req.h = WinHttpOpenRequest(conn.h, widen(method).c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                               uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!req.h) { res.error = "cannot open request"; return res; }
    std::wstring hdr;
    for (const auto& h : headers) hdr += widen(h.first + ": " + h.second) + L"\r\n";
    const DWORD len = static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(req.h, hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(), static_cast<DWORD>(-1L),
                            body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()), len, len, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) {
        res.error = winhttpReason(GetLastError());
        return res;
    }
    DWORD code = 0, sz = sizeof code;
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
    res.status = static_cast<int>(code);
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req.h, &avail) || avail == 0) break;
        if (res.body.size() + avail > kMaxBody) { res.status = 0; res.error = "reply too big"; res.body.clear(); return res; }
        const size_t at = res.body.size();
        res.body.resize(at + avail);
        DWORD got = 0;
        if (!WinHttpReadData(req.h, &res.body[at], avail, &got)) { res.status = 0; res.error = "read failed"; res.body.clear(); return res; }
        res.body.resize(at + got);
    }
    return res;
}

}  // namespace mvr::net
#elif defined(__ANDROID__)
// Android: java.net.HttpURLConnection through com.antonretro.multiverse.HttpBridge (HttpAndroid.cpp), so https uses the system
// certificates and the INTERNET permission in the manifest.
namespace mvr::net {
HttpResponse httpRequestAndroid(const std::string& method, const std::string& url, const std::string& body,
                                const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs);
HttpResponse httpRequest(const std::string& method, const std::string& url, const std::string& body,
                         const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs) {
    return httpRequestAndroid(method, url, body, headers, timeoutMs);
}
}  // namespace mvr::net
#elif defined(__WIIU__)
// Wii U: sockets + the console's own TLS stack (NSSL), HTTP/1.1 written in HttpWire.cpp (HttpWiiU.cpp).
namespace mvr::net {
HttpResponse httpRequestWiiU(const std::string& method, const std::string& url, const std::string& body,
                             const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs);
HttpResponse httpRequest(const std::string& method, const std::string& url, const std::string& body,
                         const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs) {
    return httpRequestWiiU(method, url, body, headers, timeoutMs);
}
}  // namespace mvr::net
#elif defined(__WII__)
// Wii: online is off for Beta 5 (libogc has net_* sockets but no TLS; docs gaps_wii.md). Every request answers "not available".
namespace mvr::net {
HttpResponse httpRequest(const std::string&, const std::string&, const std::string&,
                         const std::vector<std::pair<std::string, std::string>>&, int) {
    HttpResponse res;
    res.status = 0;
    res.error = "online is not available on the Wii yet";
    return res;
}
}  // namespace mvr::net
#elif defined(__3DS__)
// 3DS: the console's httpc service and TLS stack (HttpN3ds.cpp defines httpRequest).
#elif defined(__APPLE__)
// macOS: the system libcurl handles both HTTP and HTTPS in HttpMac.cpp.
#else
// Other desktops (Linux): plain-HTTP sockets only; https answers "not available".
#include "engine/net/HttpWire.h"
namespace mvr::net {
HttpResponse httpRequest(const std::string& method, const std::string& url, const std::string& body,
                         const std::vector<std::pair<std::string, std::string>>& headers, int timeoutMs) {
    return httpRequestSockets(method, url, body, headers, timeoutMs);
}
}  // namespace mvr::net
#endif
