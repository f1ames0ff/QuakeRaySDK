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

bool DecodeJsonUnicodeEscape(JsonReader &r, std::string &out)
{
    uint32_t cp = 0u;
    if (!ParseHex4(r.src, r.pos, cp))
    {
        return false;
    }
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
    return true;
}

bool DecodeJsonEscapeChar(JsonReader &r, std::string &out)
{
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
        return true;
    case 'b':
        out.push_back('\b');
        return true;
    case 'f':
        out.push_back('\f');
        return true;
    case 'n':
        out.push_back('\n');
        return true;
    case 'r':
        out.push_back('\r');
        return true;
    case 't':
        out.push_back('\t');
        return true;
    case 'u':
        return DecodeJsonUnicodeEscape(r, out);
    default:
        return false;
    }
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
        if (!DecodeJsonEscapeChar(r, out))
        {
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

bool CrackHttpsWinHttpUrl(const std::string &url, std::wstring &outHost, std::wstring &outPath,
                          INTERNET_PORT &outPort, std::string &outErr)
{
    const std::wstring wUrl = ToWideAscii(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = DWORD(-1);
    uc.dwUrlPathLength = DWORD(-1);
    uc.dwExtraInfoLength = DWORD(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), DWORD(wUrl.size()), 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS)
    {
        outErr = "Invalid Gemini HTTPS URL.";
        return false;
    }
    outHost.assign(uc.lpszHostName, uc.dwHostNameLength);
    outPath = uc.dwUrlPathLength > 0 ? std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength) : L"/";
    if (uc.dwExtraInfoLength > 0)
    {
        outPath.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    outPort = uc.nPort;
    return true;
}

bool ReadWinHttpResponseBody(HINTERNET rawReq, const std::atomic<bool> *cancelRequested,
                             EditorAiGeminiHttpResponse &outResp)
{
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

bool PostHttpsWinHttp(const std::string &url, const std::string &apiKey,
                      const std::string &requestBody, const std::atomic<bool> *cancelRequested,
                      EditorAiGeminiHttpResponse &outResp)
{
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    if (!CrackHttpsWinHttpUrl(url, host, path, port, outResp.transportError))
    {
        return false;
    }

    ScopedWinHttp hSession{ WinHttpOpen(L"QuakeRayEditor/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0) };
    if (!hSession.h)
    {
        outResp.transportError = "WinHttpOpen failed.";
        return false;
    }
    WinHttpSetTimeouts(hSession.h, 20000, 20000, 30000, 120000);

    ScopedWinHttp hConnect{ WinHttpConnect(hSession.h, host.c_str(), port, 0) };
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
    if (IsCancelled(cancelRequested))
    {
        CloseOrUnregisterWinHttpRequest(rawReq);
        outResp.cancelled = true;
        outResp.transportError = "Cancelled";
        return false;
    }
    const std::wstring headers =
        L"Content-Type: application/json\r\nx-goog-api-key: " + ToWideAscii(apiKey) + L"\r\n";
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
    return ReadWinHttpResponseBody(rawReq, cancelRequested, outResp);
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

struct GeminiAspectRatioEntry
{
    const char *label;
    double ratio;
};

constexpr std::array<GeminiAspectRatioEntry, 14> kGeminiAspectRatios = { {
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

bool HasValidGeminiRefDiffuse(const EditorAiInferenceRequest &req)
{
    return req.refDiffuseWidth > 0u && req.refDiffuseHeight > 0u &&
           req.refDiffuseRgba.size() ==
               size_t(req.refDiffuseWidth) * size_t(req.refDiffuseHeight) * 4u;
}

bool IsFromScratchGenerationRequest(const EditorAiInferenceRequest &req)
{
    return req.mapKind == EditorAiMapKind::Upscale && !req.useReference;
}

struct PreparedGeminiCanvas
{
    bool hasCanvasImage = true;
    uint32_t tileCols = 1u;
    uint32_t tileRows = 1u;
    uint32_t canvasW = 0u;
    uint32_t canvasH = 0u;
    EditorAiGridSeamLayout gridLayout;
    std::vector<uint8_t> rgba;
};

void ClampBorderPairToCanvas(uint32_t newTotal, uint32_t origTotal, uint32_t &sA, uint32_t &sB)
{
    sA = (sA > 0u) ? std::max(1u, uint32_t(std::lround(double(sA) * double(newTotal) /
                                                        double(std::max(1u, origTotal)))))
                   : 0u;
    sB = (sB > 0u) ? std::max(1u, uint32_t(std::lround(double(sB) * double(newTotal) /
                                                        double(std::max(1u, origTotal)))))
                   : 0u;
    if (sA + sB + 2u > newTotal)
    {
        const uint32_t maxSum = (newTotal > 2u) ? (newTotal - 2u) : 0u;
        const uint32_t curSum = sA + sB;
        if (curSum > maxSum && curSum > 0u)
        {
            sA = (sA > 0u) ? std::max(1u, (sA * maxSum) / curSum) : 0u;
            sB = (sB > 0u) ? std::max(1u, maxSum - sA) : 0u;
        }
    }
}

void RecomputeGridRectsFromBorders(uint32_t w, uint32_t h, uint32_t sL, uint32_t sR, uint32_t sT,
                                   uint32_t sB, EditorAiGridSeamLayout &l)
{
    l.canvasW = w;
    l.canvasH = h;
    l.stripL = sL;
    l.stripR = sR;
    l.stripT = sT;
    l.stripB = sB;
    const uint32_t tW = w - sL - sR;
    const uint32_t tH = h - sT - sB;
    l.targetRect = { sL, sT, tW, tH };
    l.cardinalStrips[0].rect = { 0u, sT, sL, tH };
    l.cardinalStrips[1].rect = { sL + tW, sT, sR, tH };
    l.cardinalStrips[2].rect = { sL, 0u, tW, sT };
    l.cardinalStrips[3].rect = { sL, sT + tH, tW, sB };
}

uint32_t ScaledRefAxisForTarget(const EditorAiRefTextureBuffers &nb, uint32_t workW, uint32_t workH,
                                bool horiz)
{
    if (!nb.HasDiffuse())
    {
        return 0u;
    }
    if (horiz)
    {
        return std::max(16u, uint32_t(std::lround(double(nb.diffuseWidth) * double(workH) /
                                                   double(nb.diffuseHeight))));
    }
    return std::max(16u, uint32_t(std::lround(double(nb.diffuseHeight) * double(workW) /
                                               double(nb.diffuseWidth))));
}

EditorAiTextureStyle ResolveEffectiveGeminiTextureStyle(const EditorAiInferenceRequest &req)
{
    if (req.preservePixelArt || req.textureStyle == EditorAiTextureStyle::PixelArt)
    {
        return EditorAiTextureStyle::PixelArt;
    }
    return req.textureStyle;
}

void ComputeGeminiCanvasWorkDimensions(uint32_t srcW, uint32_t srcH, uint32_t &outW, uint32_t &outH)
{
    const uint32_t effW = (srcW > 0u && srcH > 0u) ? srcW : kGeminiMinCanvasDim;
    const uint32_t effH = (srcW > 0u && srcH > 0u) ? srcH : kGeminiMinCanvasDim;
    const uint32_t maxDim = std::max(effW, effH);
    if (maxDim < kGeminiMinCanvasDim)
    {
        const uint32_t scale = (kGeminiMinCanvasDim + maxDim - 1u) / maxDim;
        outW = effW * scale;
        outH = effH * scale;
        return;
    }
    if (maxDim > kGeminiMaxCanvasDim)
    {
        const double factor = double(kGeminiMaxCanvasDim) / double(maxDim);
        outW = std::max(1u, uint32_t(std::lround(double(effW) * factor)));
        outH = std::max(1u, uint32_t(std::lround(double(effH) * factor)));
        return;
    }
    outW = effW;
    outH = effH;
}

void ScaleRgbaForGeminiCanvas(const std::vector<uint8_t> &srcRgba, uint32_t srcW, uint32_t srcH,
                              bool pixelArt, std::vector<uint8_t> &outRgba, uint32_t &outW,
                              uint32_t &outH)
{
    ComputeGeminiCanvasWorkDimensions(srcW, srcH, outW, outH);
    if (outW == srcW && outH == srcH)
    {
        outRgba = srcRgba;
        return;
    }
    const uint32_t maxDim = std::max(srcW, srcH);
    if (maxDim < kGeminiMinCanvasDim && pixelArt)
    {
        const uint32_t scale = (kGeminiMinCanvasDim + maxDim - 1u) / maxDim;
        outRgba.resize(size_t(outW) * size_t(outH) * 4u);
        for (uint32_t y = 0; y < outH; y++)
        {
            const uint32_t sy = y / scale;
            for (uint32_t x = 0; x < outW; x++)
            {
                const uint32_t sx = x / scale;
                std::memcpy(&outRgba[(size_t(y) * outW + x) * 4u],
                            &srcRgba[(size_t(sy) * srcW + sx) * 4u], 4u);
            }
        }
        return;
    }
    ResizeEditorRgbaBilinear(srcRgba, srcW, srcH, outW, outH, outRgba);
}

void CapStitchedGeminiCanvasIfNeeded(PreparedGeminiCanvas &canvas)
{
    constexpr uint32_t kMaxStitchedCanvasDim = 1280u;
    const uint32_t maxDim = std::max(canvas.canvasW, canvas.canvasH);
    if (maxDim <= kMaxStitchedCanvasDim)
    {
        return;
    }
    const double factor = double(kGeminiMaxCanvasDim) / double(maxDim);
    const uint32_t newW = std::max(4u, uint32_t(std::lround(double(canvas.canvasW) * factor)));
    const uint32_t newH = std::max(4u, uint32_t(std::lround(double(canvas.canvasH) * factor)));
    std::vector<uint8_t> resized;
    ResizeEditorRgbaBilinear(canvas.rgba, canvas.canvasW, canvas.canvasH, newW, newH, resized);
    canvas.rgba = std::move(resized);

    EditorAiGridSeamLayout &l = canvas.gridLayout;
    uint32_t sL = l.stripL;
    uint32_t sR = l.stripR;
    uint32_t sT = l.stripT;
    uint32_t sB = l.stripB;
    ClampBorderPairToCanvas(newW, l.canvasW, sL, sR);
    ClampBorderPairToCanvas(newH, l.canvasH, sT, sB);
    RecomputeGridRectsFromBorders(newW, newH, sL, sR, sT, sB, l);
    canvas.canvasW = newW;
    canvas.canvasH = newH;
}

bool BuildGridStitchedGeminiCanvas(const EditorAiInferenceRequest &req, bool pixelArt,
                                   bool fromScratch, PreparedGeminiCanvas &out)
{
    const auto &g = req.neighborGrid;
    const bool hasL = g[kEditorAiGridLeft].HasDiffuse();
    const bool hasR = g[kEditorAiGridRight].HasDiffuse();
    const bool hasT = g[kEditorAiGridTop].HasDiffuse();
    const bool hasB = g[kEditorAiGridBottom].HasDiffuse();
    if (!hasL && !hasR && !hasT && !hasB)
    {
        return false;
    }

    std::vector<uint8_t> targetWorkRgba;
    uint32_t workW = 0u;
    uint32_t workH = 0u;
    if (fromScratch)
    {
        ComputeGeminiCanvasWorkDimensions(req.width, req.height, workW, workH);
        targetWorkRgba.assign(size_t(workW) * size_t(workH) * 4u, 128u);
    }
    else
    {
        ScaleRgbaForGeminiCanvas(req.diffuseRgba, req.width, req.height, pixelArt, targetWorkRgba,
                                 workW, workH);
    }
    const EditorAiGridStripRequest stripReq{
        workW,
        workH,
        hasL,
        hasR,
        hasT,
        hasB,
        ScaledRefAxisForTarget(g[kEditorAiGridLeft], workW, workH, true),
        ScaledRefAxisForTarget(g[kEditorAiGridRight], workW, workH, true),
        ScaledRefAxisForTarget(g[kEditorAiGridTop], workW, workH, false),
        ScaledRefAxisForTarget(g[kEditorAiGridBottom], workW, workH, false),
    };
    uint32_t sL = 0u;
    uint32_t sR = 0u;
    uint32_t sT = 0u;
    uint32_t sB = 0u;
    SelectGeminiGridStripSizes(stripReq, sL, sR, sT, sB);
    const bool maskCenter =
        (req.mapKind == EditorAiMapKind::Upscale && req.bridgeCenterFromNeighbors) || fromScratch;
    const EditorAiGridStitchInput stitchIn{
        targetWorkRgba, workW, workH, g, sL, sR, sT, sB, pixelArt, maskCenter,
    };
    if (!BuildEditorGridStitchedSeamRgba(stitchIn, out.rgba, out.gridLayout))
    {
        return false;
    }
    out.canvasW = out.gridLayout.canvasW;
    out.canvasH = out.gridLayout.canvasH;
    out.hasCanvasImage = true;
    CapStitchedGeminiCanvasIfNeeded(out);
    return true;
}

PreparedGeminiCanvas PrepareGeminiInputCanvas(const EditorAiInferenceRequest &req)
{
    PreparedGeminiCanvas out;
    const bool pixelArt = (ResolveEffectiveGeminiTextureStyle(req) == EditorAiTextureStyle::PixelArt);
    const bool fromScratch = IsFromScratchGenerationRequest(req);
    if (BuildGridStitchedGeminiCanvas(req, pixelArt, fromScratch, out))
    {
        return out;
    }
    if (fromScratch)
    {
        out.hasCanvasImage = false;
        out.rgba.clear();
        ComputeEditorAiGeminiTargetDimensions(req.width, req.height, req.geminiImageSize,
                                              out.canvasW, out.canvasH);
        return out;
    }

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
    ScaleRgbaForGeminiCanvas(tiled, baseW, baseH, pixelArt, out.rgba, out.canvasW, out.canvasH);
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

void EncodeScalarFieldToGrayRgba8(const std::vector<float> &field, std::vector<uint8_t> &outRgba)
{
    outRgba.resize(field.size() * 4u);
    for (size_t i = 0; i < field.size(); i++)
    {
        const uint8_t v = uint8_t(
            std::clamp(std::lround(std::clamp(field[i], 0.0f, 1.0f) * 255.0f), 0l, 255l));
        outRgba[i * 4u + 0u] = v;
        outRgba[i * 4u + 1u] = v;
        outRgba[i * 4u + 2u] = v;
        outRgba[i * 4u + 3u] = 255u;
    }
}

struct SplitGeminiGridImages
{
    uint32_t targetW = 0u;
    uint32_t targetH = 0u;
    std::vector<uint8_t> targetRgba;
    std::array<uint32_t, 4> stripW{};
    std::array<uint32_t, 4> stripH{};
    std::array<std::vector<uint8_t>, 4> stripRgbas;
};

bool SplitDecodedGridStitchedGeminiImages(const std::vector<uint8_t> &decRgba, uint32_t decW,
                                          uint32_t decH, const EditorAiGridSeamLayout &layout,
                                          SplitGeminiGridImages &out)
{
    if (!layout.HasAnyStrip() || decW < 4u || decH < 4u || layout.canvasW == 0u ||
        layout.canvasH == 0u)
    {
        return false;
    }
    EditorAiGridSeamLayout decLayout = layout;
    uint32_t sL = layout.stripL;
    uint32_t sR = layout.stripR;
    uint32_t sT = layout.stripT;
    uint32_t sB = layout.stripB;
    ClampBorderPairToCanvas(decW, layout.canvasW, sL, sR);
    ClampBorderPairToCanvas(decH, layout.canvasH, sT, sB);
    RecomputeGridRectsFromBorders(decW, decH, sL, sR, sT, sB, decLayout);

    out.targetW = decLayout.targetRect.w;
    out.targetH = decLayout.targetRect.h;
    if (!CropEditorRgbaSubRect(decRgba, decW, decH, decLayout.targetRect, out.targetRgba))
    {
        return false;
    }
    for (size_t k = 0; k < 4u; k++)
    {
        if (!decLayout.cardinalStrips[k].present)
        {
            continue;
        }
        const EditorAiSubRect &r = decLayout.cardinalStrips[k].rect;
        out.stripW[k] = r.w;
        out.stripH[k] = r.h;
        if (!CropEditorRgbaSubRect(decRgba, decW, decH, r, out.stripRgbas[k]))
        {
            return false;
        }
    }
    return true;
}

void FinalizeGeminiInferenceOutput(const EditorAiInferenceRequest &req,
                                   const std::vector<uint8_t> &cropRgba, uint32_t cropW,
                                   uint32_t cropH, EditorAiInferenceResult &res)
{
    uint32_t outW = req.width;
    uint32_t outH = req.height;
    if (IsFromScratchGenerationRequest(req))
    {
        ComputeEditorAiGeminiTargetDimensions(req.width, req.height, req.geminiImageSize, outW,
                                              outH);
    }
    else if (req.mapKind == EditorAiMapKind::Upscale)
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

    if (req.mapKind == EditorAiMapKind::Height)
    {
        ExtractEditorHeightFromRgba(cropRgba, cropW, cropH, outW, outH, res.rawHeight);
        if (req.seamless)
        {
            HealEditorHeightPeriodicSeams(res.rawHeight, outW, outH);
        }
        NormalizeEditorHeightPercentile01(res.rawHeight);
        return;
    }

    if (req.mapKind == EditorAiMapKind::Normals)
    {
        SanitizeEditorTangentNormalMapAxes(
            { cropRgba, cropW, cropH, outW, outH, req.seamless, true, true }, res.rawColorRgba);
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
        EncodeScalarFieldToGrayRgba8(glossField, res.rawColorRgba);
        return;
    }

    ResizeEditorRgbaBilinear(cropRgba, cropW, cropH, outW, outH, res.rawColorRgba);
    for (size_t i = 3u; i < res.rawColorRgba.size(); i += 4u)
    {
        res.rawColorRgba[i] = 255u;
    }
}

void MirrorFirstActiveGeminiStripToLegacy(EditorAiInferenceResult &res)
{
    for (const EditorAiStripOutput &s : res.refStrips)
    {
        if (!s.present)
        {
            continue;
        }
        res.referenceEdge = s.edge;
        res.refStripWidth = s.width;
        res.refStripHeight = s.height;
        res.refCropU0 = s.cropU0;
        res.refCropV0 = s.cropV0;
        res.refCropU1 = s.cropU1;
        res.refCropV1 = s.cropV1;
        res.refStripHeightField = s.heightField;
        res.refStripColorRgba = s.colorRgba;
        return;
    }
}

struct StitchedStripDims
{
    uint32_t srcW = 0u;
    uint32_t srcH = 0u;
    uint32_t dstW = 0u;
    uint32_t dstH = 0u;
};

void PopulateStitchedPbrStripOutput(EditorAiMapKind mapKind, const EditorAiGridStripMeta &meta,
                                  const std::vector<uint8_t> &stripRgba,
                                  const StitchedStripDims &dims, EditorAiStripOutput &dst)
{
    dst.present = true;
    dst.edge = meta.edge;
    dst.gridCell = meta.gridCell;
    dst.width = dims.dstW;
    dst.height = dims.dstH;
    dst.cropU0 = meta.srcU0;
    dst.cropV0 = meta.srcV0;
    dst.cropU1 = meta.srcU1;
    dst.cropV1 = meta.srcV1;
    if (mapKind == EditorAiMapKind::Height)
    {
        ExtractEditorHeightFromRgba(stripRgba, dims.srcW, dims.srcH, dims.dstW, dims.dstH,
                                    dst.heightField);
        return;
    }
    if (mapKind == EditorAiMapKind::Normals)
    {
        SanitizeEditorTangentNormalMapAxes(
            { stripRgba, dims.srcW, dims.srcH, dims.dstW, dims.dstH, false, false, false },
            dst.normalRgba);
        return;
    }
    std::vector<float> stripGloss;
    ExtractEditorHeightFromRgba(stripRgba, dims.srcW, dims.srcH, dims.dstW, dims.dstH, stripGloss);
    EncodeScalarFieldToGrayRgba8(stripGloss, dst.colorRgba);
}

void FinalizeStitchedGridGeminiPbrOutput(const EditorAiInferenceRequest &req,
                                         const EditorAiGridSeamLayout &layout,
                                         const SplitGeminiGridImages &split,
                                         EditorAiInferenceResult &res)
{
    const uint32_t outW = req.width;
    const uint32_t outH = req.height;
    bool wrapX = false;
    bool wrapY = false;
    ResolveEditorAiSeamlessAxesMask(req.seamless, layout.activeCardinalMask, wrapX, wrapY);

    res.outputWidth = outW;
    res.outputHeight = outH;
    res.activeCardinalMask = layout.activeCardinalMask;

    if (req.mapKind == EditorAiMapKind::Height)
    {
        ExtractEditorHeightFromRgba(split.targetRgba, split.targetW, split.targetH, outW, outH,
                                    res.rawHeight);
        if (req.seamless)
        {
            HealEditorHeightPeriodicSeamsAxes(res.rawHeight, outW, outH, wrapX, wrapY);
        }
    }
    else if (req.mapKind == EditorAiMapKind::Normals)
    {
        SanitizeEditorTangentNormalMapAxes(
            { split.targetRgba, split.targetW, split.targetH, outW, outH, req.seamless, wrapX,
              wrapY },
            res.rawColorRgba);
    }
    else
    {
        std::vector<float> targetGloss;
        ExtractEditorHeightFromRgba(split.targetRgba, split.targetW, split.targetH, outW, outH,
                                    targetGloss);
        if (req.seamless)
        {
            HealEditorHeightPeriodicSeamsAxes(targetGloss, outW, outH, wrapX, wrapY);
        }
        EncodeScalarFieldToGrayRgba8(targetGloss, res.rawColorRgba);
    }

    std::vector<std::vector<float> *> heightStripPtrs;
    for (size_t k = 0; k < 4u; k++)
    {
        const EditorAiGridStripMeta &m = layout.cardinalStrips[k];
        if (!m.present || split.stripRgbas[k].empty())
        {
            continue;
        }
        const bool horiz = (k < 2u);
        const uint32_t refOutW =
            horiz ? std::max(8u, uint32_t(std::lround(double(outW) * double(split.stripW[k]) /
                                                      double(split.targetW))))
                  : outW;
        const uint32_t refOutH =
            horiz ? outH
                  : std::max(8u, uint32_t(std::lround(double(outH) * double(split.stripH[k]) /
                                                      double(split.targetH))));

        EditorAiStripOutput &dst = res.refStrips[k];
        PopulateStitchedPbrStripOutput(
            req.mapKind, m, split.stripRgbas[k],
            { split.stripW[k], split.stripH[k], refOutW, refOutH }, dst);
        if (req.mapKind == EditorAiMapKind::Height)
        {
            heightStripPtrs.push_back(&dst.heightField);
        }
    }
    if (req.mapKind == EditorAiMapKind::Height)
    {
        NormalizeEditorHeightGroupPercentile01(res.rawHeight, heightStripPtrs);
    }
    MirrorFirstActiveGeminiStripToLegacy(res);
}

} // namespace

const std::vector<EditorAiPromptPreset> &GetEditorAiPromptPresets()
{
    static const std::vector<EditorAiPromptPreset> kPresets = {
        { "auto", "Auto (None)", "", false, EditorAiTextureStyle::Realism, "", "", "" },
        { "metal_rust", "Metal + Rust",
          "Industrial painted metal panels with bolted seams, scratched bare steel edges, and "
          "weathered brown rust patches.",
          false, EditorAiTextureStyle::Realism,
          "Keep metal plates completely flat without doming; brown rust patches and panel seams "
          "are recessed dark; bolts and raised trim are bright.",
          "Crisp beveled panel edges, subtle brushed metal grain and fine pitting on rust areas; "
          "keep main plate interiors flat neutral (128, 128, 255).",
          "Brown rust, grime, and recessed seams are completely matte (black); painted plates are "
          "satin-matte; bare scratched metal edges and bolts are polished and bright." },
        { "pixel_art", "Pixel-Art Faithful",
          "Preserve the original retro pixel-art style, palette, and crisp texel boundaries "
          "without blurring or repainting into photorealism.",
          true, EditorAiTextureStyle::PixelArt,
          "Keep 1:1 texel-aligned discrete height steps matching the pixel-art silhouettes without "
          "blurry gradients.",
          "Keep crisp texel-aligned bevels matching the pixel-art edges with flat neutral (128, "
          "128, 255) interiors and no noisy photorealistic grit.",
          "Keep 1:1 texel-aligned gloss mask matching material boundaries cleanly without smooth "
          "painterly gradients." },
        { "stone_brick", "Stone / Brick",
          "Weathered stone and brick masonry with rough chiselled block faces and deep mortar "
          "joints.",
          false, EditorAiTextureStyle::Realism,
          "Flat rough stone faces at high relief with deeply recessed dark mortar seams and "
          "chipped cracks.",
          "Chiseled beveled brick edges, fine stone surface grain and micro-cracks, neutral flat "
          "block centers.",
          "Keep dry stone and mortar completely matte (near black), with subtle brighter specular "
          "only on metallic trim or damp spots." },
        { "tech_panel", "Tech Panel",
          "Sci-fi industrial tech panel with beveled metal plates, recessed vents, fasteners, and "
          "dark display housings.",
          false, EditorAiTextureStyle::Realism,
          "Flat beveled metal plates with sharply recessed vents, seams, and recessed housing "
          "cavities; raised fasteners and frames.",
          "Sharp mechanical 45-degree plate bevels, crisp recessed vent louvers, and flat neutral "
          "(128, 128, 255) panel surfaces.",
          "Glossy metallic frames, polished trims, and smooth screens (bright); matte dark "
          "housings and recessed vents (dark)." },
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
    const double target = double(width) / double(height);
    const char *best = "1:1";
    double bestDist = 1e9;
    for (const GeminiAspectRatioEntry &entry : kGeminiAspectRatios)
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

void ComputeEditorAiGeminiTargetDimensions(uint32_t srcW, uint32_t srcH,
                                           std::string_view geminiImageSize,
                                           uint32_t &outW, uint32_t &outH)
{
    const std::string trimmed = TrimString(geminiImageSize);
    const uint32_t maxSide =
        (trimmed == "2K" || trimmed == "2k" || trimmed == "2048") ? 2048u : 1024u;
    if (srcW == 0u || srcH == 0u || srcW == srcH)
    {
        outW = maxSide;
        outH = maxSide;
        return;
    }
    if (srcW > srcH)
    {
        outW = maxSide;
        outH = std::max(1u, uint32_t(std::lround(double(maxSide) * double(srcH) / double(srcW))));
        return;
    }
    outH = maxSide;
    outW = std::max(1u, uint32_t(std::lround(double(maxSide) * double(srcW) / double(srcH))));
}

namespace
{
struct StripAxisSpec
{
    bool horiz = true;
    uint32_t targetAxis = 0u;
    uint32_t otherAxis = 0u;
    uint32_t minStrip = 0u;
    uint32_t maxStrip = 0u;
};

bool TryEvalStripAspectCandidate(const GeminiAspectRatioEntry &entry, const StripAxisSpec &spec,
                                 uint32_t &outCand, double &outErr)
{
    const long candRaw =
        spec.horiz ? (std::lround(double(spec.otherAxis) * entry.ratio) - long(spec.targetAxis))
                   : (std::lround(double(spec.otherAxis) / entry.ratio) - long(spec.targetAxis));
    if (candRaw < long(spec.minStrip) || candRaw > long(spec.maxStrip))
    {
        return false;
    }
    const uint32_t cand = uint32_t(candRaw);
    const double actualRatio = spec.horiz
                                   ? (double(spec.targetAxis + cand) / double(spec.otherAxis))
                                   : (double(spec.otherAxis) / double(spec.targetAxis + cand));
    const double err = std::abs(std::log(actualRatio / entry.ratio));
    if (err >= 0.015)
    {
        return false;
    }
    outCand = cand;
    outErr = err;
    return true;
}
} // namespace

uint32_t SelectGeminiStitchedStripSize(uint32_t workW, uint32_t workH, uint32_t refScaledW,
                                       uint32_t refScaledH, EditorAiReferenceEdge edge)
{
    if (edge == EditorAiReferenceEdge::None || workW == 0u || workH == 0u || refScaledW == 0u ||
        refScaledH == 0u)
    {
        return 0u;
    }
    const bool horiz = (edge == EditorAiReferenceEdge::Left || edge == EditorAiReferenceEdge::Right);
    const uint32_t targetAxis = horiz ? workW : workH;
    const uint32_t otherAxis = horiz ? workH : workW;
    const uint32_t maxRefAxis = horiz ? refScaledW : refScaledH;
    const uint32_t minStrip =
        std::min(maxRefAxis, std::max(32u, std::min(targetAxis, otherAxis) / 4u));
    const uint32_t maxStrip = std::min(maxRefAxis, targetAxis);
    const uint32_t idealStrip =
        std::clamp(std::max(targetAxis, otherAxis) / 2u, minStrip, maxStrip);
    const StripAxisSpec spec{ horiz, targetAxis, otherAxis, minStrip, maxStrip };

    uint32_t bestStrip = idealStrip;
    long bestDiff = 1L << 30;
    double bestErr = 1e9;
    for (const GeminiAspectRatioEntry &entry : kGeminiAspectRatios)
    {
        uint32_t cand = 0u;
        double err = 0.0;
        if (!TryEvalStripAspectCandidate(entry, spec, cand, err))
        {
            continue;
        }
        const long diff = std::abs(long(cand) - long(idealStrip));
        if (diff < bestDiff || (diff == bestDiff && err < bestErr))
        {
            bestDiff = diff;
            bestErr = err;
            bestStrip = cand;
        }
    }
    return bestStrip;
}

namespace
{
void AppendStripSizeCandidates(uint32_t minVal, uint32_t idealVal, uint32_t maxVal,
                               std::vector<uint32_t> &out)
{
    out.clear();
    if (maxVal == 0u)
    {
        out.push_back(0u);
        return;
    }
    out.push_back(minVal);
    out.push_back(idealVal);
    out.push_back(maxVal);
    for (uint32_t v = ((minVal + 15u) / 16u) * 16u; v <= maxVal; v += 16u)
    {
        out.push_back(v);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

bool HandleSingleCardinalStripSelection(const EditorAiGridStripRequest &in, uint32_t &outStripL,
                                        uint32_t &outStripR, uint32_t &outStripT,
                                        uint32_t &outStripB)
{
    const int activeCount =
        (in.hasLeft ? 1 : 0) + (in.hasRight ? 1 : 0) + (in.hasTop ? 1 : 0) + (in.hasBottom ? 1 : 0);
    if (activeCount != 1)
    {
        return activeCount == 0;
    }
    if (in.hasLeft)
    {
        outStripL = SelectGeminiStitchedStripSize(in.workW, in.workH, in.maxLeft, in.workH,
                                                  EditorAiReferenceEdge::Left);
    }
    else if (in.hasRight)
    {
        outStripR = SelectGeminiStitchedStripSize(in.workW, in.workH, in.maxRight, in.workH,
                                                  EditorAiReferenceEdge::Right);
    }
    else if (in.hasTop)
    {
        outStripT = SelectGeminiStitchedStripSize(in.workW, in.workH, in.workW, in.maxTop,
                                                  EditorAiReferenceEdge::Top);
    }
    else
    {
        outStripB = SelectGeminiStitchedStripSize(in.workW, in.workH, in.workW, in.maxBottom,
                                                  EditorAiReferenceEdge::Bottom);
    }
    return true;
}
uint32_t BuildAxisStripCandidates(bool hasA, bool hasB, uint32_t maxA, uint32_t maxB,
                                  uint32_t axisLen, uint32_t minSide, std::vector<uint32_t> &out)
{
    if (!hasA && !hasB)
    {
        out = { 0u };
        return 0u;
    }
    const uint32_t cap = (hasA && hasB) ? std::min(maxA, maxB) : (hasA ? maxA : maxB);
    const uint32_t minVal = std::min(cap, minSide);
    const uint32_t maxVal = std::min(cap, std::max(minVal, axisLen / 2u));
    const uint32_t idealVal = std::clamp(axisLen / 4u, minVal, maxVal);
    AppendStripSizeCandidates(minVal, idealVal, maxVal, out);
    return idealVal;
}

double MinGeminiStandardAspectError(double ratio)
{
    double minErr = 1e9;
    for (size_t r = 0; r < 9u; r++)
    {
        minErr = std::min(minErr, std::abs(std::log(ratio / kGeminiAspectRatios[r].ratio)));
    }
    return minErr;
}
} // namespace

void SelectGeminiGridStripSizes(const EditorAiGridStripRequest &in, uint32_t &outStripL,
                                uint32_t &outStripR, uint32_t &outStripT, uint32_t &outStripB)
{
    outStripL = 0u;
    outStripR = 0u;
    outStripT = 0u;
    outStripB = 0u;
    if (in.workW == 0u || in.workH == 0u ||
        HandleSingleCardinalStripSelection(in, outStripL, outStripR, outStripT, outStripB))
    {
        return;
    }

    const uint32_t cx = (in.hasLeft ? 1u : 0u) + (in.hasRight ? 1u : 0u);
    const uint32_t cy = (in.hasTop ? 1u : 0u) + (in.hasBottom ? 1u : 0u);
    const uint32_t minSide = std::max(32u, std::min(in.workW, in.workH) / 6u);

    std::vector<uint32_t> candX;
    std::vector<uint32_t> candY;
    const uint32_t idealX =
        BuildAxisStripCandidates(in.hasLeft, in.hasRight, in.maxLeft, in.maxRight, in.workW,
                                 minSide, candX);
    const uint32_t idealY =
        BuildAxisStripCandidates(in.hasTop, in.hasBottom, in.maxTop, in.maxBottom, in.workH,
                                 minSide, candY);

    uint32_t bestSx = idealX;
    uint32_t bestSy = idealY;
    double bestScore = 1e9;
    for (uint32_t sx : candX)
    {
        for (uint32_t sy : candY)
        {
            const double w = double(in.workW + cx * sx);
            const double h = double(in.workH + cy * sy);
            const double minErr = MinGeminiStandardAspectError(w / std::max(1.0, h));
            const double dev = double(std::abs(long(sx) - long(idealX))) / double(in.workW) +
                               double(std::abs(long(sy) - long(idealY))) / double(in.workH);
            const double score = minErr * 12.0 + dev;
            if (score < bestScore)
            {
                bestScore = score;
                bestSx = sx;
                bestSy = sy;
            }
        }
    }
    outStripL = in.hasLeft ? bestSx : 0u;
    outStripR = in.hasRight ? bestSx : 0u;
    outStripT = in.hasTop ? bestSy : 0u;
    outStripB = in.hasBottom ? bestSy : 0u;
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

const char *GenerateFromScratchInstructionForStyle(EditorAiTextureStyle style)
{
    switch (style)
    {
    case EditorAiTextureStyle::PixelArt:
        return "Generate a brand-new original retro game surface diffuse albedo texture from "
               "scratch in crisp pixel-art style with bold readable texel blocks and cohesive "
               "palette shading under neutral even diffuse lighting, flat orthographic view "
               "with no borders, perspective, or text.";
    case EditorAiTextureStyle::RetroGame:
        return "Generate a brand-new original classic 90s/early-2000s retro game surface diffuse "
               "albedo texture from scratch with authentic painted grit and vintage palette "
               "character (avoid glossy modern plastic CGI), under neutral even diffuse "
               "lighting, flat orthographic view with no borders, perspective, or text.";
    case EditorAiTextureStyle::CartoonComic:
        return "Generate a brand-new original stylized cartoon/comic game surface diffuse albedo "
               "texture from scratch with clean bold shapes, cohesive cel/comic shading, and "
               "stylized inked contours under neutral even diffuse lighting, flat orthographic "
               "view with no borders, perspective, or text.";
    case EditorAiTextureStyle::Realism:
    default:
        return "Generate a brand-new original rich, crisp, realistic PBR diffuse albedo surface "
               "texture from scratch with natural fine-grained material microstructure (metal "
               "grain, stone pores, weathered wear, smooth bevels) under neutral even diffuse "
               "lighting, flat orthographic view with no borders, perspective, or text. Do NOT "
               "produce a pixelated or pixel-art look.";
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
                   "bevels and height/normal/gloss boundaries faithful to the artwork.";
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
bool AreRefDiffuseBuffersSame(const EditorAiRefTextureBuffers &a,
                              const EditorAiRefTextureBuffers &b)
{
    if (!a.materialName.empty() && !b.materialName.empty())
    {
        return a.materialName == b.materialName;
    }
    return a.diffuseWidth == b.diffuseWidth && a.diffuseHeight == b.diffuseHeight &&
           a.diffuseRgba == b.diffuseRgba;
}

uint32_t MaxExtraGeminiRefImagesForModel(std::string_view model)
{
    return (model.find("2.5-flash") != std::string_view::npos) ? 2u : 5u;
}

std::vector<const EditorAiRefTextureBuffers *> CollectUniqueExtraRefTiles(
    const EditorAiInferenceRequest &req, uint32_t maxExtra)
{
    static constexpr int kPriorityOrder[8] = {
        kEditorAiGridLeft,    kEditorAiGridRight,    kEditorAiGridTop,      kEditorAiGridBottom,
        kEditorAiGridTopLeft, kEditorAiGridTopRight, kEditorAiGridBottomLeft, kEditorAiGridBottomRight,
    };
    std::vector<const EditorAiRefTextureBuffers *> out;
    auto tryAdd = [&](const EditorAiRefTextureBuffers &buf) {
        if (out.size() >= maxExtra || !buf.HasDiffuse())
        {
            return;
        }
        for (const EditorAiRefTextureBuffers *existing : out)
        {
            if (AreRefDiffuseBuffersSame(*existing, buf))
            {
                return;
            }
        }
        out.push_back(&buf);
    };
    for (int cell : kPriorityOrder)
    {
        tryAdd(req.neighborGrid[size_t(cell)]);
    }
    for (const EditorAiRefTextureBuffers &s : req.styleRefs)
    {
        tryAdd(s);
    }
    return out;
}

struct PromptRefSummary
{
    uint8_t cardinalMask = 0u;
    bool hasAnyRef = false;
    size_t extraRefCount = 0u;
};

PromptRefSummary SummarizePromptRefs(const EditorAiInferenceRequest &req)
{
    PromptRefSummary out;
    bool anyGrid = false;
    for (int cell = 0; cell < 9; cell++)
    {
        if (cell != kEditorAiGridCenter && req.neighborGrid[size_t(cell)].HasDiffuse())
        {
            anyGrid = true;
            break;
        }
    }
    if (anyGrid || !req.styleRefs.empty())
    {
        if (req.neighborGrid[kEditorAiGridLeft].HasDiffuse())
            out.cardinalMask |= kEditorAiCardinalLeft;
        if (req.neighborGrid[kEditorAiGridRight].HasDiffuse())
            out.cardinalMask |= kEditorAiCardinalRight;
        if (req.neighborGrid[kEditorAiGridTop].HasDiffuse())
            out.cardinalMask |= kEditorAiCardinalTop;
        if (req.neighborGrid[kEditorAiGridBottom].HasDiffuse())
            out.cardinalMask |= kEditorAiCardinalBottom;
        out.extraRefCount =
            CollectUniqueExtraRefTiles(req, MaxExtraGeminiRefImagesForModel(req.geminiModel)).size();
        out.hasAnyRef = (out.extraRefCount > 0u || out.cardinalMask != 0u);
        return out;
    }
    if (HasValidGeminiRefDiffuse(req))
    {
        out.hasAnyRef = true;
        const int idx = EditorAiCardinalIndexForEdge(req.referenceEdge);
        if (idx >= 0)
        {
            out.cardinalMask = uint8_t(1u << unsigned(idx));
        }
        out.extraRefCount = 1u;
    }
    return out;
}

std::string DescribeActiveCardinalSides(uint8_t mask)
{
    if (mask == (kEditorAiCardinalLeft | kEditorAiCardinalRight | kEditorAiCardinalTop |
                 kEditorAiCardinalBottom))
    {
        return "all four surrounding";
    }
    std::vector<const char *> names;
    if ((mask & kEditorAiCardinalLeft) != 0u)
        names.push_back("left");
    if ((mask & kEditorAiCardinalRight) != 0u)
        names.push_back("right");
    if ((mask & kEditorAiCardinalTop) != 0u)
        names.push_back("top");
    if ((mask & kEditorAiCardinalBottom) != 0u)
        names.push_back("bottom");
    if (names.empty())
        return "adjacent";
    if (names.size() == 1u)
        return names[0];
    if (names.size() == 2u)
        return std::string(names[0]) + " and " + names[1];
    return std::string(names[0]) + ", " + names[1] + ", and " + names[2];
}

std::string FormatExtraImagesDesc(size_t extraRefCount, bool hasCanvasImage)
{
    if (!hasCanvasImage)
    {
        return (extraRefCount <= 1u)
                   ? std::string("Image 1 is a finished reference tile.")
                   : ("Images 1.." + std::to_string(extraRefCount) +
                      " are finished style reference tiles.");
    }
    return (extraRefCount <= 1u)
               ? std::string("Image 2 is a full finished reference tile for global palette and "
                             "finish consistency.")
               : ("Images 2.." + std::to_string(1u + extraRefCount) +
                  " are finished neighbor and style reference tiles for global palette, lighting "
                  "tone, and material finish consistency.");
}

void AppendUpscaleReferencePromptInstructions(const EditorAiInferenceRequest &req,
                                              const PromptRefSummary &refSummary,
                                              std::string &outTask)
{
    const std::string sides = DescribeActiveCardinalSides(refSummary.cardinalMask);
    const std::string extraImagesDesc = FormatExtraImagesDesc(refSummary.extraRefCount, true);
    if (refSummary.cardinalMask != 0u)
    {
        if (req.bridgeCenterFromNeighbors || IsFromScratchGenerationRequest(req))
        {
            outTask +=
                " You are given multiple images. Image 1 is a stitched canvas whose " + sides +
                " strip(s) show finished adjacent neighbor tiles around a neutral gray center "
                "gap. " +
                extraImagesDesc +
                " Preserve the finished " + sides +
                " strip(s) verbatim and synthesize a seamless new center panel bridging all "
                "horizontal and vertical rails, moldings, trim, bolts, paint hues, and "
                "surface wear across EVERY joined boundary with ZERO pixel offset and ZERO "
                "step. Strictly preserve Image 1's exact canvas proportions.";
            return;
        }
        outTask +=
            " You are given multiple images. Image 1 is a stitched canvas whose " + sides +
            " strip(s) contain finished adjacent neighbor edges around the center target "
            "tile. " +
            extraImagesDesc +
            " Preserve all finished " + sides +
            " strip(s) and continue all rails, moldings, trim, bolts, seams, paint hues, and "
            "surface wear seamlessly across EVERY boundary with ZERO pixel offset, ZERO "
            "height step, and ZERO color shift while keeping center macro layout 1:1.";
        return;
    }

    if (IsFromScratchGenerationRequest(req))
    {
        const std::string styleImagesDesc = FormatExtraImagesDesc(refSummary.extraRefCount, false);
        outTask += " " + styleImagesDesc +
                   " Generate a brand-new original diffuse texture from scratch matching the "
                   "reference tiles' exact paint hue, surface finish, lighting tone, and texture "
                   "fidelity without copying their layout.";
        return;
    }

    outTask += " You are given " + extraImagesDesc +
               " Image 1 is the target diffuse texture whose exact macro layout and geometry "
               "you must upscale and output 1:1 while matching the reference tiles' exact "
               "paint hue, surface finish, lighting tone, and texture fidelity without "
               "copying their layout.";
}

void AppendReferencePromptInstructions(const EditorAiInferenceRequest &req,
                                       const PromptRefSummary &refSummary, std::string &outTask)
{
    if (!refSummary.hasAnyRef)
    {
        return;
    }
    if (req.mapKind == EditorAiMapKind::Upscale)
    {
        AppendUpscaleReferencePromptInstructions(req, refSummary, outTask);
        return;
    }
    if (refSummary.cardinalMask != 0u && req.mapKind == EditorAiMapKind::Normals)
    {
        const std::string sides = DescribeActiveCardinalSides(refSummary.cardinalMask);
        outTask += " The input image is a stitched canvas combining finished adjacent " + sides +
                   " strip(s) around the center target panel. Produce one globally consistent "
                   "tangent-space RGB normal map across the ENTIRE stitched canvas with uniform "
                   "bevel strength, neutral (128, 128, 255) flat baseline, and zero slope or "
                   "normal discontinuity across every boundary between the strips and the center "
                   "panel.";
        return;
    }
    if (refSummary.cardinalMask != 0u &&
        (req.mapKind == EditorAiMapKind::Height || req.mapKind == EditorAiMapKind::Gloss))
    {
        const std::string sides = DescribeActiveCardinalSides(refSummary.cardinalMask);
        outTask += " The input image is a stitched canvas combining finished adjacent " + sides +
                   " strip(s) around the center target panel. Produce one globally consistent "
                   "monochrome map across the ENTIRE stitched canvas with uniform depth/value "
                   "calibration, contrast, and zero brightness or height discontinuity across "
                   "every boundary between the strips and the center panel.";
    }
}

void AppendSeamlessPromptRule(const EditorAiInferenceRequest &req,
                              const PromptRefSummary &refSummary, std::string &outTask)
{
    if (!req.seamless)
    {
        return;
    }
    bool wrapX = true;
    bool wrapY = true;
    ResolveEditorAiSeamlessAxesMask(req.seamless, refSummary.cardinalMask, wrapX, wrapY);
    if (wrapX && wrapY)
    {
        outTask += " Keep seamless periodic tileability across top/bottom and left/right borders.";
    }
    else if (!wrapX && wrapY)
    {
        outTask += " Keep seamless vertical tileability across top/bottom borders only; do NOT "
                   "wrap horizontally across the joined edge.";
    }
    else if (wrapX && !wrapY)
    {
        outTask += " Keep seamless horizontal tileability across left/right borders only; do NOT "
                   "wrap vertically across the joined edge.";
    }
    else
    {
        outTask += " Do NOT wrap opposite outer edges onto each other; align every border "
                   "continuously to its adjacent reference strip.";
    }
}

bool EncodeGeminiInputImages(const EditorAiInferenceRequest &req,
                             const PreparedGeminiCanvas &canvas,
                             std::vector<std::string> &outB64Images, std::string &outError)
{
    outB64Images.clear();
    if (canvas.hasCanvasImage)
    {
        std::vector<uint8_t> pngBytes;
        if (!EncodeEditorRgbPng(canvas.canvasW, canvas.canvasH, canvas.rgba, pngBytes))
        {
            outError = "Failed encoding input PNG for Gemini API.";
            return false;
        }
        outB64Images.push_back(EncodeBase64(pngBytes.data(), pngBytes.size()));
    }

    if (req.mapKind == EditorAiMapKind::Upscale)
    {
        const bool pixelArt =
            (ResolveEffectiveGeminiTextureStyle(req) == EditorAiTextureStyle::PixelArt);
        const uint32_t maxExtra = MaxExtraGeminiRefImagesForModel(req.geminiModel);
        const std::vector<const EditorAiRefTextureBuffers *> refs =
            CollectUniqueExtraRefTiles(req, maxExtra);
        for (const EditorAiRefTextureBuffers *rb : refs)
        {
            std::vector<uint8_t> refWork;
            uint32_t refW = 0u;
            uint32_t refH = 0u;
            ScaleRgbaForGeminiCanvas(rb->diffuseRgba, rb->diffuseWidth, rb->diffuseHeight, pixelArt,
                                     refWork, refW, refH);
            std::vector<uint8_t> refPng;
            if (!EncodeEditorRgbPng(refW, refH, refWork, refPng))
            {
                outError = "Failed encoding reference PNG for Gemini API.";
                return false;
            }
            outB64Images.push_back(EncodeBase64(refPng.data(), refPng.size()));
        }
    }
    return true;
}
const char *GeminiMapPromptPrefix(EditorAiMapKind kind)
{
    switch (kind)
    {
    case EditorAiMapKind::Height:
        return "Height map instructions";
    case EditorAiMapKind::Normals:
        return "Normal map instructions";
    case EditorAiMapKind::Gloss:
        return "Gloss map instructions";
    case EditorAiMapKind::Upscale:
        return "Upscale instructions";
    default:
        return "Map instructions";
    }
}
} // namespace

std::string BuildGeminiPbrPrompt(const EditorAiInferenceRequest &req)
{
    const EditorAiTextureStyle style = ResolveEffectiveGeminiTextureStyle(req);
    std::string task;
    const bool fromScratch = IsFromScratchGenerationRequest(req);
    switch (req.mapKind)
    {
    case EditorAiMapKind::Height:
        task = "Convert the input diffuse surface texture into a monochrome PBR displacement "
               "height map (grayscale: white = raised plates, bevels, rivets, trim; black = "
               "recessed seams, mortar joints, deep cracks and corrosion pits). Keep flat stone "
               "faces and metal plates crisp and planar without artificial doming, pillowing, or "
               "bubbling.";
        break;
    case EditorAiMapKind::Normals:
        task = "Convert the input diffuse surface texture into a tangent-space RGB PBR normal "
               "map (DirectX +Y down tangent space: neutral flat surfaces = lavender-blue RGB "
               "(128, 128, 255); R encodes X slope where right-facing bevels are reddish/pink "
               "and left-facing bevels are cyan/blue; G encodes Y slope where downward-facing "
               "bevels are bright green and upward-facing bevels are purple/magenta; B is "
               "always positive > 128 pointing out of the surface). Keep flat stone faces and "
               "metal plates crisp and neutral (128, 128, 255) without artificial pillowing or "
               "doming, and encode fine micro-surface relief, bevels, seams, cracks, and rivets "
               "faithfully.";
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
        task = fromScratch ? GenerateFromScratchInstructionForStyle(style)
                           : UpscaleInstructionForStyle(style);
        break;
    case EditorAiMapKind::Emissive:
        task = "Generate a monochrome emissive mask for glowing lights only.";
        break;
    }

    const PromptRefSummary refSummary = SummarizePromptRefs(req);
    if (!fromScratch)
    {
        AppendTextureStyleAlignmentPrompt(req.mapKind, style, task);
    }
    AppendSeamlessPromptRule(req, refSummary, task);
    AppendReferencePromptInstructions(req, refSummary, task);
    const std::string extra = TrimString(req.userPrompt);
    if (!extra.empty())
    {
        task += " User material instructions: ";
        task += extra;
    }
    const std::string mapExtra = TrimString(req.mapPrompt);
    if (!mapExtra.empty())
    {
        task += " ";
        task += GeminiMapPromptPrefix(req.mapKind);
        task += ": ";
        task += mapExtra;
    }
    return task;
}

std::string BuildGeminiGenerateContentJsonWithImages(const std::string &prompt,
                                                     const std::vector<std::string> &pngBase64Images,
                                                     const std::string &aspectRatio,
                                                     const std::string &imageSize)
{
    size_t extraCap = 320u;
    for (const std::string &b64 : pngBase64Images)
    {
        extraCap += b64.size() + 64u;
    }
    std::string json;
    json.reserve(prompt.size() + extraCap);
    json += "{\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":";
    AppendEscapedEditorJsonString(json, prompt);
    json += "}";
    for (const std::string &b64 : pngBase64Images)
    {
        if (b64.empty())
        {
            continue;
        }
        json += ",{\"inlineData\":{\"mimeType\":\"image/png\",\"data\":";
        AppendEscapedEditorJsonString(json, b64);
        json += "}}";
    }
    json += "]}],\"generationConfig\":{\"responseModalities\":[\"IMAGE\",\"TEXT\"],"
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

std::string BuildGeminiGenerateContentJson(const std::string &prompt, const std::string &pngBase64,
                                           const std::string &aspectRatio,
                                           const std::string &imageSize)
{
    return BuildGeminiGenerateContentJsonWithImages(prompt, { pngBase64 }, aspectRatio, imageSize);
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

namespace
{
bool ValidateGeminiInferenceInputs(const EditorAiInferenceRequest &req,
                                   const EditorAiGeminiTransportFn &transport,
                                   std::string &outApiKey, std::string &outErr)
{
    if (req.mapKind == EditorAiMapKind::Delight)
    {
        outErr = "De-lighting uses local StableDelight (GGUF) and is disabled for Gemini API.";
        return false;
    }
    if (!req.useReference && req.mapKind != EditorAiMapKind::Upscale)
    {
        outErr = "Generating without a diffuse reference is only supported for Upscale or Generate.";
        return false;
    }
    const size_t expectedBytes = size_t(req.width) * size_t(req.height) * 4u;
    if (!IsFromScratchGenerationRequest(req) &&
        (req.width == 0u || req.height == 0u || req.diffuseRgba.size() != expectedBytes))
    {
        outErr = "Invalid diffuse texture buffer.";
        return false;
    }
    outApiKey = TrimString(req.geminiApiKey);
    if (outApiKey.empty())
    {
        outErr = "Missing Gemini API key. Configure it in System -> AI Providers -> Google Gemini "
                 "(or set GEMINI_API_KEY).";
        return false;
    }
    if (!transport)
    {
        outErr = "Gemini HTTPS transport unavailable.";
        return false;
    }
    return true;
}

bool FinalizeDecodedGeminiOutput(const EditorAiInferenceRequest &normReq,
                                 const PreparedGeminiCanvas &canvas, std::vector<uint8_t> &decRgba,
                                 uint32_t decW, uint32_t decH, EditorAiInferenceResult &res)
{
    if (canvas.gridLayout.HasAnyStrip())
    {
        SplitGeminiGridImages split;
        if (!SplitDecodedGridStitchedGeminiImages(decRgba, decW, decH, canvas.gridLayout, split))
        {
            res.errorMessage = "Failed splitting stitched Gemini output.";
            return false;
        }
        if (normReq.mapKind == EditorAiMapKind::Upscale)
        {
            FinalizeGeminiInferenceOutput(normReq, split.targetRgba, split.targetW, split.targetH,
                                          res);
        }
        else
        {
            FinalizeStitchedGridGeminiPbrOutput(normReq, canvas.gridLayout, split, res);
        }
        return true;
    }
    CropTiledImageIfNeeded(decRgba, decW, decH, canvas.tileCols, canvas.tileRows);
    FinalizeGeminiInferenceOutput(normReq, decRgba, decW, decH, res);
    return true;
}
} // namespace

EditorAiInferenceResult RunEditorAiGeminiInferenceWithTransport(
    const EditorAiInferenceRequest &req, const EditorAiGeminiTransportFn &transport,
    const std::atomic<bool> *cancelRequested)
{
    EditorAiInferenceResult res;
    res.mapKind = req.mapKind;
    std::string apiKey;
    if (!ValidateGeminiInferenceInputs(req, transport, apiKey, res.errorMessage))
    {
        return res;
    }

    EditorAiInferenceRequest normReq = req;
    PopulateEditorAiLegacyRefIntoGrid(normReq);

    ReportProgress(normReq.progressCb, 10, "Preparing image for Gemini API...");
    const PreparedGeminiCanvas canvas = PrepareGeminiInputCanvas(normReq);
    std::vector<std::string> b64Images;
    if (!EncodeGeminiInputImages(normReq, canvas, b64Images, res.errorMessage))
    {
        return res;
    }

    const std::string model = SanitizeGeminiModelId(normReq.geminiModel);
    const std::string payload = BuildGeminiGenerateContentJsonWithImages(
        BuildGeminiPbrPrompt(normReq), b64Images,
        SelectGeminiAspectRatio(canvas.canvasW, canvas.canvasH),
        TrimString(normReq.geminiImageSize));
    const std::string url = std::string(kGeminiApiBase) + model + ":generateContent";

    ReportProgress(normReq.progressCb, 30, "Waiting for Gemini API response...");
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

    ReportProgress(normReq.progressCb, 80, "Decoding Gemini image output...");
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
    if (!FinalizeDecodedGeminiOutput(normReq, canvas, decRgba, decW, decH, res))
    {
        return res;
    }
    res.providerLabel = "Gemini API (" + model + ")";
    res.ok = true;
    ReportProgress(normReq.progressCb, 100, "Done");
    return res;
}

EditorAiInferenceResult RunEditorAiGeminiInference(
    const EditorAiInferenceRequest &req, const std::atomic<bool> *cancelRequested)
{
    return RunEditorAiGeminiInferenceWithTransport(req, PostGeminiGenerateContentHttps,
                                                   cancelRequested);
}

namespace
{
const char *BatchPassDisplayName(EditorAiMapKind kind)
{
    switch (kind)
    {
    case EditorAiMapKind::Height:
        return "Height";
    case EditorAiMapKind::Normals:
        return "Normals";
    case EditorAiMapKind::Gloss:
        return "Gloss";
    case EditorAiMapKind::Upscale:
        return "Upscale";
    case EditorAiMapKind::Delight:
        return "De-lighting";
    case EditorAiMapKind::Emissive:
        return "Emissive";
    default:
        return "Map";
    }
}

template <typename RunOneFn>
EditorAiBatchResult RunAiRequestBatchImpl(const std::vector<EditorAiInferenceRequest> &requests,
                                          const RunOneFn &runOne,
                                          const EditorAiProgressCallback &progressCb,
                                          const std::atomic<bool> *cancelRequested)
{
    EditorAiBatchResult out;
    const size_t total = requests.size();
    for (size_t i = 0u; i < total; i++)
    {
        if (IsCancelled(cancelRequested))
        {
            out.cancelled = true;
            break;
        }
        EditorAiInferenceRequest passReq = requests[i];
        const char *passName = BatchPassDisplayName(passReq.mapKind);
        if (progressCb)
        {
            passReq.progressCb = [&, i, total, passName](int32_t pct, const std::string &stage) {
                const int32_t clamped = std::clamp(pct, 0, 100);
                const int32_t overall = int32_t((i * 100u + size_t(clamped)) / total);
                std::string label = passName;
                if (total > 1u)
                {
                    label += " (" + std::to_string(i + 1u) + "/" + std::to_string(total) + ")";
                }
                if (!stage.empty())
                {
                    label += ": " + stage;
                }
                progressCb(overall, label);
            };
        }
        EditorAiInferenceResult r = runOne(passReq, cancelRequested);
        if (r.cancelled)
        {
            out.cancelled = true;
            break;
        }
        if (!r.ok)
        {
            const std::string detail = r.errorMessage.empty() ? "AI inference failed." : r.errorMessage;
            out.errorMessage = (total > 1u) ? (std::string(passName) + " pass failed: " + detail)
                                            : detail;
            break;
        }
        out.items.push_back(std::move(r));
    }
    return out;
}
} // namespace

EditorAiBatchResult RunEditorAiGeminiBatchWithTransport(
    const std::vector<EditorAiInferenceRequest> &requests,
    const EditorAiGeminiTransportFn &transport, const EditorAiProgressCallback &progressCb,
    const std::atomic<bool> *cancelRequested)
{
    return RunAiRequestBatchImpl(
        requests,
        [&](const EditorAiInferenceRequest &r, const std::atomic<bool> *c) {
            return RunEditorAiGeminiInferenceWithTransport(r, transport, c);
        },
        progressCb, cancelRequested);
}

EditorAiBatchResult RunEditorAiInferenceBatch(const std::vector<EditorAiInferenceRequest> &requests,
                                              const EditorAiProgressCallback &progressCb,
                                              const std::atomic<bool> *cancelRequested)
{
    return RunAiRequestBatchImpl(requests, RunEditorAiTextureInference, progressCb,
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
