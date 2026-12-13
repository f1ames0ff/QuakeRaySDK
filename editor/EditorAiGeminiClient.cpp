// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//

#include "EditorAiGeminiClient.h"

#include "Assets.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#    include <winhttp.h>
#else
#    include <dlfcn.h>
#endif

namespace
{

constexpr char kGeminiApiBase[] = "https://generativelanguage.googleapis.com/v1beta/models/";
constexpr uint32_t kGeminiMinCanvasDim = 512u;
constexpr uint32_t kGeminiMaxCanvasDim = 1024u;
constexpr uint32_t kMaxOutputUpscaleDim = 2048u;

void ReportProgress(const EditorAiProgressCallback &cb, int32_t pct, const char *stage)
{
    if (cb)
    {
        cb(pct, stage);
    }
}

bool IsCancelled(const std::atomic<bool> *cancelRequested)
{
    return cancelRequested != nullptr && cancelRequested->load(std::memory_order_relaxed);
}

std::string TrimString(std::string_view sv)
{
    size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start])) != 0)
    {
        start++;
    }
    size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1])) != 0)
    {
        end--;
    }
    return std::string(sv.substr(start, end - start));
}

uint32_t ComputeCrc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
    {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
        {
            const uint32_t mask = uint32_t(-int32_t(crc & 1u));
            crc = (crc >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

uint32_t ComputeAdler32(const uint8_t *data, size_t len)
{
    constexpr uint32_t kMod = 65521u;
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    for (size_t i = 0; i < len; i++)
    {
        s1 = (s1 + data[i]) % kMod;
        s2 = (s2 + s1) % kMod;
    }
    return (s2 << 16u) | s1;
}

void AppendBigEndianU32(std::vector<uint8_t> &out, uint32_t v)
{
    out.push_back(uint8_t((v >> 24u) & 0xFFu));
    out.push_back(uint8_t((v >> 16u) & 0xFFu));
    out.push_back(uint8_t((v >> 8u) & 0xFFu));
    out.push_back(uint8_t(v & 0xFFu));
}

void AppendPngChunk(std::vector<uint8_t> &out, const char type[4], const uint8_t *data,
                    size_t len)
{
    AppendBigEndianU32(out, uint32_t(len));
    const size_t crcStart = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0u && data != nullptr)
    {
        out.insert(out.end(), data, data + len);
    }
    const uint32_t crc = ComputeCrc32(out.data() + crcStart, 4u + len);
    AppendBigEndianU32(out, crc);
}

void BuildStoredZlibStream(const std::vector<uint8_t> &raw, std::vector<uint8_t> &outZlib)
{
    constexpr size_t kMaxBlock = 65535u;
    const size_t blockCount = std::max<size_t>(1u, (raw.size() + kMaxBlock - 1u) / kMaxBlock);
    outZlib.clear();
    outZlib.reserve(2u + raw.size() + blockCount * 5u + 4u);
    outZlib.push_back(0x78u);
    outZlib.push_back(0x01u);

    size_t offset = 0u;
    while (offset < raw.size() || offset == 0u)
    {
        const size_t take = std::min(kMaxBlock, raw.size() - offset);
        const bool isFinal = (offset + take) >= raw.size();
        const uint16_t len = uint16_t(take);
        const uint16_t nlen = uint16_t(~len);
        outZlib.push_back(isFinal ? 0x01u : 0x00u);
        outZlib.push_back(uint8_t(len & 0xFFu));
        outZlib.push_back(uint8_t((len >> 8u) & 0xFFu));
        outZlib.push_back(uint8_t(nlen & 0xFFu));
        outZlib.push_back(uint8_t((nlen >> 8u) & 0xFFu));
        if (take > 0u)
        {
            outZlib.insert(outZlib.end(), raw.data() + offset, raw.data() + offset + take);
        }
        offset += take;
        if (isFinal)
        {
            break;
        }
    }
    AppendBigEndianU32(outZlib, ComputeAdler32(raw.data(), raw.size()));
}

int Base64Value(char ch)
{
    if (ch >= 'A' && ch <= 'Z')
        return ch - 'A';
    if (ch >= 'a' && ch <= 'z')
        return 26 + (ch - 'a');
    if (ch >= '0' && ch <= '9')
        return 52 + (ch - '0');
    if (ch == '+')
        return 62;
    if (ch == '/')
        return 63;
    return -1;
}

void AppendUtf8Codepoint(uint32_t cp, std::string &out)
{
    if (cp <= 0x7Fu)
    {
        out.push_back(char(cp));
    }
    else if (cp <= 0x7FFu)
    {
        out.push_back(char(0xC0u | (cp >> 6u)));
        out.push_back(char(0x80u | (cp & 0x3Fu)));
    }
    else if (cp <= 0xFFFFu)
    {
        out.push_back(char(0xE0u | (cp >> 12u)));
        out.push_back(char(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(char(0x80u | (cp & 0x3Fu)));
    }
    else if (cp <= 0x10FFFFu)
    {
        out.push_back(char(0xF0u | (cp >> 18u)));
        out.push_back(char(0x80u | ((cp >> 12u) & 0x3Fu)));
        out.push_back(char(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(char(0x80u | (cp & 0x3Fu)));
    }
}

struct JsonReader
{
    const std::string &src;
    size_t pos = 0u;

    void SkipWs()
    {
        while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos])) != 0)
        {
            pos++;
        }
    }

    bool Consume(char expected)
    {
        SkipWs();
        if (pos < src.size() && src[pos] == expected)
        {
            pos++;
            return true;
        }
        return false;
    }

    bool Peek(char expected)
    {
        SkipWs();
        return pos < src.size() && src[pos] == expected;
    }
};

bool ParseHex4(const std::string &src, size_t pos, uint32_t &outVal)
{
    if (pos + 4u > src.size())
    {
        return false;
    }
    uint32_t v = 0u;
    for (size_t i = 0; i < 4u; i++)
    {
        const unsigned char c = static_cast<unsigned char>(src[pos + i]);
        uint32_t d = 0u;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'f')
            d = 10u + (c - 'a');
        else if (c >= 'A' && c <= 'F')
            d = 10u + (c - 'A');
        else
            return false;
        v = (v << 4u) | d;
    }
    outVal = v;
    return true;
}

bool ParseJsonString(JsonReader &r, std::string &out)
{
    if (!r.Consume('"'))
    {
        return false;
    }
    out.clear();
    while (r.pos < r.src.size())
    {
        const char ch = r.src[r.pos++];
        if (ch == '"')
        {
            return true;
        }
        if (ch != '\\')
        {
            out.push_back(ch);
            continue;
        }
        if (r.pos >= r.src.size())
        {
            return false;
        }
        const char esc = r.src[r.pos++];
        switch (esc)
        {
        case '"':
        case '\\':
        case '/':
            out.push_back(esc);
            break;
        case 'b':
            out.push_back('\b');
            break;
        case 'f':
            out.push_back('\f');
            break;
        case 'n':
            out.push_back('\n');
            break;
        case 'r':
            out.push_back('\r');
            break;
        case 't':
            out.push_back('\t');
            break;
        case 'u':
        {
            uint32_t cp = 0u;
            if (!ParseHex4(r.src, r.pos, cp))
                return false;
            r.pos += 4u;
            if (cp >= 0xD800u && cp <= 0xDBFFu && r.pos + 6u <= r.src.size() &&
                r.src[r.pos] == '\\' && r.src[r.pos + 1u] == 'u')
            {
                uint32_t low = 0u;
                if (ParseHex4(r.src, r.pos + 2u, low) && low >= 0xDC00u && low <= 0xDFFFu)
                {
                    r.pos += 6u;
                    cp = 0x10000u + (((cp - 0xD800u) << 10u) | (low - 0xDC00u));
                }
            }
            AppendUtf8Codepoint(cp, out);
            break;
        }
        default:
            return false;
        }
    }
    return false;
}

bool SkipJsonValue(JsonReader &r, int depth);

bool SkipJsonComposite(JsonReader &r, char closeCh, int depth)
{
    if (!r.Consume(closeCh == '}' ? '{' : '['))
    {
        return false;
    }
    if (r.Consume(closeCh))
    {
        return true;
    }
    while (r.pos < r.src.size())
    {
        if (closeCh == '}')
        {
            std::string k;
            if (!ParseJsonString(r, k) || !r.Consume(':'))
                return false;
        }
        if (!SkipJsonValue(r, depth + 1))
            return false;
        if (r.Consume(','))
            continue;
        return r.Consume(closeCh);
    }
    return false;
}

bool SkipJsonValue(JsonReader &r, int depth)
{
    if (depth > 32)
        return false;
    r.SkipWs();
    if (r.pos >= r.src.size())
        return false;
    const char ch = r.src[r.pos];
    if (ch == '"')
    {
        std::string dummy;
        return ParseJsonString(r, dummy);
    }
    if (ch == '{' || ch == '[')
    {
        return SkipJsonComposite(r, ch == '{' ? '}' : ']', depth);
    }
    const size_t start = r.pos;
    while (r.pos < r.src.size() && r.src[r.pos] != ',' && r.src[r.pos] != '}' &&
           r.src[r.pos] != ']' && std::isspace(static_cast<unsigned char>(r.src[r.pos])) == 0)
    {
        r.pos++;
    }
    return r.pos > start;
}

template <typename FieldHandler>
bool WalkJsonObject(JsonReader &r, int depth, const FieldHandler &handler)
{
    if (depth > 32 || !r.Consume('{'))
        return false;
    if (r.Consume('}'))
        return true;
    while (r.pos < r.src.size())
    {
        std::string key;
        if (!ParseJsonString(r, key) || !r.Consume(':'))
            return false;
        if (!handler(key))
            return false;
        if (r.Consume(','))
            continue;
        return r.Consume('}');
    }
    return false;
}

template <typename ElemHandler>
bool WalkJsonArray(JsonReader &r, int depth, const ElemHandler &handler)
{
    if (depth > 32 || !r.Consume('['))
        return false;
    if (r.Consume(']'))
        return true;
    while (r.pos < r.src.size())
    {
        if (!handler())
            return false;
        if (r.Consume(','))
            continue;
        return r.Consume(']');
    }
    return false;
}

bool ParseInlineDataObject(JsonReader &r, int depth, ParsedGeminiImageResponse &out)
{
    std::string mime;
    std::string b64;
    const bool ok = WalkJsonObject(r, depth, [&](const std::string &key) {
        if (key == "mimeType" || key == "mime_type")
            return ParseJsonString(r, mime);
        if (key == "data")
            return ParseJsonString(r, b64);
        return SkipJsonValue(r, depth + 1);
    });
    if (!ok)
        return false;
    if (!out.hasImage && !b64.empty())
    {
        std::vector<uint8_t> decoded;
        if (DecodeBase64(b64, decoded) && !decoded.empty())
        {
            out.hasImage = true;
            out.mimeType = std::move(mime);
            out.imageBytes = std::move(decoded);
        }
    }
    return true;
}

bool ParsePartObject(JsonReader &r, int depth, ParsedGeminiImageResponse &out)
{
    return WalkJsonObject(r, depth, [&](const std::string &key) {
        if (key == "text")
        {
            std::string text;
            if (!ParseJsonString(r, text))
                return false;
            if (!text.empty())
            {
                if (!out.textMessage.empty())
                    out.textMessage += "\n";
                out.textMessage += text;
            }
            return true;
        }
        if ((key == "inlineData" || key == "inline_data") && r.Peek('{'))
        {
            return ParseInlineDataObject(r, depth + 1, out);
        }
        return SkipJsonValue(r, depth + 1);
    });
}

bool ParseCandidateObject(JsonReader &r, int depth, ParsedGeminiImageResponse &out)
{
    return WalkJsonObject(r, depth, [&](const std::string &key) {
        if (key == "content" && r.Peek('{'))
        {
            return WalkJsonObject(r, depth + 1, [&](const std::string &ckey) {
                if (ckey == "parts" && r.Peek('['))
                {
                    return WalkJsonArray(r, depth + 2,
                                         [&]() { return ParsePartObject(r, depth + 3, out); });
                }
                return SkipJsonValue(r, depth + 2);
            });
        }
        if (key == "finishMessage" && out.textMessage.empty() && r.Peek('"'))
        {
            return ParseJsonString(r, out.textMessage);
        }
        return SkipJsonValue(r, depth + 1);
    });
}

#if defined(_WIN32)
struct ScopedWinHttp
{
    HINTERNET h = nullptr;
    ~ScopedWinHttp()
    {
        if (h != nullptr)
        {
            WinHttpCloseHandle(h);
        }
    }
};

std::mutex &ActiveWinHttpMutex()
{
    static std::mutex m;
    return m;
}

HINTERNET &ActiveWinHttpRequestHandle()
{
    static HINTERNET h = nullptr;
    return h;
}

void RegisterActiveWinHttpRequest(HINTERNET req)
{
    std::lock_guard<std::mutex> lock(ActiveWinHttpMutex());
    ActiveWinHttpRequestHandle() = req;
}

void CloseOrUnregisterWinHttpRequest(HINTERNET req)
{
    bool shouldClose = false;
    {
        std::lock_guard<std::mutex> lock(ActiveWinHttpMutex());
        if (ActiveWinHttpRequestHandle() == req)
        {
            ActiveWinHttpRequestHandle() = nullptr;
            shouldClose = (req != nullptr);
        }
    }
    if (shouldClose)
    {
        WinHttpCloseHandle(req);
    }
}

std::wstring ToWideAscii(std::string_view text)
{
    std::wstring out;
    out.reserve(text.size());
    for (unsigned char ch : text)
    {
        out.push_back(wchar_t(ch));
    }
    return out;
}

bool PostHttpsWinHttp(const std::string &url, const std::string &apiKey,
                      const std::string &requestBody, const std::atomic<bool> *cancelRequested,
                      EditorAiGeminiHttpResponse &outResp)
{
    const std::wstring wUrl = ToWideAscii(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = DWORD(-1);
    uc.dwUrlPathLength = DWORD(-1);
    uc.dwExtraInfoLength = DWORD(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), DWORD(wUrl.size()), 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS)
    {
        outResp.transportError = "Invalid Gemini HTTPS URL.";
        return false;
    }

    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path =
        uc.dwUrlPathLength > 0 ? std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength) : L"/";
    if (uc.dwExtraInfoLength > 0)
    {
        path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }

    ScopedWinHttp hSession{ WinHttpOpen(L"QuakeRayEditor/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0) };
    if (!hSession.h)
    {
        outResp.transportError = "WinHttpOpen failed.";
        return false;
    }
    WinHttpSetTimeouts(hSession.h, 20000, 20000, 30000, 120000);

    ScopedWinHttp hConnect{ WinHttpConnect(hSession.h, host.c_str(), uc.nPort, 0) };
    HINTERNET rawReq = hConnect.h ? WinHttpOpenRequest(hConnect.h, L"POST", path.c_str(), nullptr,
                                                       WINHTTP_NO_REFERER,
                                                       WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                       WINHTTP_FLAG_SECURE)
                                  : nullptr;
    if (!rawReq)
    {
        outResp.transportError = "WinHttpOpenRequest failed.";
        return false;
    }

    RegisterActiveWinHttpRequest(rawReq);
    const std::wstring headers =
        L"Content-Type: application/json\r\nx-goog-api-key: " + ToWideAscii(apiKey) + L"\r\n";
    if (IsCancelled(cancelRequested))
    {
        CloseOrUnregisterWinHttpRequest(rawReq);
        outResp.cancelled = true;
        outResp.transportError = "Cancelled";
        return false;
    }
    if (!WinHttpSendRequest(rawReq, headers.c_str(), DWORD(headers.size()),
                            const_cast<char *>(requestBody.data()), DWORD(requestBody.size()),
                            DWORD(requestBody.size()), 0) ||
        !WinHttpReceiveResponse(rawReq, nullptr))
    {
        CloseOrUnregisterWinHttpRequest(rawReq);
        outResp.cancelled = IsCancelled(cancelRequested);
        outResp.transportError =
            outResp.cancelled ? "Cancelled" : "Failed contacting Gemini API endpoint.";
        return false;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (WinHttpQueryHeaders(rawReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                            WINHTTP_NO_HEADER_INDEX))
    {
        outResp.statusCode = long(status);
    }

    outResp.body.clear();
    for (;;)
    {
        if (IsCancelled(cancelRequested))
        {
            CloseOrUnregisterWinHttpRequest(rawReq);
            outResp.cancelled = true;
            outResp.transportError = "Cancelled";
            return false;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(rawReq, &avail) || avail == 0)
        {
            break;
        }
        std::string chunk(avail, '\0');
        DWORD readBytes = 0;
        if (!WinHttpReadData(rawReq, chunk.data(), avail, &readBytes) || readBytes == 0)
        {
            break;
        }
        chunk.resize(readBytes);
        outResp.body += chunk;
    }
    CloseOrUnregisterWinHttpRequest(rawReq);
    return true;
}
#else
struct CurlPostApi
{
    using GlobalInitFn = int (*)(long);
    using EasyInitFn = void *(*)();
    using EasySetOptFn = int (*)(void *, int, ...);
    using EasyPerformFn = int (*)(void *);
    using EasyGetInfoFn = int (*)(void *, int, ...);
    using EasyCleanupFn = void (*)(void *);
    using EasyStrErrorFn = const char *(*)(int);
    using SlistAppendFn = void *(*)(void *, const char *);
    using SlistFreeAllFn = void (*)(void *);

    void *libHandle = nullptr;
    GlobalInitFn globalInit = nullptr;
    EasyInitFn easyInit = nullptr;
    EasySetOptFn easySetOpt = nullptr;
    EasyPerformFn easyPerform = nullptr;
    EasyGetInfoFn easyGetInfo = nullptr;
    EasyCleanupFn easyCleanup = nullptr;
    EasyStrErrorFn easyStrError = nullptr;
    SlistAppendFn slistAppend = nullptr;
    SlistFreeAllFn slistFreeAll = nullptr;

    ~CurlPostApi()
    {
        if (libHandle != nullptr)
        {
            dlclose(libHandle);
            libHandle = nullptr;
        }
    }
};

template <typename Fn>
bool ResolveCurlSym(void *lib, const char *name, Fn &outFn)
{
    outFn = reinterpret_cast<Fn>(dlsym(lib, name));
    return outFn != nullptr;
}

const CurlPostApi *LoadCurlPostApi(std::string &outError)
{
    static CurlPostApi api;
    static std::once_flag once;
    static bool initOk = false;
    static std::string initErr;

    std::call_once(once, []() {
        api.libHandle = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
        if (api.libHandle == nullptr)
        {
            api.libHandle = dlopen("libcurl.so", RTLD_NOW | RTLD_LOCAL);
        }
        if (api.libHandle == nullptr)
        {
            initErr = "libcurl.so.4 not found for Gemini API HTTPS requests.";
            return;
        }
        const bool ok = ResolveCurlSym(api.libHandle, "curl_global_init", api.globalInit) &&
                        ResolveCurlSym(api.libHandle, "curl_easy_init", api.easyInit) &&
                        ResolveCurlSym(api.libHandle, "curl_easy_setopt", api.easySetOpt) &&
                        ResolveCurlSym(api.libHandle, "curl_easy_perform", api.easyPerform) &&
                        ResolveCurlSym(api.libHandle, "curl_easy_getinfo", api.easyGetInfo) &&
                        ResolveCurlSym(api.libHandle, "curl_easy_cleanup", api.easyCleanup) &&
                        ResolveCurlSym(api.libHandle, "curl_easy_strerror", api.easyStrError) &&
                        ResolveCurlSym(api.libHandle, "curl_slist_append", api.slistAppend) &&
                        ResolveCurlSym(api.libHandle, "curl_slist_free_all", api.slistFreeAll);
        if (!ok)
        {
            initErr = "Required libcurl symbols are missing.";
            return;
        }
        api.globalInit(3L);
        initOk = true;
    });

    if (!initOk)
    {
        outError = initErr;
        return nullptr;
    }
    return &api;
}

struct CurlPostState
{
    std::string *body = nullptr;
    const std::atomic<bool> *cancelRequested = nullptr;
    bool cancelled = false;
};

size_t CurlPostWriteCb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    auto *st = static_cast<CurlPostState *>(userdata);
    if (st != nullptr && IsCancelled(st->cancelRequested))
    {
        st->cancelled = true;
        return 0u;
    }
    const size_t bytes = size * nmemb;
    if (st == nullptr || st->body == nullptr || (st->body->size() + bytes) > (128u * 1024u * 1024u))
    {
        return 0u;
    }
    st->body->append(ptr, bytes);
    return bytes;
}

int CurlPostXferCb(void *clientp, int64_t, int64_t, int64_t, int64_t)
{
    auto *st = static_cast<CurlPostState *>(clientp);
    if (st != nullptr && IsCancelled(st->cancelRequested))
    {
        st->cancelled = true;
        return 1;
    }
    return 0;
}

bool PostHttpsLibCurl(const std::string &url, const std::string &apiKey,
                      const std::string &requestBody, const std::atomic<bool> *cancelRequested,
                      EditorAiGeminiHttpResponse &outResp)
{
    const CurlPostApi *curl = LoadCurlPostApi(outResp.transportError);
    if (curl == nullptr)
    {
        return false;
    }
    void *easy = curl->easyInit();
    if (easy == nullptr)
    {
        outResp.transportError = "curl_easy_init failed.";
        return false;
    }

    const std::string keyHeader = "x-goog-api-key: " + apiKey;
    void *headers = curl->slistAppend(nullptr, "Content-Type: application/json");
    headers = curl->slistAppend(headers, keyHeader.c_str());

    CurlPostState st{ &outResp.body, cancelRequested, false };
    outResp.body.clear();
    outResp.statusCode = 0;

    curl->easySetOpt(easy, 10002, url.c_str());               // CURLOPT_URL
    curl->easySetOpt(easy, 10023, headers);                   // CURLOPT_HTTPHEADER
    curl->easySetOpt(easy, 47, 1L);                           // CURLOPT_POST
    curl->easySetOpt(easy, 10015, requestBody.data());        // CURLOPT_POSTFIELDS
    curl->easySetOpt(easy, 60, long(requestBody.size()));     // CURLOPT_POSTFIELDSIZE
    curl->easySetOpt(easy, 20011, &CurlPostWriteCb);          // CURLOPT_WRITEFUNCTION
    curl->easySetOpt(easy, 10001, &st);                       // CURLOPT_WRITEDATA
    curl->easySetOpt(easy, 20219, &CurlPostXferCb);           // CURLOPT_XFERINFOFUNCTION
    curl->easySetOpt(easy, 10057, &st);                       // CURLOPT_XFERINFODATA
    curl->easySetOpt(easy, 43, 0L);                           // CURLOPT_NOPROGRESS
    curl->easySetOpt(easy, 78, 20L);                          // CURLOPT_CONNECTTIMEOUT
    curl->easySetOpt(easy, 13, 120L);                         // CURLOPT_TIMEOUT
    curl->easySetOpt(easy, 99, 1L);                           // CURLOPT_NOSIGNAL
    curl->easySetOpt(easy, 10018, "QuakeRayEditor/1.0");      // CURLOPT_USERAGENT

    const int rc = curl->easyPerform(easy);
    if (rc == 0)
    {
        curl->easyGetInfo(easy, 2097154, &outResp.statusCode); // CURLINFO_RESPONSE_CODE
    }
    curl->slistFreeAll(headers);
    curl->easyCleanup(easy);

    if (rc == 0)
    {
        return true;
    }
    if (st.cancelled || rc == 42)
    {
        outResp.cancelled = true;
        outResp.transportError = "Cancelled";
        return false;
    }
    const char *errStr = curl->easyStrError(rc);
    outResp.transportError =
        std::string("Gemini HTTPS request failed: ") + (errStr != nullptr ? errStr : "curl error");
    return false;
}
#endif

struct PreparedGeminiCanvas
{
    uint32_t tileCols = 1u;
    uint32_t tileRows = 1u;
    uint32_t canvasW = 0u;
    uint32_t canvasH = 0u;
    std::vector<uint8_t> rgba;
};

EditorAiTextureStyle ResolveEffectiveGeminiTextureStyle(const EditorAiInferenceRequest &req)
{
    if (req.preservePixelArt || req.textureStyle == EditorAiTextureStyle::PixelArt)
    {
        return EditorAiTextureStyle::PixelArt;
    }
    return req.textureStyle;
}

PreparedGeminiCanvas PrepareGeminiInputCanvas(const EditorAiInferenceRequest &req)
{
    PreparedGeminiCanvas out;
    if (req.seamless && req.width == req.height * 2u)
    {
        out.tileRows = 2u;
    }
    else if (req.seamless && req.height == req.width * 2u)
    {
        out.tileCols = 2u;
    }

    const uint32_t baseW = req.width * out.tileCols;
    const uint32_t baseH = req.height * out.tileRows;
    std::vector<uint8_t> tiled(size_t(baseW) * size_t(baseH) * 4u);
    for (uint32_t y = 0; y < baseH; y++)
    {
        const uint32_t sy = y % req.height;
        for (uint32_t x = 0; x < baseW; x++)
        {
            const uint32_t sx = x % req.width;
            std::memcpy(&tiled[(size_t(y) * baseW + x) * 4u],
                        &req.diffuseRgba[(size_t(sy) * req.width + sx) * 4u], 4u);
        }
    }

    const uint32_t maxDim = std::max(baseW, baseH);
    if (maxDim < kGeminiMinCanvasDim)
    {
        const uint32_t scale = (kGeminiMinCanvasDim + maxDim - 1u) / maxDim;
        out.canvasW = baseW * scale;
        out.canvasH = baseH * scale;
        if (ResolveEffectiveGeminiTextureStyle(req) == EditorAiTextureStyle::PixelArt)
        {
            out.rgba.resize(size_t(out.canvasW) * size_t(out.canvasH) * 4u);
            for (uint32_t y = 0; y < out.canvasH; y++)
            {
                const uint32_t sy = y / scale;
                for (uint32_t x = 0; x < out.canvasW; x++)
                {
                    const uint32_t sx = x / scale;
                    std::memcpy(&out.rgba[(size_t(y) * out.canvasW + x) * 4u],
                                &tiled[(size_t(sy) * baseW + sx) * 4u], 4u);
                }
            }
        }
        else
        {
            ResizeEditorRgbaBilinear(tiled, baseW, baseH, out.canvasW, out.canvasH, out.rgba);
        }
    }
    else if (maxDim > kGeminiMaxCanvasDim)
    {
        const double factor = double(kGeminiMaxCanvasDim) / double(maxDim);
        out.canvasW = std::max(1u, uint32_t(std::lround(double(baseW) * factor)));
        out.canvasH = std::max(1u, uint32_t(std::lround(double(baseH) * factor)));
        ResizeEditorRgbaBilinear(tiled, baseW, baseH, out.canvasW, out.canvasH, out.rgba);
    }
    else
    {
        out.canvasW = baseW;
        out.canvasH = baseH;
        out.rgba = std::move(tiled);
    }
    return out;
}

void CropTiledImageIfNeeded(std::vector<uint8_t> &rgba, uint32_t &w, uint32_t &h,
                            uint32_t tileCols, uint32_t tileRows)
{
    if (tileCols <= 1u && tileRows <= 1u)
    {
        return;
    }
    const uint32_t cropW = std::max(1u, w / tileCols);
    const uint32_t cropH = std::max(1u, h / tileRows);
    std::vector<uint8_t> cropped(size_t(cropW) * size_t(cropH) * 4u);
    for (uint32_t y = 0; y < cropH; y++)
    {
        std::memcpy(&cropped[size_t(y) * cropW * 4u], &rgba[size_t(y) * w * 4u], size_t(cropW) * 4u);
    }
    rgba = std::move(cropped);
    w = cropW;
    h = cropH;
}

std::string FormatGeminiError(const EditorAiGeminiHttpResponse &httpResp,
                              const ParsedGeminiImageResponse &parsed)
{
    if (!parsed.errorMessage.empty())
    {
        return "Gemini API error (" + std::to_string(httpResp.statusCode) + "): " +
               parsed.errorMessage;
    }
    if (httpResp.statusCode != 200)
    {
        return "Gemini API returned HTTP " + std::to_string(httpResp.statusCode);
    }
    if (!parsed.textMessage.empty())
    {
        return "Gemini returned text without an image: " + parsed.textMessage;
    }
    return "Gemini response did not contain a valid image payload.";
}

void FinalizeGeminiInferenceOutput(const EditorAiInferenceRequest &req,
                                   const std::vector<uint8_t> &cropRgba, uint32_t cropW,
                                   uint32_t cropH, EditorAiInferenceResult &res)
{
    uint32_t outW = req.width;
    uint32_t outH = req.height;
    if (req.mapKind == EditorAiMapKind::Upscale)
    {
        const uint32_t scale = (req.upscaleScale == 2) ? 2u : 4u;
        const uint32_t reqW = req.width * scale;
        const uint32_t reqH = req.height * scale;
        const uint32_t maxDim = std::max(reqW, reqH);
        if (maxDim > kMaxOutputUpscaleDim)
        {
            const double f = double(kMaxOutputUpscaleDim) / double(maxDim);
            outW = std::max(1u, uint32_t(std::lround(double(reqW) * f)));
            outH = std::max(1u, uint32_t(std::lround(double(reqH) * f)));
        }
        else
        {
            outW = reqW;
            outH = reqH;
        }
    }

    res.outputWidth = outW;
    res.outputHeight = outH;

    if (req.mapKind == EditorAiMapKind::Height || req.mapKind == EditorAiMapKind::Normals)
    {
        ExtractEditorHeightFromRgba(cropRgba, cropW, cropH, outW, outH, res.rawHeight);
        if (req.seamless)
        {
            HealEditorHeightPeriodicSeams(res.rawHeight, outW, outH);
        }
        NormalizeEditorHeightPercentile01(res.rawHeight);
        return;
    }

    if (req.mapKind == EditorAiMapKind::Gloss)
    {
        std::vector<float> glossField;
        ExtractEditorHeightFromRgba(cropRgba, cropW, cropH, outW, outH, glossField);
        if (req.seamless)
        {
            HealEditorHeightPeriodicSeams(glossField, outW, outH);
        }
        res.rawColorRgba.resize(size_t(outW) * size_t(outH) * 4u);
        for (size_t i = 0; i < glossField.size(); i++)
        {
            const uint8_t v = uint8_t(
                std::clamp(std::lround(std::clamp(glossField[i], 0.0f, 1.0f) * 255.0f), 0l, 255l));
            res.rawColorRgba[i * 4u + 0u] = v;
            res.rawColorRgba[i * 4u + 1u] = v;
            res.rawColorRgba[i * 4u + 2u] = v;
            res.rawColorRgba[i * 4u + 3u] = 255u;
        }
        return;
    }

    ResizeEditorRgbaBilinear(cropRgba, cropW, cropH, outW, outH, res.rawColorRgba);
    for (size_t i = 3u; i < res.rawColorRgba.size(); i += 4u)
    {
        res.rawColorRgba[i] = 255u;
    }
}

} // namespace

const std::vector<EditorAiPromptPreset> &GetEditorAiPromptPresets()
{
    static const std::vector<EditorAiPromptPreset> kPresets = {
        { "auto", "Auto (None)", "", false, EditorAiTextureStyle::Realism },
        { "metal_rust", "Metal + Rust",
          "Flat industrial metal panels: keep plates completely flat without doming; brown rust "
          "and seams are recessed and matte (black in gloss); clean scratched metal edges and "
          "bolts are slightly raised and polished (white in gloss).",
          false, EditorAiTextureStyle::Realism },
        { "pixel_art", "Pixel-Art Faithful",
          "Preserve the original retro pixel-art style, palette, and crisp texel boundaries "
          "without blurring or repainting into photorealism; keep 1:1 pixel alignment on Height "
          "and Gloss maps.",
          true, EditorAiTextureStyle::PixelArt },
        { "stone_brick", "Stone / Brick",
          "Stone/brick masonry: flat rough stone faces with deeply recessed mortar seams; keep "
          "stone completely matte (near black in gloss) except metallic trim or damp highlights.",
          false, EditorAiTextureStyle::Realism },
        { "tech_panel", "Tech Panel",
          "Industrial tech panel: flat beveled metal plates, recessed vents and seams, glossy "
          "metallic frames and screens, matte dark housings.",
          false, EditorAiTextureStyle::Realism },
    };
    return kPresets;
}

const std::vector<std::string> &GetEditorAiGeminiModelPresets()
{
    static const std::vector<std::string> kModels = {
        "gemini-nano-banana-3",
        "gemini-nano-banana-2.1",
        "gemini-nano-banana-2",
        "gemini-3-pro-image",
        "gemini-3.1-flash-image-preview",
    };
    return kModels;
}

std::string SanitizeGeminiModelId(std::string_view modelId)
{
    std::string out;
    out.reserve(modelId.size());
    for (unsigned char c : modelId)
    {
        if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.')
        {
            out.push_back(char(c));
        }
    }
    return out.empty() ? std::string("gemini-nano-banana-3") : out;
}

std::string SelectGeminiAspectRatio(uint32_t width, uint32_t height)
{
    if (width == 0u || height == 0u)
    {
        return "1:1";
    }
    struct RatioEntry
    {
        const char *label;
        double ratio;
    };
    static constexpr std::array<RatioEntry, 14> kRatios = { {
        { "1:1", 1.0 },
        { "2:3", 2.0 / 3.0 },
        { "3:2", 3.0 / 2.0 },
        { "3:4", 3.0 / 4.0 },
        { "4:3", 4.0 / 3.0 },
        { "4:5", 4.0 / 5.0 },
        { "5:4", 5.0 / 4.0 },
        { "9:16", 9.0 / 16.0 },
        { "16:9", 16.0 / 9.0 },
        { "21:9", 21.0 / 9.0 },
        { "1:4", 1.0 / 4.0 },
        { "4:1", 4.0 },
        { "1:8", 1.0 / 8.0 },
        { "8:1", 8.0 },
    } };
    const double target = double(width) / double(height);
    const char *best = "1:1";
    double bestDist = 1e9;
    for (const RatioEntry &entry : kRatios)
    {
        const double dist = std::abs(std::log(target / entry.ratio));
        if (dist < bestDist)
        {
            bestDist = dist;
            best = entry.label;
        }
    }
    return best;
}

bool EncodeEditorRgbPng(uint32_t width, uint32_t height, const std::vector<uint8_t> &rgba,
                        std::vector<uint8_t> &outPng)
{
    outPng.clear();
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0u || height == 0u || rgba.size() != pixels * 4u)
    {
        return false;
    }

    const size_t stride = 1u + size_t(width) * 3u;
    std::vector<uint8_t> raw(size_t(height) * stride, 0u);
    for (uint32_t y = 0; y < height; y++)
    {
        uint8_t *dst = raw.data() + size_t(y) * stride;
        dst[0] = 0u;
        const uint8_t *src = rgba.data() + size_t(y) * width * 4u;
        for (uint32_t x = 0; x < width; x++)
        {
            dst[1u + size_t(x) * 3u + 0u] = src[size_t(x) * 4u + 0u];
            dst[1u + size_t(x) * 3u + 1u] = src[size_t(x) * 4u + 1u];
            dst[1u + size_t(x) * 3u + 2u] = src[size_t(x) * 4u + 2u];
        }
    }

    std::vector<uint8_t> zlib;
    BuildStoredZlibStream(raw, zlib);

    static constexpr uint8_t kSig[8] = { 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
    outPng.assign(kSig, kSig + 8u);

    std::array<uint8_t, 13> ihdr{};
    ihdr[0] = uint8_t((width >> 24u) & 0xFFu);
    ihdr[1] = uint8_t((width >> 16u) & 0xFFu);
    ihdr[2] = uint8_t((width >> 8u) & 0xFFu);
    ihdr[3] = uint8_t(width & 0xFFu);
    ihdr[4] = uint8_t((height >> 24u) & 0xFFu);
    ihdr[5] = uint8_t((height >> 16u) & 0xFFu);
    ihdr[6] = uint8_t((height >> 8u) & 0xFFu);
    ihdr[7] = uint8_t(height & 0xFFu);
    ihdr[8] = 8u;
    ihdr[9] = 2u;
    AppendPngChunk(outPng, "IHDR", ihdr.data(), ihdr.size());
    AppendPngChunk(outPng, "IDAT", zlib.data(), zlib.size());
    AppendPngChunk(outPng, "IEND", nullptr, 0u);
    return true;
}

std::string EncodeBase64(const uint8_t *data, size_t size)
{
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    if (data == nullptr || size == 0u)
    {
        return out;
    }
    out.reserve(((size + 2u) / 3u) * 4u);
    for (size_t i = 0; i < size; i += 3u)
    {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1u < size) ? data[i + 1u] : 0u;
        const uint32_t b2 = (i + 2u < size) ? data[i + 2u] : 0u;
        const uint32_t triple = (b0 << 16u) | (b1 << 8u) | b2;
        out.push_back(kAlphabet[(triple >> 18u) & 0x3Fu]);
        out.push_back(kAlphabet[(triple >> 12u) & 0x3Fu]);
        out.push_back((i + 1u < size) ? kAlphabet[(triple >> 6u) & 0x3Fu] : '=');
        out.push_back((i + 2u < size) ? kAlphabet[triple & 0x3Fu] : '=');
    }
    return out;
}

bool DecodeBase64(std::string_view text, std::vector<uint8_t> &outBytes)
{
    outBytes.clear();
    uint32_t val = 0u;
    int bits = -8;
    for (char ch : text)
    {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0)
        {
            continue;
        }
        if (ch == '=')
        {
            break;
        }
        const int d = Base64Value(ch);
        if (d < 0)
        {
            outBytes.clear();
            return false;
        }
        val = (val << 6u) + uint32_t(d);
        bits += 6;
        if (bits >= 0)
        {
            outBytes.push_back(uint8_t((val >> unsigned(bits)) & 0xFFu));
            bits -= 8;
        }
    }
    return true;
}

namespace
{
const char *UpscaleInstructionForStyle(EditorAiTextureStyle style)
{
    switch (style)
    {
    case EditorAiTextureStyle::PixelArt:
        return "Upscale and refine the input retro game texture while preserving its original "
               "pixel-art style, palette character, and crisp block contours without blurring or "
               "repainting into photorealism, under neutral even diffuse lighting.";
    case EditorAiTextureStyle::RetroGame:
        return "Upscale the classic retro game texture cleanly while staying faithful to its "
               "vintage 90s/early-2000s painted aesthetic, gritty grain, and palette character: "
               "remove compression artifacts and jagged low-res stairs without turning surfaces "
               "into glossy modern plastic CGI, under neutral even diffuse lighting.";
    case EditorAiTextureStyle::CartoonComic:
        return "Upscale and refine the stylized cartoon/comic game surface texture with clean "
               "bold shapes, cohesive cel/comic shading readability, and stylized inked contours "
               "while preserving layout 1:1 without noisy photorealistic micro-grain, under "
               "neutral even diffuse lighting.";
    case EditorAiTextureStyle::Realism:
    default:
        return "Remaster and upscale the input low-resolution game surface texture into a rich, "
               "crisp, high-resolution realistic PBR albedo texture. Replace blocky low-resolution "
               "pixels and stair-stepping with natural fine-grained material microstructure "
               "(metal grain, stone pores, weathered wear, smooth bevels) while preserving the "
               "exact macro layout, colors, and proportions under neutral even diffuse lighting. "
               "Do NOT keep a pixelated or pixel-art look.";
    }
}

void AppendTextureStyleAlignmentPrompt(EditorAiMapKind kind, EditorAiTextureStyle style,
                                       std::string &outTask)
{
    if (style == EditorAiTextureStyle::PixelArt)
    {
        outTask += " Maintain strict 1:1 orthographic pixel alignment with the input image: do not "
                   "pan, zoom, rotate, crop, pad, add borders, add text, or shift any structural "
                   "edge.";
        if (kind != EditorAiMapKind::Upscale)
        {
            outTask += " Respect the original pixel-art shapes and palette boundaries 1:1 without "
                       "smoothing out texel features into photorealism.";
        }
        return;
    }

    outTask += " Maintain strict 1:1 orthographic layout alignment with the input image: do not "
               "pan, zoom, rotate, crop, pad, add borders, add text, or shift any macro structural "
               "feature.";
    if (kind == EditorAiMapKind::Upscale)
    {
        return;
    }
    if (style == EditorAiTextureStyle::RetroGame)
    {
        outTask += " Preserve the classic retro game surface character while keeping continuous "
                   "bevels and height/gloss boundaries faithful to the artwork.";
    }
    else if (style == EditorAiTextureStyle::CartoonComic)
    {
        outTask += " Keep clean stylized cartoon/comic planes, crisp beveled trim, and simplified "
                   "surface forms matching the artwork without noisy high-frequency grit.";
    }
    else
    {
        outTask += " Generate smooth, high-resolution continuous surface detail matching the macro "
                   "structure without blocky pixel-art stair-stepping.";
    }
}
} // namespace

std::string BuildGeminiPbrPrompt(const EditorAiInferenceRequest &req)
{
    const EditorAiTextureStyle style = ResolveEffectiveGeminiTextureStyle(req);
    std::string task;
    switch (req.mapKind)
    {
    case EditorAiMapKind::Height:
    case EditorAiMapKind::Normals:
        task = "Convert the input diffuse surface texture into a monochrome PBR displacement "
               "height map (grayscale: white = raised plates, bevels, rivets, trim; black = "
               "recessed seams, mortar joints, deep cracks and corrosion pits). Keep flat stone "
               "faces and metal plates crisp and planar without artificial doming, pillowing, or "
               "bubbling.";
        break;
    case EditorAiMapKind::Gloss:
        task = "Generate a monochrome PBR gloss/smoothness map from the input surface texture "
               "(black = completely matte rough diffuse material such as stone, concrete, wood, "
               "dirt, or rust; bright white = smooth bare metal, glass, moisture, or polished "
               "edges).";
        break;
    case EditorAiMapKind::Delight:
        task = "Produce a clean de-lit diffuse albedo map from the input surface texture: strip "
               "baked directional shadows, specular highlights, ambient occlusion gradients, and "
               "glare to yield uniform neutral lighting while keeping all surface pattern details.";
        break;
    case EditorAiMapKind::Upscale:
        task = UpscaleInstructionForStyle(style);
        break;
    case EditorAiMapKind::Emissive:
        task = "Generate a monochrome emissive mask for glowing lights only.";
        break;
    }

    AppendTextureStyleAlignmentPrompt(req.mapKind, style, task);
    if (req.seamless)
    {
        task += " Keep seamless periodic tileability across top/bottom and left/right borders.";
    }
    const std::string extra = TrimString(req.userPrompt);
    if (!extra.empty())
    {
        task += " User material instructions: ";
        task += extra;
    }
    return task;
}

std::string BuildGeminiGenerateContentJson(const std::string &prompt, const std::string &pngBase64,
                                           const std::string &aspectRatio,
                                           const std::string &imageSize)
{
    std::string json;
    json.reserve(prompt.size() + pngBase64.size() + 320u);
    json += "{\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":";
    AppendEscapedEditorJsonString(json, prompt);
    json += "},{\"inlineData\":{\"mimeType\":\"image/png\",\"data\":";
    AppendEscapedEditorJsonString(json, pngBase64);
    json += "}}]}],\"generationConfig\":{\"responseModalities\":[\"IMAGE\",\"TEXT\"],"
            "\"imageConfig\":{\"aspectRatio\":";
    AppendEscapedEditorJsonString(json, aspectRatio);
    if (!imageSize.empty())
    {
        json += ",\"imageSize\":";
        AppendEscapedEditorJsonString(json, imageSize);
    }
    json += "}}}";
    return json;
}

bool ParseGeminiGenerateContentResponse(const std::string &responseJson,
                                        ParsedGeminiImageResponse &out)
{
    out = ParsedGeminiImageResponse{};
    JsonReader r{ responseJson, 0u };
    const bool ok = WalkJsonObject(r, 0, [&](const std::string &key) {
        if (key == "error" && r.Peek('{'))
        {
            return WalkJsonObject(r, 1, [&](const std::string &ekey) {
                if (ekey == "message" && r.Peek('"'))
                    return ParseJsonString(r, out.errorMessage);
                return SkipJsonValue(r, 2);
            });
        }
        if (key == "candidates" && r.Peek('['))
        {
            return WalkJsonArray(r, 1, [&]() { return ParseCandidateObject(r, 2, out); });
        }
        return SkipJsonValue(r, 1);
    });
    return ok && (out.hasImage || !out.errorMessage.empty() || !out.textMessage.empty());
}

bool PostGeminiGenerateContentHttps(const std::string &url, const std::string &apiKey,
                                    const std::string &requestBody,
                                    const std::atomic<bool> *cancelRequested,
                                    EditorAiGeminiHttpResponse &outResp)
{
#if defined(_WIN32)
    return PostHttpsWinHttp(url, apiKey, requestBody, cancelRequested, outResp);
#else
    return PostHttpsLibCurl(url, apiKey, requestBody, cancelRequested, outResp);
#endif
}

EditorAiInferenceResult RunEditorAiGeminiInferenceWithTransport(
    const EditorAiInferenceRequest &req, const EditorAiGeminiTransportFn &transport,
    const std::atomic<bool> *cancelRequested)
{
    EditorAiInferenceResult res;
    if (req.mapKind == EditorAiMapKind::Delight)
    {
        res.errorMessage = "De-lighting uses local StableDelight (GGUF) and is disabled for Gemini API.";
        return res;
    }
    const size_t expectedBytes = size_t(req.width) * size_t(req.height) * 4u;
    if (req.width == 0u || req.height == 0u || req.diffuseRgba.size() != expectedBytes)
    {
        res.errorMessage = "Invalid diffuse texture buffer.";
        return res;
    }

    const std::string apiKey = TrimString(req.geminiApiKey);
    if (apiKey.empty())
    {
        res.errorMessage =
            "Missing Gemini API key. Configure it in System -> AI Providers -> Google Gemini (or set GEMINI_API_KEY).";
        return res;
    }
    if (!transport)
    {
        res.errorMessage = "Gemini HTTPS transport unavailable.";
        return res;
    }

    ReportProgress(req.progressCb, 10, "Preparing image for Gemini API...");
    const PreparedGeminiCanvas canvas = PrepareGeminiInputCanvas(req);
    std::vector<uint8_t> pngBytes;
    if (!EncodeEditorRgbPng(canvas.canvasW, canvas.canvasH, canvas.rgba, pngBytes))
    {
        res.errorMessage = "Failed encoding input PNG for Gemini API.";
        return res;
    }

    const std::string model = SanitizeGeminiModelId(req.geminiModel);
    const std::string prompt = BuildGeminiPbrPrompt(req);
    const std::string aspect = SelectGeminiAspectRatio(canvas.canvasW, canvas.canvasH);
    const std::string sizeOpt = TrimString(req.geminiImageSize);
    const std::string payload = BuildGeminiGenerateContentJson(
        prompt, EncodeBase64(pngBytes.data(), pngBytes.size()), aspect, sizeOpt);
    const std::string url = std::string(kGeminiApiBase) + model + ":generateContent";

    ReportProgress(req.progressCb, 30, "Waiting for Gemini API response...");
    EditorAiGeminiHttpResponse httpResp;
    if (!transport(url, apiKey, payload, cancelRequested, httpResp))
    {
        res.cancelled = httpResp.cancelled;
        res.errorMessage =
            httpResp.transportError.empty() ? "Gemini request failed." : httpResp.transportError;
        return res;
    }
    if (IsCancelled(cancelRequested))
    {
        res.cancelled = true;
        return res;
    }

    ReportProgress(req.progressCb, 80, "Decoding Gemini image output...");
    ParsedGeminiImageResponse parsed;
    ParseGeminiGenerateContentResponse(httpResp.body, parsed);
    if (httpResp.statusCode != 200 || !parsed.hasImage)
    {
        res.errorMessage = FormatGeminiError(httpResp, parsed);
        return res;
    }

    uint32_t decW = 0u;
    uint32_t decH = 0u;
    std::vector<uint8_t> decRgba;
    if (!DecodeEditorImageRgba(parsed.imageBytes, decW, decH, decRgba) || decW == 0u || decH == 0u)
    {
        res.errorMessage = "Failed decoding image returned by Gemini API.";
        return res;
    }

    CropTiledImageIfNeeded(decRgba, decW, decH, canvas.tileCols, canvas.tileRows);
    FinalizeGeminiInferenceOutput(req, decRgba, decW, decH, res);
    res.providerLabel = "Gemini API (" + model + ")";
    res.ok = true;
    ReportProgress(req.progressCb, 100, "Done");
    return res;
}

EditorAiInferenceResult RunEditorAiGeminiInference(
    const EditorAiInferenceRequest &req, const std::atomic<bool> *cancelRequested)
{
    return RunEditorAiGeminiInferenceWithTransport(req, PostGeminiGenerateContentHttps,
                                                   cancelRequested);
}

void CancelActiveEditorAiGeminiRequest()
{
#if defined(_WIN32)
    HINTERNET toClose = nullptr;
    {
        std::lock_guard<std::mutex> lock(ActiveWinHttpMutex());
        toClose = ActiveWinHttpRequestHandle();
        ActiveWinHttpRequestHandle() = nullptr;
    }
    if (toClose != nullptr)
    {
        WinHttpCloseHandle(toClose);
    }
#endif
}
