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

#include "EditorAiTexture.h"
#include "EditorAiGeminiClient.h"
#include "EditorAiWorkerClient.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <locale>
#include <sstream>
#include <string_view>

#if !defined(_WIN32)
#    include <sys/stat.h>
#endif

namespace
{

constexpr uint32_t kMinProcessingRes = 512u;
constexpr uint32_t kMaxProcessingRes = 2048u;
constexpr uint32_t kDefaultProcessingRes = 768u;
constexpr uint32_t kSeamlessHaloMaxPx = 64u;
constexpr uint32_t kMinDetrendHaloPx = 32u;

std::string GetEnvString(const char *name)
{
    if (name == nullptr)
    {
        return {};
    }
    const char *val = std::getenv(name);
    return val != nullptr ? std::string(val) : std::string{};
}

std::string LowerAscii(std::string s)
{
    for (char &ch : s)
    {
        ch = char(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string TrimWhitespace(std::string_view sv)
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

bool IsUsableRegularFile(const std::filesystem::path &path)
{
    std::error_code ec;
    return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

std::filesystem::path UserAiCacheBaseDir()
{
#if defined(_WIN32)
    std::string base = GetEnvString("LOCALAPPDATA");
    if (base.empty())
    {
        base = GetEnvString("USERPROFILE");
    }
    if (base.empty())
    {
        base = ".";
    }
    return std::filesystem::path(base) / "QuakeRay";
#else
    std::string xdgCache = GetEnvString("XDG_CACHE_HOME");
    if (!xdgCache.empty())
    {
        return std::filesystem::path(xdgCache) / "quakeray";
    }
    std::string home = GetEnvString("HOME");
    if (home.empty())
    {
        home = ".";
    }
    return std::filesystem::path(home) / ".cache" / "quakeray";
#endif
}

EditorAiBackend ParseBackendName(const std::string &raw, EditorAiBackend fallback)
{
    struct BackendAlias
    {
        const char *name;
        EditorAiBackend backend;
    };
    static constexpr BackendAlias kAliases[] = {
        { "pbrfusion4", EditorAiBackend::PbrFusion4 },
        { "pbrfusion", EditorAiBackend::PbrFusion4 },
        { "pbr_fusion4", EditorAiBackend::PbrFusion4 },
        { "pbr_fusion", EditorAiBackend::PbrFusion4 },
        { "lotus_normal_d", EditorAiBackend::PbrFusion4 },
        { "lotus_normal", EditorAiBackend::PbrFusion4 },
        { "lotus", EditorAiBackend::PbrFusion4 },
        { "lotus_normal_g", EditorAiBackend::PbrFusion4 },
        { "lotus_depth_d", EditorAiBackend::PbrFusion4 },
        { "lotus_depth", EditorAiBackend::PbrFusion4 },
        { "deepbump", EditorAiBackend::PbrFusion4 },
        { "local", EditorAiBackend::PbrFusion4 },
        { "stable_delight", EditorAiBackend::StableDelight },
        { "delight", EditorAiBackend::StableDelight },
        { "yoso_delight", EditorAiBackend::StableDelight },
        { "realplksr_pbrify", EditorAiBackend::RealPlksrPbrify },
        { "realplksr", EditorAiBackend::RealPlksrPbrify },
        { "pbrify", EditorAiBackend::RealPlksrPbrify },
        { "4x-pbrify-rplksrd-v3", EditorAiBackend::RealPlksrPbrify },
    };
    const std::string low = LowerAscii(TrimWhitespace(raw));
    for (const BackendAlias &entry : kAliases)
    {
        if (low == entry.name)
        {
            return entry.backend;
        }
    }
    return fallback;
}

struct JsonCursor
{
    const std::string &src;
    size_t pos = 0;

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
};

bool ParseJsonString(JsonCursor &c, std::string &out)
{
    c.SkipWs();
    if (c.pos >= c.src.size() || c.src[c.pos] != '"')
    {
        return false;
    }
    c.pos++;
    out.clear();
    while (c.pos < c.src.size())
    {
        const char ch = c.src[c.pos++];
        if (ch == '"')
        {
            return true;
        }
        if (ch != '\\')
        {
            out.push_back(ch);
            continue;
        }
        if (c.pos >= c.src.size())
        {
            return false;
        }
        const char esc = c.src[c.pos++];
        switch (esc)
        {
        case '"':
        case '\\':
        case '/':
            out.push_back(esc);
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
        default:
            out.push_back(esc);
            break;
        }
    }
    return false;
}

bool ParseJsonUint(JsonCursor &c, uint32_t &outVal)
{
    c.SkipWs();
    const size_t start = c.pos;
    while (c.pos < c.src.size() && std::isdigit(static_cast<unsigned char>(c.src[c.pos])) != 0)
    {
        c.pos++;
    }
    if (c.pos == start)
    {
        return false;
    }
    const std::string token = c.src.substr(start, c.pos - start);
    char *endPtr = nullptr;
    const unsigned long parsed = std::strtoul(token.c_str(), &endPtr, 10);
    if (endPtr == nullptr || *endPtr != '\0')
    {
        return false;
    }
    outVal = uint32_t(parsed);
    return true;
}

bool SkipJsonValue(JsonCursor &c, int depth = 0);

bool SkipJsonComposite(JsonCursor &c, char closeCh, int depth)
{
    c.pos++;
    c.SkipWs();
    if (c.pos < c.src.size() && c.src[c.pos] == closeCh)
    {
        c.pos++;
        return true;
    }
    while (c.pos < c.src.size())
    {
        if (closeCh == '}')
        {
            std::string dummyKey;
            if (!ParseJsonString(c, dummyKey) || !c.Consume(':'))
            {
                return false;
            }
        }
        if (!SkipJsonValue(c, depth + 1))
        {
            return false;
        }
        if (c.Consume(','))
        {
            continue;
        }
        return c.Consume(closeCh);
    }
    return false;
}

bool SkipJsonValue(JsonCursor &c, int depth)
{
    if (depth > 16)
    {
        return false;
    }
    c.SkipWs();
    if (c.pos >= c.src.size())
    {
        return false;
    }
    const char ch = c.src[c.pos];
    if (ch == '"')
    {
        std::string dummy;
        return ParseJsonString(c, dummy);
    }
    if (ch == '{')
    {
        return SkipJsonComposite(c, '}', depth);
    }
    if (ch == '[')
    {
        return SkipJsonComposite(c, ']', depth);
    }
    const size_t start = c.pos;
    while (c.pos < c.src.size() && c.src[c.pos] != ',' && c.src[c.pos] != '}' &&
           c.src[c.pos] != ']' && std::isspace(static_cast<unsigned char>(c.src[c.pos])) == 0)
    {
        c.pos++;
    }
    return c.pos > start;
}

bool ParseJsonScalarToken(JsonCursor &c, std::string &outToken)
{
    c.SkipWs();
    const size_t start = c.pos;
    while (c.pos < c.src.size() && c.src[c.pos] != ',' && c.src[c.pos] != '}' &&
           c.src[c.pos] != ']' && std::isspace(static_cast<unsigned char>(c.src[c.pos])) == 0)
    {
        c.pos++;
    }
    if (c.pos == start)
    {
        return false;
    }
    outToken = c.src.substr(start, c.pos - start);
    return true;
}

bool ParseJsonBool(JsonCursor &c, bool &outVal)
{
    std::string tok;
    if (!ParseJsonScalarToken(c, tok))
    {
        return false;
    }
    if (tok == "true")
    {
        outVal = true;
        return true;
    }
    if (tok == "false")
    {
        outVal = false;
        return true;
    }
    return false;
}

bool ParseJsonInt(JsonCursor &c, int32_t &outVal)
{
    std::string tok;
    if (!ParseJsonScalarToken(c, tok))
    {
        return false;
    }
    std::istringstream iss(tok);
    iss.imbue(std::locale::classic());
    int32_t v = 0;
    if (!(iss >> v) || !(iss >> std::ws).eof())
    {
        return false;
    }
    outVal = v;
    return true;
}

bool ParseJsonFloat(JsonCursor &c, float &outVal)
{
    std::string tok;
    if (!ParseJsonScalarToken(c, tok))
    {
        return false;
    }
    std::istringstream iss(tok);
    iss.imbue(std::locale::classic());
    float v = 0.0f;
    if (!(iss >> v) || !(iss >> std::ws).eof() || !std::isfinite(v))
    {
        return false;
    }
    outVal = v;
    return true;
}

template <typename Fn>
bool ParseJsonObjectFields(JsonCursor &c, const Fn &onField)
{
    if (!c.Consume('{'))
    {
        return false;
    }
    if (c.Consume('}'))
    {
        return true;
    }
    while (c.pos < c.src.size())
    {
        std::string key;
        if (!ParseJsonString(c, key) || !c.Consume(':'))
        {
            return false;
        }
        if (!onField(key))
        {
            return false;
        }
        if (c.Consume(','))
        {
            continue;
        }
        return c.Consume('}');
    }
    return false;
}

bool ParseToneParamsField(const std::string &key, JsonCursor &c, EditorAiToneParams &tone)
{
    if (key == "contrast_gain" && ParseJsonFloat(c, tone.contrastGain))
    {
        tone.contrastGain = std::clamp(tone.contrastGain, 0.1f, 4.0f);
        return true;
    }
    if (key == "bias_threshold" && ParseJsonFloat(c, tone.biasThreshold))
    {
        tone.biasThreshold = std::clamp(tone.biasThreshold, -1.0f, 1.0f);
        return true;
    }
    return false;
}

bool ParseUpscaleParamsObj(JsonCursor &c, EditorAiUpscaleParams &out)
{
    return ParseJsonObjectFields(c, [&](const std::string &k) {
        if (k == "output_scale")
        {
            int32_t s = out.outputScale;
            if (!ParseJsonInt(c, s))
                return false;
            out.outputScale = (s == 2) ? 2 : 4;
            return true;
        }
        if (k == "strength" && ParseJsonFloat(c, out.strength))
        {
            out.strength = std::clamp(out.strength, 0.0f, 1.0f);
            return true;
        }
        if (k == "sharpen" && ParseJsonFloat(c, out.sharpen))
        {
            out.sharpen = std::clamp(out.sharpen, 0.0f, 1.0f);
            return true;
        }
        if (k == "seamless")
        {
            return ParseJsonBool(c, out.seamless);
        }
        return SkipJsonValue(c);
    });
}

bool ParseDelightParamsObj(JsonCursor &c, EditorAiDelightParams &out)
{
    return ParseJsonObjectFields(c, [&](const std::string &k) {
        if (k == "strength" && ParseJsonFloat(c, out.strength))
        {
            out.strength = std::clamp(out.strength, 0.0f, 1.0f);
            return true;
        }
        if (k == "detail_preserve" && ParseJsonFloat(c, out.detailPreserve))
        {
            out.detailPreserve = std::clamp(out.detailPreserve, 0.0f, 1.0f);
            return true;
        }
        if (k == "seamless")
        {
            return ParseJsonBool(c, out.seamless);
        }
        return SkipJsonValue(c);
    });
}

bool ParsePbrHeightParamsObj(JsonCursor &c, EditorAiPbrHeightParams &out)
{
    return ParseJsonObjectFields(c, [&](const std::string &k) {
        if (k == "invert")
            return ParseJsonBool(c, out.invert);
        if (k == "pre_smooth" && ParseJsonFloat(c, out.preSmooth))
        {
            out.preSmooth = std::clamp(out.preSmooth, 0.0f, 1.0f);
            return true;
        }
        if (k == "smooth" && ParseJsonFloat(c, out.smooth))
        {
            out.smooth = std::clamp(out.smooth, 0.0f, 1.0f);
            return true;
        }
        if (k == "intensity_blend" && ParseJsonFloat(c, out.intensityBlend))
        {
            out.intensityBlend = std::clamp(out.intensityBlend, 0.0f, 0.6f);
            return true;
        }
        if (ParseToneParamsField(k, c, out.tone))
            return true;
        return SkipJsonValue(c);
    });
}

bool ParsePbrNormalDirectField(const std::string &k, JsonCursor &c, EditorAiPbrNormalParams &out,
                               bool &outHandled)
{
    outHandled = true;
    if (k == "micro_detail" && ParseJsonFloat(c, out.microDetail))
    {
        out.microDetail = std::clamp(out.microDetail, 0.0f, 0.5f);
        return true;
    }
    if (k == "strength" && ParseJsonFloat(c, out.strength))
    {
        out.strength = std::clamp(out.strength, 0.2f, 3.0f);
        return true;
    }
    if (k == "direct_smooth" && ParseJsonFloat(c, out.directSmooth))
    {
        out.directSmooth = std::clamp(out.directSmooth, 0.0f, 1.0f);
        return true;
    }
    if (k == "direct_micro_detail" && ParseJsonFloat(c, out.directMicroDetail))
    {
        out.directMicroDetail = std::clamp(out.directMicroDetail, 0.0f, 0.5f);
        return true;
    }
    outHandled = false;
    return true;
}

bool ParsePbrNormalParamsObj(JsonCursor &c, EditorAiPbrNormalParams &out)
{
    return ParseJsonObjectFields(c, [&](const std::string &k) {
        if (k == "invert")
            return ParseJsonBool(c, out.invert);
        if (k == "invert_y")
            return ParseJsonBool(c, out.invertY);
        if (k == "pre_smooth" && ParseJsonFloat(c, out.preSmooth))
        {
            out.preSmooth = std::clamp(out.preSmooth, 0.0f, 1.0f);
            return true;
        }
        if (k == "smooth" && ParseJsonFloat(c, out.smooth))
        {
            out.smooth = std::clamp(out.smooth, 0.0f, 1.0f);
            return true;
        }
        if (k == "intensity_blend" && ParseJsonFloat(c, out.intensityBlend))
        {
            out.intensityBlend = std::clamp(out.intensityBlend, 0.0f, 0.6f);
            return true;
        }
        bool handled = false;
        const bool ok = ParsePbrNormalDirectField(k, c, out, handled);
        if (handled)
            return ok;
        if (ParseToneParamsField(k, c, out.tone))
            return true;
        return SkipJsonValue(c);
    });
}

bool ParsePbrGlossParamsObj(JsonCursor &c, EditorAiPbrGlossParams &out)
{
    return ParseJsonObjectFields(c, [&](const std::string &k) {
        if (k == "invert")
            return ParseJsonBool(c, out.invert);
        if (k == "pre_smooth" && ParseJsonFloat(c, out.preSmooth))
        {
            out.preSmooth = std::clamp(out.preSmooth, 0.0f, 1.0f);
            return true;
        }
        if (k == "smooth" && ParseJsonFloat(c, out.smooth))
        {
            out.smooth = std::clamp(out.smooth, 0.0f, 1.0f);
            return true;
        }
        if (ParseToneParamsField(k, c, out.tone))
            return true;
        return SkipJsonValue(c);
    });
}

bool ParseToneParamsObj(JsonCursor &c, EditorAiToneParams &out)
{
    return ParseJsonObjectFields(c, [&](const std::string &k) {
        if (ParseToneParamsField(k, c, out))
            return true;
        return SkipJsonValue(c);
    });
}

bool ParseDialogParamsScalarField(const std::string &k, JsonCursor &c,
                                  EditorAiDialogSavedParams &out, bool &outHandled)
{
    outHandled = true;
    if (k == "prompt")
        return ParseJsonString(c, out.prompt);
    if (k == "height_prompt")
        return ParseJsonString(c, out.heightPrompt);
    if (k == "normal_prompt")
        return ParseJsonString(c, out.normalPrompt);
    if (k == "gloss_prompt")
        return ParseJsonString(c, out.glossPrompt);
    if (k == "preset_id")
        return ParseJsonString(c, out.presetId);
    if (k == "texture_style")
    {
        std::string val;
        if (!ParseJsonString(c, val))
            return false;
        out.textureStyle = ParseEditorAiTextureStyle(val, out.textureStyle);
        return true;
    }
    if (k == "preserve_pixel_art")
    {
        bool px = false;
        if (!ParseJsonBool(c, px))
            return false;
        if (px)
            out.textureStyle = EditorAiTextureStyle::PixelArt;
        return true;
    }
    struct BoolField
    {
        const char *name;
        bool *dst;
    };
    const BoolField kBoolFields[] = {
        { "use_reference", &out.useReference },
        { "delight_use_upscaled", &out.delightUseUpscaled },
        { "pbr_seamless", &out.pbrSeamless },
        { "pbr_use_upscaled", &out.pbrUseUpscaled },
        { "pbr_use_delit", &out.pbrUseDelit },
        { "pbr_generate_height", &out.pbrGenerateHeight },
        { "pbr_generate_normals", &out.pbrGenerateNormals },
        { "pbr_generate_gloss", &out.pbrGenerateGloss },
    };
    for (const BoolField &bf : kBoolFields)
    {
        if (k == bf.name)
            return ParseJsonBool(c, *bf.dst);
    }
    outHandled = false;
    return true;
}

bool ParseDialogParamsField(const std::string &k, JsonCursor &c, EditorAiDialogSavedParams &out)
{
    bool handled = false;
    if (!ParseDialogParamsScalarField(k, c, out, handled))
        return false;
    if (handled)
        return true;
    if (k == "upscale")
        return ParseUpscaleParamsObj(c, out.upscale);
    if (k == "delight")
        return ParseDelightParamsObj(c, out.delight);
    if (k == "pbr_height")
        return ParsePbrHeightParamsObj(c, out.pbrHeight);
    if (k == "pbr_normal")
        return ParsePbrNormalParamsObj(c, out.pbrNormal);
    if (k == "pbr_gloss")
        return ParsePbrGlossParamsObj(c, out.pbrGloss);
    if (k == "emissive_tone")
        return ParseToneParamsObj(c, out.emissiveTone);
    return SkipJsonValue(c);
}

bool ParseDialogParamsObj(JsonCursor &c, EditorAiDialogSavedParams &out)
{
    return ParseJsonObjectFields(c, [&](const std::string &k) {
        return ParseDialogParamsField(k, c, out);
    });
}

bool ParseLocalConfigField(const std::string &key, JsonCursor &c, EditorAiLocalConfig &outConfig)
{
    if (key == "provider")
    {
        std::string val;
        if (!ParseJsonString(c, val))
        {
            return false;
        }
        outConfig.provider = ParseEditorAiProvider(val);
        return true;
    }
    if (key == "active_backend")
    {
        std::string val;
        if (!ParseJsonString(c, val))
        {
            return false;
        }
        outConfig.activeBackend = ParseBackendName(val, outConfig.activeBackend);
        return true;
    }
    if (key == "processing_res")
    {
        uint32_t val = kDefaultProcessingRes;
        if (!ParseJsonUint(c, val))
        {
            return false;
        }
        outConfig.processingRes = std::clamp(val, kMinProcessingRes, kMaxProcessingRes);
        return true;
    }
    if (key == "models_dir")
    {
        return ParseJsonString(c, outConfig.modelsDir);
    }
    if (key == "gemini_api_key")
    {
        return ParseJsonString(c, outConfig.geminiApiKey);
    }
    if (key == "gemini_model")
    {
        return ParseJsonString(c, outConfig.geminiModel);
    }
    if (key == "gemini_image_size")
    {
        return ParseJsonString(c, outConfig.geminiImageSize);
    }
    if (key == "dialog_params")
    {
        return ParseDialogParamsObj(c, outConfig.dialogParams);
    }
    return SkipJsonValue(c);
}

bool ParseLocalConfigObject(JsonCursor &c, EditorAiLocalConfig &outConfig)
{
    if (!c.Consume('{'))
    {
        return false;
    }
    if (c.Consume('}'))
    {
        return true;
    }
    while (c.pos < c.src.size())
    {
        std::string key;
        if (!ParseJsonString(c, key) || !c.Consume(':'))
        {
            return false;
        }
        if (!ParseLocalConfigField(key, c, outConfig))
        {
            return false;
        }
        if (c.Consume(','))
        {
            continue;
        }
        return c.Consume('}');
    }
    return false;
}

void AppendJsonFloat(std::string &out, float value)
{
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss.setf(std::ios::fixed);
    oss.precision(4);
    oss << (std::isfinite(value) ? value : 0.0f);
    out += oss.str();
}

void AppendJsonBool(std::string &out, bool value)
{
    out += value ? "true" : "false";
}

void AppendToneFields(std::string &json, const EditorAiToneParams &t)
{
    json += "\"contrast_gain\": ";
    AppendJsonFloat(json, t.contrastGain);
    json += ", \"bias_threshold\": ";
    AppendJsonFloat(json, t.biasThreshold);
}

void AppendDialogParamsJson(std::string &json, const EditorAiDialogSavedParams &dp)
{
    json += "  \"dialog_params\": {\n";
    json += "    \"prompt\": ";
    AppendEscapedEditorJsonString(json, dp.prompt);
    json += ",\n    \"height_prompt\": ";
    AppendEscapedEditorJsonString(json, dp.heightPrompt);
    json += ",\n    \"normal_prompt\": ";
    AppendEscapedEditorJsonString(json, dp.normalPrompt);
    json += ",\n    \"gloss_prompt\": ";
    AppendEscapedEditorJsonString(json, dp.glossPrompt);
    json += ",\n    \"preset_id\": ";
    AppendEscapedEditorJsonString(json, dp.presetId);
    json += ",\n    \"texture_style\": ";
    AppendEscapedEditorJsonString(json, EditorAiTextureStyleId(dp.textureStyle));
    json += ",\n    \"use_reference\": ";
    AppendJsonBool(json, dp.useReference);
    json += ",\n    \"delight_use_upscaled\": ";
    AppendJsonBool(json, dp.delightUseUpscaled);
    json += ",\n    \"pbr_seamless\": ";
    AppendJsonBool(json, dp.pbrSeamless);
    json += ",\n    \"pbr_use_upscaled\": ";
    AppendJsonBool(json, dp.pbrUseUpscaled);
    json += ",\n    \"pbr_use_delit\": ";
    AppendJsonBool(json, dp.pbrUseDelit);
    json += ",\n    \"pbr_generate_height\": ";
    AppendJsonBool(json, dp.pbrGenerateHeight);
    json += ",\n    \"pbr_generate_normals\": ";
    AppendJsonBool(json, dp.pbrGenerateNormals);
    json += ",\n    \"pbr_generate_gloss\": ";
    AppendJsonBool(json, dp.pbrGenerateGloss);
    json += ",\n    \"upscale\": { \"output_scale\": " + std::to_string(dp.upscale.outputScale) +
            ", \"strength\": ";
    AppendJsonFloat(json, dp.upscale.strength);
    json += ", \"sharpen\": ";
    AppendJsonFloat(json, dp.upscale.sharpen);
    json += ", \"seamless\": ";
    AppendJsonBool(json, dp.upscale.seamless);
    json += " },\n    \"delight\": { \"strength\": ";
    AppendJsonFloat(json, dp.delight.strength);
    json += ", \"detail_preserve\": ";
    AppendJsonFloat(json, dp.delight.detailPreserve);
    json += ", \"seamless\": ";
    AppendJsonBool(json, dp.delight.seamless);
    json += " },\n    \"pbr_height\": { \"invert\": ";
    AppendJsonBool(json, dp.pbrHeight.invert);
    json += ", \"pre_smooth\": ";
    AppendJsonFloat(json, dp.pbrHeight.preSmooth);
    json += ", \"smooth\": ";
    AppendJsonFloat(json, dp.pbrHeight.smooth);
    json += ", \"intensity_blend\": ";
    AppendJsonFloat(json, dp.pbrHeight.intensityBlend);
    json += ", ";
    AppendToneFields(json, dp.pbrHeight.tone);
    json += " },\n    \"pbr_normal\": { \"invert\": ";
    AppendJsonBool(json, dp.pbrNormal.invert);
    json += ", \"invert_y\": ";
    AppendJsonBool(json, dp.pbrNormal.invertY);
    json += ", \"pre_smooth\": ";
    AppendJsonFloat(json, dp.pbrNormal.preSmooth);
    json += ", \"smooth\": ";
    AppendJsonFloat(json, dp.pbrNormal.smooth);
    json += ", \"intensity_blend\": ";
    AppendJsonFloat(json, dp.pbrNormal.intensityBlend);
    json += ", \"strength\": ";
    AppendJsonFloat(json, dp.pbrNormal.strength);
    json += ", \"micro_detail\": ";
    AppendJsonFloat(json, dp.pbrNormal.microDetail);
    json += ", \"direct_smooth\": ";
    AppendJsonFloat(json, dp.pbrNormal.directSmooth);
    json += ", \"direct_micro_detail\": ";
    AppendJsonFloat(json, dp.pbrNormal.directMicroDetail);
    json += ", ";
    AppendToneFields(json, dp.pbrNormal.tone);
    json += " },\n    \"pbr_gloss\": { \"invert\": ";
    AppendJsonBool(json, dp.pbrGloss.invert);
    json += ", \"pre_smooth\": ";
    AppendJsonFloat(json, dp.pbrGloss.preSmooth);
    json += ", \"smooth\": ";
    AppendJsonFloat(json, dp.pbrGloss.smooth);
    json += ", ";
    AppendToneFields(json, dp.pbrGloss.tone);
    json += " },\n    \"emissive_tone\": { ";
    AppendToneFields(json, dp.emissiveTone);
    json += " }\n  }";
}

std::string SerializeLocalConfigJson(const EditorAiLocalConfig &config)
{
    const uint32_t clampedRes =
        std::clamp(config.processingRes, kMinProcessingRes, kMaxProcessingRes);
    std::string json;
    json.reserve(1024);
    json += "{\n  \"provider\": ";
    AppendEscapedEditorJsonString(json, EditorAiProviderId(config.provider));
    json += ",\n  \"active_backend\": ";
    AppendEscapedEditorJsonString(json, EditorAiBackendId(config.activeBackend));
    json += ",\n  \"processing_res\": " + std::to_string(clampedRes);
    json += ",\n  \"models_dir\": ";
    AppendEscapedEditorJsonString(json, config.modelsDir);
    json += ",\n  \"gemini_api_key\": ";
    AppendEscapedEditorJsonString(json, config.geminiApiKey);
    json += ",\n  \"gemini_model\": ";
    AppendEscapedEditorJsonString(json, config.geminiModel);
    json += ",\n  \"gemini_image_size\": ";
    AppendEscapedEditorJsonString(json, config.geminiImageSize);
    json += ",\n";
    AppendDialogParamsJson(json, config.dialogParams);
    json += "\n}\n";
    return json;
}

bool WriteTextFileAtomic(const std::filesystem::path &path, const std::string &contents,
                         std::string &outError)
{
    std::error_code ec;
    if (path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec)
        {
            outError = "Failed creating config directory: " + ec.message();
            return false;
        }
    }

    const std::filesystem::path tmpPath = path.string() + ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            outError = "Failed opening temporary config file";
            return false;
        }
        out.write(contents.data(), std::streamsize(contents.size()));
        if (!out.good())
        {
            std::filesystem::remove(tmpPath, ec);
            outError = "Failed writing temporary config file";
            return false;
        }
    }

#if !defined(_WIN32)
    ::chmod(tmpPath.c_str(), S_IRUSR | S_IWUSR);
#endif
    std::filesystem::rename(tmpPath, path, ec);
    if (ec)
    {
        std::filesystem::remove(tmpPath, ec);
        outError = "Failed finalizing config file: " + ec.message();
        return false;
    }
    return true;
}

bool ReadRegularTextFile(const std::filesystem::path &path, std::string &outText)
{
    if (!IsUsableRegularFile(path))
    {
        return false;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return false;
    }
    outText.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return file.good() || file.eof();
}

float RgbLuminance01(uint8_t r, uint8_t g, uint8_t b)
{
    return (0.2126f * float(r) + 0.7152f * float(g) + 0.0722f * float(b)) / 255.0f;
}

uint8_t FloatToByte(float v)
{
    return uint8_t(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
}

int WrapOrClampCoord(int coord, int limit, bool seamless)
{
    if (limit <= 0)
    {
        return 0;
    }
    if (seamless)
    {
        const int rem = coord % limit;
        return rem < 0 ? rem + limit : rem;
    }
    return std::clamp(coord, 0, limit - 1);
}

void SampleRgbaBilinearWrapped(const uint8_t *src, uint32_t srcW, uint32_t srcH, float u, float v,
                               bool seamless, float out[4])
{
    const float rawFx = u * float(srcW) - 0.5f;
    const float rawFy = v * float(srcH) - 0.5f;
    const int xBase = int(std::floor(rawFx));
    const int yBase = int(std::floor(rawFy));
    const float tx = rawFx - float(xBase);
    const float ty = rawFy - float(yBase);

    const int x0 = WrapOrClampCoord(xBase, int(srcW), seamless);
    const int y0 = WrapOrClampCoord(yBase, int(srcH), seamless);
    const int x1 = WrapOrClampCoord(xBase + 1, int(srcW), seamless);
    const int y1 = WrapOrClampCoord(yBase + 1, int(srcH), seamless);

    const uint8_t *p00 = src + (size_t(y0) * srcW + size_t(x0)) * 4u;
    const uint8_t *p10 = src + (size_t(y0) * srcW + size_t(x1)) * 4u;
    const uint8_t *p01 = src + (size_t(y1) * srcW + size_t(x0)) * 4u;
    const uint8_t *p11 = src + (size_t(y1) * srcW + size_t(x1)) * 4u;

    for (int c = 0; c < 4; c++)
    {
        const float top = float(p00[c]) + (float(p10[c]) - float(p00[c])) * tx;
        const float bot = float(p01[c]) + (float(p11[c]) - float(p01[c])) * tx;
        out[c] = top + (bot - top) * ty;
    }
}

void SampleRgbaBilinear(const uint8_t *src, uint32_t srcW, uint32_t srcH, float u, float v,
                        float out[4])
{
    SampleRgbaBilinearWrapped(src, srcW, srcH, std::clamp(u, 0.0f, 1.0f), std::clamp(v, 0.0f, 1.0f),
                              false, out);
}

struct ScalarFieldView
{
    const std::vector<float> &field;
    uint32_t width = 0;
    uint32_t height = 0;
    bool wrapX = true;
    bool wrapY = true;
    const EditorAiSeamBorders *seamBorders = nullptr;
};

struct SeamCornerQuery
{
    const std::vector<float> *vSide = nullptr;
    size_t vIdx = 0u;
    const std::vector<float> *hSide = nullptr;
    size_t hIdx = 0u;
    float corner = 0.0f;
    bool hasCorner = false;
    bool hasV = false;
    bool hasH = false;
};

bool TrySampleSeamCornerQuery(const SeamCornerQuery &q, float &outVal)
{
    if (q.hasCorner)
    {
        outVal = q.corner;
        return true;
    }
    if (q.hasV && q.hasH && q.vSide != nullptr && q.hSide != nullptr && q.vIdx < q.vSide->size() &&
        q.hIdx < q.hSide->size())
    {
        outVal = 0.5f * ((*q.vSide)[q.vIdx] + (*q.hSide)[q.hIdx]);
        return true;
    }
    return false;
}

float SampleSeamCornerOrClamp(const ScalarFieldView &view, int x, int y)
{
    const EditorAiSeamBorders &sb = *view.seamBorders;
    const int w = int(view.width);
    const int h = int(view.height);
    if ((x < 0 || x >= w) && (y < 0 || y >= h))
    {
        const size_t cornerIdx = size_t(x >= w ? 1 : 0) + size_t(y >= h ? 2 : 0);
        const SeamCornerQuery kCorners[4] = {
            { &sb.left, 0u, &sb.top, 0u, sb.cornerTL, sb.hasCornerTL, sb.hasLeft, sb.hasTop },
            { &sb.right, 0u, &sb.top, size_t(w - 1), sb.cornerTR, sb.hasCornerTR, sb.hasRight,
              sb.hasTop },
            { &sb.left, size_t(h - 1), &sb.bottom, 0u, sb.cornerBL, sb.hasCornerBL, sb.hasLeft,
              sb.hasBottom },
            { &sb.right, size_t(h - 1), &sb.bottom, size_t(w - 1), sb.cornerBR, sb.hasCornerBR,
              sb.hasRight, sb.hasBottom },
        };
        float cornerVal = 0.0f;
        if (TrySampleSeamCornerQuery(kCorners[cornerIdx], cornerVal))
        {
            return cornerVal;
        }
    }
    const int sx = WrapOrClampCoord(x, w, view.wrapX);
    const int sy = WrapOrClampCoord(y, h, view.wrapY);
    return view.field[size_t(sy) * view.width + size_t(sx)];
}

bool TrySampleSingleSeamBorder(const ScalarFieldView &view, int x, int y, float &outVal)
{
    const int w = int(view.width);
    const int h = int(view.height);
    const EditorAiSeamBorders &sb = *view.seamBorders;
    if (x < 0 && sb.hasLeft && sb.left.size() == view.height)
    {
        outVal = sb.left[size_t(WrapOrClampCoord(y, h, view.wrapY))];
        return true;
    }
    if (x >= w && sb.hasRight && sb.right.size() == view.height)
    {
        outVal = sb.right[size_t(WrapOrClampCoord(y, h, view.wrapY))];
        return true;
    }
    if (y < 0 && sb.hasTop && sb.top.size() == view.width)
    {
        outVal = sb.top[size_t(WrapOrClampCoord(x, w, view.wrapX))];
        return true;
    }
    if (y >= h && sb.hasBottom && sb.bottom.size() == view.width)
    {
        outVal = sb.bottom[size_t(WrapOrClampCoord(x, w, view.wrapX))];
        return true;
    }
    return false;
}

float SampleScalarViewWithSeam(const ScalarFieldView &view, int x, int y)
{
    const int w = int(view.width);
    const int h = int(view.height);
    if (view.seamBorders != nullptr)
    {
        if ((x < 0 || x >= w) && (y < 0 || y >= h))
        {
            return SampleSeamCornerOrClamp(view, x, y);
        }
        float borderVal = 0.0f;
        if (TrySampleSingleSeamBorder(view, x, y, borderVal))
        {
            return borderVal;
        }
    }
    const int sx = WrapOrClampCoord(x, w, view.wrapX);
    const int sy = WrapOrClampCoord(y, h, view.wrapY);
    return view.field[size_t(sy) * view.width + size_t(sx)];
}

void ComputeScharrSlopeAt(const ScalarFieldView &view, int x, int y, float &outDhDx, float &outDhDy)
{
    const float h00 = SampleScalarViewWithSeam(view, x - 1, y - 1);
    const float h10 = SampleScalarViewWithSeam(view, x, y - 1);
    const float h20 = SampleScalarViewWithSeam(view, x + 1, y - 1);
    const float h01 = SampleScalarViewWithSeam(view, x - 1, y);
    const float h21 = SampleScalarViewWithSeam(view, x + 1, y);
    const float h02 = SampleScalarViewWithSeam(view, x - 1, y + 1);
    const float h12 = SampleScalarViewWithSeam(view, x, y + 1);
    const float h22 = SampleScalarViewWithSeam(view, x + 1, y + 1);

    outDhDx =
        ((3.0f * h20 + 10.0f * h21 + 3.0f * h22) - (3.0f * h00 + 10.0f * h01 + 3.0f * h02)) /
        32.0f;
    outDhDy =
        ((3.0f * h02 + 10.0f * h12 + 3.0f * h22) - (3.0f * h00 + 10.0f * h10 + 3.0f * h20)) /
        32.0f;
}

void WriteNormalizedNormalPixel(float nx, float ny, float nz, uint8_t *dst)
{
    const float invLen = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
    const float ux = nx * invLen;
    const float uy = ny * invLen;
    const float uz = nz * invLen;
    dst[0] = uint8_t(std::clamp(std::lround(128.0f + ux * 127.0f), 0l, 255l));
    dst[1] = uint8_t(std::clamp(std::lround(128.0f + uy * 127.0f), 0l, 255l));
    dst[2] = uint8_t(std::clamp(std::lround(128.0f + uz * 127.0f), 0l, 255l));
    dst[3] = 255u;
}

void ComputeLightDirection(float lightAngleDeg, float outDir[3])
{
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float az = lightAngleDeg * kDegToRad;
    const float elev = 38.0f * kDegToRad;
    const float cosE = std::cos(elev);
    outDir[0] = std::cos(az) * cosE;
    outDir[1] = std::sin(az) * cosE;
    outDir[2] = std::sin(elev);
}

void NormalizePercentile01(std::vector<float> &vals)
{
    if (vals.empty())
    {
        return;
    }
    std::vector<float> sorted = vals;
    std::sort(sorted.begin(), sorted.end());
    const size_t idxLo = (sorted.size() - 1u) / 100u;
    const size_t idxHi = ((sorted.size() - 1u) * 99u) / 100u;
    const float lo = sorted[idxLo];
    const float hi = sorted[idxHi];
    const float span = std::max(1e-5f, hi - lo);
    for (float &v : vals)
    {
        v = std::clamp((v - lo) / span, 0.0f, 1.0f);
    }
}

struct RgbFieldView
{
    const std::vector<float> &rgb;
    uint32_t width = 0;
    uint32_t height = 0;
    bool seamless = true;
};

void SmoothRgbHorizontal(const RgbFieldView &view, std::vector<float> &dst)
{
    dst.resize(view.rgb.size());
    const int w = int(view.width);
    for (uint32_t y = 0; y < view.height; y++)
    {
        const size_t row = size_t(y) * view.width;
        for (int x = 0; x < w; x++)
        {
            const size_t iL = (row + size_t(WrapOrClampCoord(x - 1, w, view.seamless))) * 3u;
            const size_t iC = (row + size_t(x)) * 3u;
            const size_t iR = (row + size_t(WrapOrClampCoord(x + 1, w, view.seamless))) * 3u;
            for (size_t c = 0; c < 3u; c++)
            {
                dst[iC + c] =
                    0.25f * view.rgb[iL + c] + 0.5f * view.rgb[iC + c] + 0.25f * view.rgb[iR + c];
            }
        }
    }
}

void SmoothRgbVertical(const RgbFieldView &view, std::vector<float> &dst)
{
    dst.resize(view.rgb.size());
    const int h = int(view.height);
    for (int y = 0; y < h; y++)
    {
        const size_t rT = size_t(WrapOrClampCoord(y - 1, h, view.seamless)) * view.width;
        const size_t rC = size_t(y) * view.width;
        const size_t rB = size_t(WrapOrClampCoord(y + 1, h, view.seamless)) * view.width;
        for (uint32_t x = 0; x < view.width; x++)
        {
            const size_t iT = (rT + x) * 3u;
            const size_t iC = (rC + x) * 3u;
            const size_t iB = (rB + x) * 3u;
            for (size_t c = 0; c < 3u; c++)
            {
                dst[iC + c] =
                    0.25f * view.rgb[iT + c] + 0.5f * view.rgb[iC + c] + 0.25f * view.rgb[iB + c];
            }
        }
    }
}

void SmoothRgb3x3Pass(const std::vector<float> &srcRgb, uint32_t w, uint32_t h, bool seamless,
                      std::vector<float> &dstRgb)
{
    std::vector<float> horiz;
    SmoothRgbHorizontal(RgbFieldView{ srcRgb, w, h, seamless }, horiz);
    SmoothRgbVertical(RgbFieldView{ horiz, w, h, seamless }, dstRgb);
}

void BoxBlurScalarHoriz(const ScalarFieldView &view, int radius, std::vector<float> &dst)
{
    dst.resize(view.field.size());
    const int w = int(view.width);
    const float invSpan = 1.0f / float(2 * radius + 1);
    for (uint32_t y = 0; y < view.height; y++)
    {
        const float *row = view.field.data() + size_t(y) * view.width;
        float *outRow = dst.data() + size_t(y) * view.width;
        float sum = 0.0f;
        for (int k = -radius; k <= radius; k++)
        {
            sum += row[WrapOrClampCoord(k, w, view.wrapX)];
        }
        outRow[0] = sum * invSpan;
        for (int x = 1; x < w; x++)
        {
            const int xOut = WrapOrClampCoord(x - 1 - radius, w, view.wrapX);
            const int xIn = WrapOrClampCoord(x + radius, w, view.wrapX);
            sum = std::max(0.0f, sum + row[xIn] - row[xOut]);
            outRow[x] = sum * invSpan;
        }
    }
}

void BoxBlurScalarVert(const ScalarFieldView &view, int radius, std::vector<float> &dst)
{
    dst.resize(view.field.size());
    const int h = int(view.height);
    const float invSpan = 1.0f / float(2 * radius + 1);
    for (uint32_t x = 0; x < view.width; x++)
    {
        float sum = 0.0f;
        for (int k = -radius; k <= radius; k++)
        {
            sum += view.field[size_t(WrapOrClampCoord(k, h, view.wrapY)) * view.width + x];
        }
        dst[x] = sum * invSpan;
        for (int y = 1; y < h; y++)
        {
            const int yOut = WrapOrClampCoord(y - 1 - radius, h, view.wrapY);
            const int yIn = WrapOrClampCoord(y + radius, h, view.wrapY);
            sum = std::max(0.0f, sum + view.field[size_t(yIn) * view.width + x] -
                                         view.field[size_t(yOut) * view.width + x]);
            dst[size_t(y) * view.width + x] = sum * invSpan;
        }
    }
}

void BoxBlurScalarPassAxes(const std::vector<float> &src, uint32_t w, uint32_t h, int radius,
                           bool wrapX, bool wrapY, std::vector<float> &dst)
{
    std::vector<float> horiz;
    BoxBlurScalarHoriz(ScalarFieldView{ src, w, h, wrapX, wrapY }, radius, horiz);
    BoxBlurScalarVert(ScalarFieldView{ horiz, w, h, wrapX, wrapY }, radius, dst);
}

void BoxBlurScalarPass(const std::vector<float> &src, uint32_t w, uint32_t h, int radius,
                       bool seamless, std::vector<float> &dst)
{
    BoxBlurScalarPassAxes(src, w, h, radius, seamless, seamless, dst);
}

void AddDiffuseMicroDetailField(uint32_t width, uint32_t height,
                                const std::vector<uint8_t> *diffuseRgba,
                                const EditorAiNormalParams &params, std::vector<float> &field)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (diffuseRgba == nullptr || diffuseRgba->size() != pixels * 4u || !(params.microDetail > 0.0f))
    {
        return;
    }

    std::vector<float> luma(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        luma[i] = RgbLuminance01((*diffuseRgba)[i * 4u + 0u], (*diffuseRgba)[i * 4u + 1u],
                                 (*diffuseRgba)[i * 4u + 2u]);
    }

    bool wrapX = false;
    bool wrapY = false;
    ResolveEditorAiSeamlessAxes(params.seamless, params.referenceEdge, wrapX, wrapY);
    std::vector<float> blurred;
    BoxBlurScalarPassAxes(luma, width, height, 2, wrapX, wrapY, blurred);
    for (size_t i = 0; i < pixels; i++)
    {
        const float highPass = luma[i] - blurred[i];
        field[i] = std::clamp(field[i] + params.microDetail * highPass, -0.5f, 1.5f);
    }
}

void BlendRgbBuffers(const std::vector<float> &a, const std::vector<float> &b, float alpha,
                     std::vector<float> &out)
{
    out.resize(a.size());
    for (size_t i = 0; i < a.size(); i++)
    {
        out[i] = a[i] + alpha * (b[i] - a[i]);
    }
}

void ApplyPreSmoothRgb(uint32_t w, uint32_t h, const EditorAiDiffusePrepParams &params,
                       std::vector<float> &rgb)
{
    const float smooth = std::clamp(params.preSmooth, 0.0f, 1.0f);
    if (!(smooth > 1e-4f))
    {
        return;
    }
    std::vector<float> pass1;
    SmoothRgb3x3Pass(rgb, w, h, params.seamless, pass1);
    if (smooth <= 0.5f)
    {
        std::vector<float> blended;
        BlendRgbBuffers(rgb, pass1, smooth * 2.0f, blended);
        rgb = std::move(blended);
        return;
    }
    std::vector<float> pass2;
    SmoothRgb3x3Pass(pass1, w, h, params.seamless, pass2);
    BlendRgbBuffers(pass1, pass2, (smooth - 0.5f) * 2.0f, rgb);
}

void ApplyFlattenLightingRgb(uint32_t w, uint32_t h, const EditorAiDiffusePrepParams &params,
                             std::vector<float> &rgb)
{
    const float flatten = std::clamp(params.flattenLighting, 0.0f, 1.0f);
    if (!(flatten > 1e-4f))
    {
        return;
    }
    const size_t pixels = size_t(w) * size_t(h);
    std::vector<float> luma(pixels);
    double sumY = 0.0;
    for (size_t i = 0; i < pixels; i++)
    {
        const float y =
            0.2126f * rgb[i * 3u + 0u] + 0.7152f * rgb[i * 3u + 1u] + 0.0722f * rgb[i * 3u + 2u];
        luma[i] = y;
        sumY += double(y);
    }
    const float meanY = float(sumY / double(pixels));
    const int radius = std::clamp(int(std::max(w, h) / 8u), 4, 48);
    std::vector<float> tmpBlur;
    std::vector<float> blurY;
    BoxBlurScalarPass(luma, w, h, radius, params.seamless, tmpBlur);
    BoxBlurScalarPass(tmpBlur, w, h, radius, params.seamless, blurY);
    for (size_t i = 0; i < pixels; i++)
    {
        const float rawGain = (meanY + 0.08f) / (blurY[i] + 0.08f);
        const float gain = 1.0f + flatten * (std::clamp(rawGain, 0.45f, 2.2f) - 1.0f);
        rgb[i * 3u + 0u] = std::clamp(rgb[i * 3u + 0u] * gain, 0.0f, 1.0f);
        rgb[i * 3u + 1u] = std::clamp(rgb[i * 3u + 1u] * gain, 0.0f, 1.0f);
        rgb[i * 3u + 2u] = std::clamp(rgb[i * 3u + 2u] * gain, 0.0f, 1.0f);
    }
}

float SampleGridBilinear(const std::vector<float> &grid, uint32_t w, uint32_t h, float u, float v,
                         bool seamless)
{
    const float rawFx = u * float(w) - 0.5f;
    const float rawFy = v * float(h) - 0.5f;
    const int xBase = int(std::floor(rawFx));
    const int yBase = int(std::floor(rawFy));
    const float tx = rawFx - float(xBase);
    const float ty = rawFy - float(yBase);
    const int x0 = WrapOrClampCoord(xBase, int(w), seamless);
    const int x1 = WrapOrClampCoord(xBase + 1, int(w), seamless);
    const int y0 = WrapOrClampCoord(yBase, int(h), seamless);
    const int y1 = WrapOrClampCoord(yBase + 1, int(h), seamless);
    const float a = grid[size_t(y0) * w + size_t(x0)];
    const float b = grid[size_t(y0) * w + size_t(x1)];
    const float c = grid[size_t(y1) * w + size_t(x0)];
    const float d = grid[size_t(y1) * w + size_t(x1)];
    const float top = a + (b - a) * tx;
    const float bot = c + (d - c) * tx;
    return top + (bot - top) * ty;
}

void ComputeRawGlossValues(const std::vector<uint8_t> &diffuseRgba,
                           const std::vector<float> &height, uint32_t width, uint32_t heightPx,
                           std::vector<float> &outRaw)
{
    const size_t pixels = size_t(width) * size_t(heightPx);
    outRaw.resize(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        const uint8_t r = diffuseRgba[i * 4u + 0u];
        const uint8_t g = diffuseRgba[i * 4u + 1u];
        const uint8_t b = diffuseRgba[i * 4u + 2u];
        const float cmax = float(std::max({ r, g, b })) / 255.0f;
        const float cmin = float(std::min({ r, g, b })) / 255.0f;
        const float lum = (0.299f * float(r) + 0.587f * float(g) + 0.114f * float(b)) / 255.0f;
        const float sat = cmax > 1e-4f ? ((cmax - cmin) / cmax) : 0.0f;
        const float metallicCue = lum * (1.0f - 0.55f * sat);
        const float hVal = i < height.size() ? height[i] : 0.5f;
        outRaw[i] = 0.55f * metallicCue + 0.45f * hVal;
    }
}

void ComputeGlossRangeStats(const std::vector<float> &combinedRaw, float &outLo, float &outSpan,
                            float &outNormStrength)
{
    std::vector<float> sorted = combinedRaw;
    std::sort(sorted.begin(), sorted.end());
    const size_t n = sorted.size();
    outLo = sorted[((n - 1u) * 2u) / 100u];
    const float pHi = sorted[((n - 1u) * 98u) / 100u];
    outSpan = pHi - outLo;
    outNormStrength = std::clamp((outSpan - 0.03f) / 0.12f, 0.0f, 1.0f);
}

void EncodeGlossRgbaFromRaw(const std::vector<float> &raw, float pLo, float span,
                            float normStrength, std::vector<uint8_t> &outGlossRgba)
{
    const size_t pixels = raw.size();
    outGlossRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        const float absVal = std::clamp(0.25f + 0.65f * raw[i], 0.10f, 0.92f);
        const float normVal =
            0.10f + 0.82f * std::clamp((raw[i] - pLo) / std::max(span, 1e-4f), 0.0f, 1.0f);
        const uint8_t gv = FloatToByte(absVal + normStrength * (normVal - absVal));
        outGlossRgba[i * 4u + 0u] = gv;
        outGlossRgba[i * 4u + 1u] = gv;
        outGlossRgba[i * 4u + 2u] = gv;
        outGlossRgba[i * 4u + 3u] = 255u;
    }
}

void SynthesizeGlossFromDiffuseAndHeight(const std::vector<uint8_t> &diffuseRgba,
                                         const std::vector<float> &height, uint32_t width,
                                         uint32_t heightPx, std::vector<uint8_t> &outGlossRgba)
{
    const size_t pixels = size_t(width) * size_t(heightPx);
    if (pixels == 0 || diffuseRgba.size() < pixels * 4u)
    {
        outGlossRgba.clear();
        return;
    }

    std::vector<float> raw;
    ComputeRawGlossValues(diffuseRgba, height, width, heightPx, raw);
    float pLo = 0.0f;
    float span = 0.0f;
    float normStrength = 0.0f;
    ComputeGlossRangeStats(raw, pLo, span, normStrength);
    EncodeGlossRgbaFromRaw(raw, pLo, span, normStrength, outGlossRgba);
}

void BuildLocalEmissiveMap(const std::vector<uint8_t> &diffuseRgba, uint32_t width, uint32_t height,
                           std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        const uint8_t r = diffuseRgba[i * 4u + 0u];
        const uint8_t g = diffuseRgba[i * 4u + 1u];
        const uint8_t b = diffuseRgba[i * 4u + 2u];
        const float maxC = float(std::max({ r, g, b })) / 255.0f;
        const float minC = float(std::min({ r, g, b })) / 255.0f;
        const float sat = maxC > 1e-4f ? ((maxC - minC) / maxC) : 0.0f;
        const float score = maxC * (0.45f + 0.55f * sat);
        if (score < 0.72f)
        {
            outRgba[i * 4u + 0u] = 0u;
            outRgba[i * 4u + 1u] = 0u;
            outRgba[i * 4u + 2u] = 0u;
            outRgba[i * 4u + 3u] = 255u;
        }
        else
        {
            const float gain = std::min(1.0f, (score - 0.72f) / 0.28f);
            outRgba[i * 4u + 0u] = FloatToByte((float(r) / 255.0f) * gain);
            outRgba[i * 4u + 1u] = FloatToByte((float(g) / 255.0f) * gain);
            outRgba[i * 4u + 2u] = FloatToByte((float(b) / 255.0f) * gain);
            outRgba[i * 4u + 3u] = 255u;
        }
    }
}

struct DiffusionWorkerStageSpec
{
    const std::filesystem::path &workerExe;
    const std::filesystem::path &modelPath;
    const char *arch = nullptr;
    const char *prepLabel = nullptr;
    const char *postLabel = nullptr;
    const std::atomic<bool> *cancelRequested = nullptr;
};

bool RunDiffusionWorkerAndDownsample(const EditorAiInferenceRequest &req,
                                     const DiffusionWorkerStageSpec &spec,
                                     std::vector<float> &outHwc01, EditorAiInferenceResult &out)
{
    if (req.progressCb)
    {
        req.progressCb(1, spec.prepLabel);
    }
    EditorAiLotusPrep prep;
    PrepareEditorLotusInputNchw(req.diffuseRgba, req.width, req.height, req.processingRes,
                                req.seamless, prep);

    EditorAiWorkerInvokeRequest workerReq;
    workerReq.workerExecutable = spec.workerExe;
    workerReq.modelPath = spec.modelPath;
    workerReq.arch = spec.arch;
    workerReq.input = std::move(prep.tensor);
    workerReq.cancelRequested = spec.cancelRequested;
    workerReq.onProgress = req.progressCb;

    EditorAiWorkerInvokeResult workerRes;
    if (!RunEditorAiWorkerProcess(workerReq, workerRes))
    {
        out.cancelled = workerRes.cancelled;
        out.errorMessage = workerRes.errorMessage;
        return false;
    }
    out.providerLabel = workerRes.provider;

    if (req.progressCb)
    {
        req.progressCb(99, spec.postLabel);
    }
    DownsampleEditorLotusOutputNchw(workerRes.output, prep, req.width, req.height, outHwc01);
    if (outHwc01.size() != size_t(req.width) * size_t(req.height) * 3u)
    {
        out.errorMessage = std::string(spec.arch) + " GGUF output dimensions mismatch.";
        return false;
    }
    return true;
}

void ExtractPbrFusionHeightUnnormalized(const EditorAiTensorNchw &pred, const EditorAiLotusPrep &prep,
                                        uint32_t dstW, uint32_t dstH,
                                        std::vector<float> &outHeight);

bool HasAnyCardinalNeighborDiffuse(const std::array<EditorAiRefTextureBuffers, 9> &grid)
{
    return grid[kEditorAiGridLeft].HasDiffuse() || grid[kEditorAiGridRight].HasDiffuse() ||
           grid[kEditorAiGridTop].HasDiffuse() || grid[kEditorAiGridBottom].HasDiffuse();
}

uint32_t ComputeGridStripLen(const EditorAiRefTextureBuffers &buf, uint32_t targetW,
                             uint32_t targetH, bool horiz, uint32_t denom, uint32_t maxCap)
{
    if (!buf.HasDiffuse())
    {
        return 0u;
    }
    const uint32_t scaledAxis =
        horiz ? std::max(16u, uint32_t(std::lround(double(buf.diffuseWidth) * double(targetH) /
                                                   double(buf.diffuseHeight))))
              : std::max(16u, uint32_t(std::lround(double(buf.diffuseHeight) * double(targetW) /
                                                   double(buf.diffuseWidth))));
    const uint32_t targetAxis = horiz ? targetW : targetH;
    const uint32_t cap = std::min(scaledAxis, maxCap);
    return std::clamp(targetAxis / std::max(1u, denom), std::min(16u, cap), cap);
}

void MirrorFirstActiveStripToLegacyResult(EditorAiInferenceResult &out)
{
    for (const EditorAiStripOutput &s : out.refStrips)
    {
        if (!s.present)
        {
            continue;
        }
        out.referenceEdge = s.edge;
        out.refStripWidth = s.width;
        out.refStripHeight = s.height;
        out.refCropU0 = s.cropU0;
        out.refCropV0 = s.cropV0;
        out.refCropU1 = s.cropU1;
        out.refCropV1 = s.cropV1;
        out.refStripHeightField = s.heightField;
        out.refStripColorRgba = s.colorRgba;
        return;
    }
}

void CropScalarSubRect(const std::vector<float> &src, uint32_t srcW, const EditorAiSubRect &rect,
                       std::vector<float> &dst)
{
    dst.resize(size_t(rect.w) * size_t(rect.h));
    for (uint32_t y = 0u; y < rect.h; y++)
    {
        const size_t srcRow = size_t(rect.y + y) * srcW + rect.x;
        const size_t dstRow = size_t(y) * rect.w;
        std::copy_n(src.data() + srcRow, rect.w, dst.data() + dstRow);
    }
}

bool RunPbrFusionStitchedPass(const EditorAiInferenceRequest &req,
                              const std::filesystem::path &workerExe,
                              const std::filesystem::path &modelPath,
                              const std::atomic<bool> *cancelRequested,
                              EditorAiInferenceResult &out)
{
    const bool hasL = req.neighborGrid[kEditorAiGridLeft].HasDiffuse();
    const bool hasR = req.neighborGrid[kEditorAiGridRight].HasDiffuse();
    const bool hasT = req.neighborGrid[kEditorAiGridTop].HasDiffuse();
    const bool hasB = req.neighborGrid[kEditorAiGridBottom].HasDiffuse();
    const uint32_t denomX = (hasL && hasR) ? 4u : 2u;
    const uint32_t denomY = (hasT && hasB) ? 4u : 2u;
    const uint32_t cap = std::max(req.width, req.height) * 2u;

    const EditorAiGridStitchInput stitchIn{
        req.diffuseRgba,
        req.width,
        req.height,
        req.neighborGrid,
        ComputeGridStripLen(req.neighborGrid[kEditorAiGridLeft], req.width, req.height, true, denomX, cap),
        ComputeGridStripLen(req.neighborGrid[kEditorAiGridRight], req.width, req.height, true, denomX, cap),
        ComputeGridStripLen(req.neighborGrid[kEditorAiGridTop], req.width, req.height, false, denomY, cap),
        ComputeGridStripLen(req.neighborGrid[kEditorAiGridBottom], req.width, req.height, false, denomY, cap),
        false,
        false,
    };
    std::vector<uint8_t> stitchedRgba;
    EditorAiGridSeamLayout layout;
    if (!BuildEditorGridStitchedSeamRgba(stitchIn, stitchedRgba, layout))
    {
        return false;
    }

    EditorAiLotusPrep prep;
    PrepareEditorLotusInputNchw(stitchedRgba, layout.canvasW, layout.canvasH, req.processingRes,
                                false, prep);

    EditorAiWorkerInvokeRequest workerReq;
    workerReq.workerExecutable = workerExe;
    workerReq.modelPath = modelPath;
    workerReq.arch = "lotus";
    workerReq.input = std::move(prep.tensor);
    workerReq.cancelRequested = cancelRequested;
    workerReq.onProgress = req.progressCb;

    EditorAiWorkerInvokeResult workerRes;
    if (!RunEditorAiWorkerProcess(workerReq, workerRes))
    {
        out.cancelled = workerRes.cancelled;
        out.errorMessage = workerRes.errorMessage;
        return false;
    }
    out.providerLabel = workerRes.provider;

    if (req.progressCb)
    {
        req.progressCb(99, "Extracting & normalizing stitched height");
    }
    std::vector<float> fullHeight;
    ExtractPbrFusionHeightUnnormalized(workerRes.output, prep, layout.canvasW, layout.canvasH,
                                       fullHeight);
    if (fullHeight.size() != size_t(layout.canvasW) * size_t(layout.canvasH))
    {
        out.errorMessage = "PBRFusion4 GGUF height output dimensions mismatch.";
        return false;
    }

    CropScalarSubRect(fullHeight, layout.canvasW, layout.targetRect, out.rawHeight);
    std::vector<std::vector<float> *> stripFields;
    for (size_t k = 0; k < 4u; k++)
    {
        const EditorAiGridStripMeta &m = layout.cardinalStrips[k];
        if (!m.present)
        {
            continue;
        }
        EditorAiStripOutput &dst = out.refStrips[k];
        dst.present = true;
        dst.edge = m.edge;
        dst.gridCell = m.gridCell;
        dst.width = m.rect.w;
        dst.height = m.rect.h;
        dst.cropU0 = m.srcU0;
        dst.cropV0 = m.srcV0;
        dst.cropU1 = m.srcU1;
        dst.cropV1 = m.srcV1;
        CropScalarSubRect(fullHeight, layout.canvasW, m.rect, dst.heightField);
        stripFields.push_back(&dst.heightField);
    }
    if (req.seamless)
    {
        bool wrapX = false;
        bool wrapY = false;
        ResolveEditorAiSeamlessAxesMask(req.seamless, layout.activeCardinalMask, wrapX, wrapY);
        HealEditorHeightPeriodicSeamsAxes(out.rawHeight, req.width, req.height, wrapX, wrapY);
    }
    NormalizeEditorHeightGroupPercentile01(out.rawHeight, stripFields);
    out.activeCardinalMask = layout.activeCardinalMask;
    MirrorFirstActiveStripToLegacyResult(out);
    return out.rawHeight.size() == size_t(req.width) * size_t(req.height);
}

bool RunPbrFusionPredictionPipeline(const EditorAiInferenceRequest &req,
                                    const std::filesystem::path &workerExe,
                                    const std::filesystem::path &modelPath,
                                    const std::atomic<bool> *cancelRequested,
                                    EditorAiInferenceResult &out)
{
    if (req.progressCb)
    {
        req.progressCb(1, "Preparing PBRFusion4 input");
    }
    if (HasAnyCardinalNeighborDiffuse(req.neighborGrid))
    {
        return RunPbrFusionStitchedPass(req, workerExe, modelPath, cancelRequested, out);
    }

    EditorAiLotusPrep prep;
    PrepareEditorLotusInputNchw(req.diffuseRgba, req.width, req.height, req.processingRes, false,
                                prep);

    EditorAiWorkerInvokeRequest workerReq;
    workerReq.workerExecutable = workerExe;
    workerReq.modelPath = modelPath;
    workerReq.arch = "lotus";
    workerReq.input = std::move(prep.tensor);
    workerReq.cancelRequested = cancelRequested;
    workerReq.onProgress = req.progressCb;

    EditorAiWorkerInvokeResult workerRes;
    if (!RunEditorAiWorkerProcess(workerReq, workerRes))
    {
        out.cancelled = workerRes.cancelled;
        out.errorMessage = workerRes.errorMessage;
        return false;
    }
    out.providerLabel = workerRes.provider;

    if (req.progressCb)
    {
        req.progressCb(99, "Extracting & normalizing height");
    }
    ExtractEditorPbrFusionHeight(workerRes.output, prep, req.width, req.height, out.rawHeight,
                                 req.seamless);
    if (out.rawHeight.size() != size_t(req.width) * size_t(req.height))
    {
        out.errorMessage = "PBRFusion4 GGUF height output dimensions mismatch.";
        return false;
    }
    return true;
}

bool RunDelightPredictionPipeline(const EditorAiInferenceRequest &req,
                                  const std::filesystem::path &workerExe,
                                  const std::filesystem::path &modelPath,
                                  const std::atomic<bool> *cancelRequested,
                                  EditorAiInferenceResult &out)
{
    std::vector<float> hwc01;
    const DiffusionWorkerStageSpec spec{ workerExe,
                                         modelPath,
                                         "delight",
                                         "Preparing StableDelight input",
                                         "Finalizing de-lit diffuse",
                                         cancelRequested };
    if (!RunDiffusionWorkerAndDownsample(req, spec, hwc01, out))
    {
        return false;
    }
    const size_t pixels = size_t(req.width) * size_t(req.height);
    out.rawColorRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        out.rawColorRgba[i * 4u + 0u] = FloatToByte(hwc01[i * 3u + 0u]);
        out.rawColorRgba[i * 4u + 1u] = FloatToByte(hwc01[i * 3u + 1u]);
        out.rawColorRgba[i * 4u + 2u] = FloatToByte(hwc01[i * 3u + 2u]);
        out.rawColorRgba[i * 4u + 3u] = req.diffuseRgba[i * 4u + 3u];
    }
    return true;
}

void ExtractRgbaRgbNchw(const std::vector<uint8_t> &rgba, uint32_t width, uint32_t height,
                        EditorAiTensorNchw &outRgb, bool &outAllOpaque)
{
    const size_t pixels = size_t(width) * size_t(height);
    outRgb.channels = 3u;
    outRgb.width = width;
    outRgb.height = height;
    outRgb.data.resize(pixels * 3u);
    outAllOpaque = true;
    for (size_t i = 0; i < pixels; i++)
    {
        outRgb.data[0u * pixels + i] = float(rgba[i * 4u + 0u]) / 255.0f;
        outRgb.data[1u * pixels + i] = float(rgba[i * 4u + 1u]) / 255.0f;
        outRgb.data[2u * pixels + i] = float(rgba[i * 4u + 2u]) / 255.0f;
        if (rgba[i * 4u + 3u] != 255u)
        {
            outAllOpaque = false;
        }
    }
}

void ConvertRealPlksrNchwToRgba8(const EditorAiTensorNchw &tensor, uint32_t outW, uint32_t outH,
                                 std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(outW) * size_t(outH);
    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        outRgba[i * 4u + 0u] = FloatToByte(tensor.data[0u * pixels + i]);
        outRgba[i * 4u + 1u] = FloatToByte(tensor.data[1u * pixels + i]);
        outRgba[i * 4u + 2u] = FloatToByte(tensor.data[2u * pixels + i]);
        outRgba[i * 4u + 3u] = 255u;
    }
}

void ApplySourceAlphaToUpscaledRgba(const std::vector<uint8_t> &srcRgba, uint32_t srcW,
                                    uint32_t srcH, bool seamless, uint32_t outW, uint32_t outH,
                                    std::vector<uint8_t> &outRgba)
{
    for (uint32_t y = 0; y < outH; y++)
    {
        const float v = (float(y) + 0.5f) / float(outH);
        for (uint32_t x = 0; x < outW; x++)
        {
            const float u = (float(x) + 0.5f) / float(outW);
            float sample[4] = {};
            SampleRgbaBilinearWrapped(srcRgba.data(), srcW, srcH, u, v, seamless, sample);
            outRgba[(size_t(y) * outW + x) * 4u + 3u] =
                uint8_t(std::clamp(std::lround(sample[3]), 0l, 255l));
        }
    }
}

bool RunRealPlksrUpscalePipeline(const EditorAiInferenceRequest &req,
                                 const std::filesystem::path &workerExe,
                                 const std::filesystem::path &modelPath,
                                 const std::atomic<bool> *cancelRequested,
                                 EditorAiInferenceResult &out)
{
    if (req.progressCb)
    {
        req.progressCb(1, "Preparing RealPLKSR input");
    }

    const std::vector<uint8_t> *srcRgbaPtr = &req.diffuseRgba;
    uint32_t inW = req.width;
    uint32_t inH = req.height;
    std::vector<uint8_t> stitchedRgba;
    EditorAiGridSeamLayout layout;
    bool useStitched = false;
    if (HasAnyCardinalNeighborDiffuse(req.neighborGrid))
    {
        const EditorAiGridStitchInput stitchIn{
            req.diffuseRgba,
            req.width,
            req.height,
            req.neighborGrid,
            ComputeGridStripLen(req.neighborGrid[kEditorAiGridLeft], req.width, req.height, true, 4u, 64u),
            ComputeGridStripLen(req.neighborGrid[kEditorAiGridRight], req.width, req.height, true, 4u, 64u),
            ComputeGridStripLen(req.neighborGrid[kEditorAiGridTop], req.width, req.height, false, 4u, 64u),
            ComputeGridStripLen(req.neighborGrid[kEditorAiGridBottom], req.width, req.height, false, 4u, 64u),
            false,
            false,
        };
        if (BuildEditorGridStitchedSeamRgba(stitchIn, stitchedRgba, layout))
        {
            srcRgbaPtr = &stitchedRgba;
            inW = layout.canvasW;
            inH = layout.canvasH;
            useStitched = true;
        }
    }

    EditorAiWorkerInvokeRequest workerReq;
    workerReq.workerExecutable = workerExe;
    workerReq.modelPath = modelPath;
    workerReq.arch = "realplksr";
    workerReq.clampEdge = !req.seamless || useStitched;
    bool allOpaque = true;
    ExtractRgbaRgbNchw(*srcRgbaPtr, inW, inH, workerReq.input, allOpaque);
    workerReq.cancelRequested = cancelRequested;
    workerReq.onProgress = req.progressCb;

    EditorAiWorkerInvokeResult workerRes;
    if (!RunEditorAiWorkerProcess(workerReq, workerRes))
    {
        out.cancelled = workerRes.cancelled;
        out.errorMessage = workerRes.errorMessage;
        return false;
    }
    out.providerLabel = workerRes.provider;

    const uint32_t rawOutW = inW * 4u;
    const uint32_t rawOutH = inH * 4u;
    const size_t rawOutPixels = size_t(rawOutW) * size_t(rawOutH);
    if (workerRes.output.channels != 3u || workerRes.output.width != rawOutW ||
        workerRes.output.height != rawOutH || workerRes.output.data.size() != rawOutPixels * 3u)
    {
        out.errorMessage = "RealPLKSR GGUF output dimensions mismatch.";
        return false;
    }

    if (req.progressCb)
    {
        req.progressCb(99, "Finalizing upscaled diffuse");
    }
    const uint32_t outW = req.width * 4u;
    const uint32_t outH = req.height * 4u;
    out.outputWidth = outW;
    out.outputHeight = outH;
    if (useStitched)
    {
        std::vector<uint8_t> fullRgba;
        ConvertRealPlksrNchwToRgba8(workerRes.output, rawOutW, rawOutH, fullRgba);
        CropEditorRgbaSubRect(
            fullRgba, rawOutW, rawOutH,
            { layout.targetRect.x * 4u, layout.targetRect.y * 4u, outW, outH }, out.rawColorRgba);
    }
    else
    {
        ConvertRealPlksrNchwToRgba8(workerRes.output, outW, outH, out.rawColorRgba);
    }
    if (!allOpaque)
    {
        ApplySourceAlphaToUpscaledRgba(req.diffuseRgba, req.width, req.height, req.seamless, outW,
                                       outH, out.rawColorRgba);
    }
    return true;
}

const EditorAiInferenceRequest &SelectPreparedAiRequest(const EditorAiInferenceRequest &req,
                                                        EditorAiInferenceRequest &storage)
{
    if (!(req.flattenLighting > 1e-4f) && !(req.preSmooth > 1e-4f))
    {
        return req;
    }
    storage = req;
    storage.diffuseRgba.clear();
    const EditorAiDiffusePrepParams prepParams{
        req.flattenLighting,
        req.preSmooth,
        req.seamless,
    };
    PreprocessEditorAiDiffuse(req.diffuseRgba, req.width, req.height, prepParams,
                              storage.diffuseRgba);
    return storage;
}

} // namespace

std::filesystem::path DefaultEditorAiLocalConfigPath()
{
#if defined(_WIN32)
    std::string base = GetEnvString("APPDATA");
    if (base.empty())
    {
        base = GetEnvString("USERPROFILE");
    }
    if (base.empty())
    {
        base = ".";
    }
    return std::filesystem::path(base) / "QuakeRay" / "ai_local.json";
#else
    std::string xdg = GetEnvString("XDG_CONFIG_HOME");
    if (!xdg.empty())
    {
        return std::filesystem::path(xdg) / "quakeray" / "ai_local.json";
    }
    std::string home = GetEnvString("HOME");
    if (home.empty())
    {
        home = ".";
    }
    return std::filesystem::path(home) / ".config" / "quakeray" / "ai_local.json";
#endif
}

std::filesystem::path DefaultEditorAiModelsDir()
{
    return UserAiCacheBaseDir() / "models";
}

void AppendEscapedEditorJsonString(std::string &out, std::string_view text)
{
    static constexpr char kHex[] = "0123456789abcdef";
    out.push_back('"');
    for (char ch : text)
    {
        const unsigned char byte = static_cast<unsigned char>(ch);
        switch (ch)
        {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (byte < 0x20u)
            {
                out += "\\u00";
                out.push_back(kHex[(byte >> 4u) & 0x0Fu]);
                out.push_back(kHex[byte & 0x0Fu]);
            }
            else
            {
                out.push_back(ch);
            }
            break;
        }
    }
    out.push_back('"');
}

void NormalizeEditorHeightPercentile01(std::vector<float> &vals)
{
    NormalizePercentile01(vals);
}

void NormalizeEditorHeightPairPercentile01(std::vector<float> &primary,
                                           std::vector<float> &secondary)
{
    if (secondary.empty())
    {
        NormalizePercentile01(primary);
        return;
    }
    std::vector<std::vector<float> *> strips = { &secondary };
    NormalizeEditorHeightGroupPercentile01(primary, strips);
}

void NormalizeEditorHeightGroupPercentile01(std::vector<float> &primary,
                                            std::vector<std::vector<float> *> &strips)
{
    size_t total = primary.size();
    for (const std::vector<float> *s : strips)
    {
        if (s != nullptr)
        {
            total += s->size();
        }
    }
    if (total == 0u)
    {
        return;
    }
    std::vector<float> combined;
    combined.reserve(total);
    combined.insert(combined.end(), primary.begin(), primary.end());
    for (const std::vector<float> *s : strips)
    {
        if (s != nullptr && !s->empty())
        {
            combined.insert(combined.end(), s->begin(), s->end());
        }
    }
    std::sort(combined.begin(), combined.end());
    const size_t idxLo = (combined.size() - 1u) / 100u;
    const size_t idxHi = ((combined.size() - 1u) * 99u) / 100u;
    const float lo = combined[idxLo];
    const float span = std::max(1e-5f, combined[idxHi] - lo);
    for (float &v : primary)
    {
        v = std::clamp((v - lo) / span, 0.0f, 1.0f);
    }
    for (std::vector<float> *s : strips)
    {
        if (s == nullptr)
        {
            continue;
        }
        for (float &v : *s)
        {
            v = std::clamp((v - lo) / span, 0.0f, 1.0f);
        }
    }
}

const char *EditorAiReferenceEdgeId(EditorAiReferenceEdge edge)
{
    switch (edge)
    {
    case EditorAiReferenceEdge::Left:
        return "left";
    case EditorAiReferenceEdge::Right:
        return "right";
    case EditorAiReferenceEdge::Top:
        return "top";
    case EditorAiReferenceEdge::Bottom:
        return "bottom";
    case EditorAiReferenceEdge::None:
    default:
        return "none";
    }
}

const char *EditorAiReferenceEdgeLabel(EditorAiReferenceEdge edge)
{
    switch (edge)
    {
    case EditorAiReferenceEdge::Left:
        return "Ref on Left";
    case EditorAiReferenceEdge::Right:
        return "Ref on Right";
    case EditorAiReferenceEdge::Top:
        return "Ref on Top";
    case EditorAiReferenceEdge::Bottom:
        return "Ref on Bottom";
    case EditorAiReferenceEdge::None:
    default:
        return "Style Only";
    }
}

EditorAiReferenceEdge ParseEditorAiReferenceEdge(std::string_view text)
{
    const std::string low = LowerAscii(TrimWhitespace(text));
    if (low == "left")
        return EditorAiReferenceEdge::Left;
    if (low == "right")
        return EditorAiReferenceEdge::Right;
    if (low == "top")
        return EditorAiReferenceEdge::Top;
    if (low == "bottom")
        return EditorAiReferenceEdge::Bottom;
    return EditorAiReferenceEdge::None;
}

void ResolveEditorAiSeamlessAxes(bool seamless, EditorAiReferenceEdge edge, bool &outWrapX,
                                 bool &outWrapY)
{
    outWrapX = seamless && (edge != EditorAiReferenceEdge::Left &&
                            edge != EditorAiReferenceEdge::Right);
    outWrapY = seamless && (edge != EditorAiReferenceEdge::Top &&
                            edge != EditorAiReferenceEdge::Bottom);
}

void ResolveEditorAiSeamlessAxesMask(bool seamless, uint8_t cardinalMask, bool &outWrapX,
                                     bool &outWrapY)
{
    outWrapX =
        seamless && ((cardinalMask & (kEditorAiCardinalLeft | kEditorAiCardinalRight)) == 0u);
    outWrapY =
        seamless && ((cardinalMask & (kEditorAiCardinalTop | kEditorAiCardinalBottom)) == 0u);
}

int EditorAiNumpadDigitForCell(int cell)
{
    static constexpr int kDigits[9] = { 7, 8, 9, 4, 5, 6, 1, 2, 3 };
    return (cell >= 0 && cell < 9) ? kDigits[size_t(cell)] : 0;
}

const char *EditorAiCellShortLabel(int cell)
{
    static constexpr const char *kLabels[9] = {
        "7 TL", "8 T", "9 TR", "4 L", "5", "6 R", "1 BL", "2 B", "3 BR",
    };
    return (cell >= 0 && cell < 9) ? kLabels[size_t(cell)] : "";
}

EditorAiReferenceEdge EditorAiCardinalEdgeForCell(int cell)
{
    switch (cell)
    {
    case kEditorAiGridLeft:
        return EditorAiReferenceEdge::Left;
    case kEditorAiGridRight:
        return EditorAiReferenceEdge::Right;
    case kEditorAiGridTop:
        return EditorAiReferenceEdge::Top;
    case kEditorAiGridBottom:
        return EditorAiReferenceEdge::Bottom;
    default:
        return EditorAiReferenceEdge::None;
    }
}

int EditorAiGridCellForCardinalEdge(EditorAiReferenceEdge edge)
{
    switch (edge)
    {
    case EditorAiReferenceEdge::Left:
        return kEditorAiGridLeft;
    case EditorAiReferenceEdge::Right:
        return kEditorAiGridRight;
    case EditorAiReferenceEdge::Top:
        return kEditorAiGridTop;
    case EditorAiReferenceEdge::Bottom:
        return kEditorAiGridBottom;
    case EditorAiReferenceEdge::None:
    default:
        return -1;
    }
}

int EditorAiCardinalIndexForEdge(EditorAiReferenceEdge edge)
{
    switch (edge)
    {
    case EditorAiReferenceEdge::Left:
        return 0;
    case EditorAiReferenceEdge::Right:
        return 1;
    case EditorAiReferenceEdge::Top:
        return 2;
    case EditorAiReferenceEdge::Bottom:
        return 3;
    case EditorAiReferenceEdge::None:
    default:
        return -1;
    }
}

void PopulateEditorAiLegacyRefIntoGrid(EditorAiInferenceRequest &req)
{
    for (int cell = 0; cell < 9; cell++)
    {
        if (cell != kEditorAiGridCenter && req.neighborGrid[size_t(cell)].HasDiffuse())
        {
            return;
        }
    }
    const size_t expDiffuse = size_t(req.refDiffuseWidth) * size_t(req.refDiffuseHeight) * 4u;
    if (req.refDiffuseWidth == 0u || req.refDiffuseHeight == 0u ||
        req.refDiffuseRgba.size() != expDiffuse)
    {
        return;
    }
    EditorAiRefTextureBuffers buf;
    buf.diffuseWidth = req.refDiffuseWidth;
    buf.diffuseHeight = req.refDiffuseHeight;
    buf.diffuseRgba = req.refDiffuseRgba;
    if (req.refHeightWidth > 0u && req.refHeightHeight > 0u &&
        req.refHeightRgba.size() == size_t(req.refHeightWidth) * size_t(req.refHeightHeight) * 4u)
    {
        buf.heightWidth = req.refHeightWidth;
        buf.heightHeight = req.refHeightHeight;
        buf.heightRgba = req.refHeightRgba;
    }
    if (req.refGlossWidth > 0u && req.refGlossHeight > 0u &&
        req.refGlossRgba.size() == size_t(req.refGlossWidth) * size_t(req.refGlossHeight) * 4u)
    {
        buf.glossWidth = req.refGlossWidth;
        buf.glossHeight = req.refGlossHeight;
        buf.glossRgba = req.refGlossRgba;
    }
    const int dstCell = EditorAiGridCellForCardinalEdge(req.referenceEdge);
    if (dstCell >= 0)
    {
        req.neighborGrid[size_t(dstCell)] = std::move(buf);
    }
    else if (req.styleRefs.empty())
    {
        req.styleRefs.push_back(std::move(buf));
    }
}

namespace
{
void SampleRgbaForSeam(const uint8_t *src, uint32_t srcW, uint32_t srcH, float u, float v,
                       bool nearest, float out[4])
{
    if (nearest)
    {
        const uint32_t sx = std::min(srcW - 1u, uint32_t(std::max(0.0f, u * float(srcW))));
        const uint32_t sy = std::min(srcH - 1u, uint32_t(std::max(0.0f, v * float(srcH))));
        const uint8_t *p = src + (size_t(sy) * srcW + sx) * 4u;
        for (int c = 0; c < 4; c++)
        {
            out[c] = float(p[c]);
        }
        return;
    }
    SampleRgbaBilinear(src, srcW, srcH, u, v, out);
}

EditorAiSeamCanvasLayout ComputeSeamCanvasLayout(const EditorAiSeamStitchInput &in)
{
    EditorAiSeamCanvasLayout l;
    l.edge = in.edge;
    l.targetW = in.targetW;
    l.targetH = in.targetH;
    const bool horiz =
        (in.edge == EditorAiReferenceEdge::Left || in.edge == EditorAiReferenceEdge::Right);
    if (horiz)
    {
        const uint32_t scaledW = std::max(
            16u, uint32_t(std::lround(double(in.refW) * double(in.targetH) / double(in.refH))));
        const uint32_t strip = std::clamp(
            in.stripPx > 0u ? in.stripPx : std::max(16u, in.targetW / 2u), 1u, scaledW);
        l.canvasW = in.targetW + strip;
        l.canvasH = in.targetH;
        l.refW = strip;
        l.refH = in.targetH;
        l.refX = (in.edge == EditorAiReferenceEdge::Left) ? 0u : in.targetW;
        l.targetX = (in.edge == EditorAiReferenceEdge::Left) ? strip : 0u;
        l.refU0 = (in.edge == EditorAiReferenceEdge::Left) ? (1.0f - float(strip) / float(scaledW)) : 0.0f;
        l.refU1 = (in.edge == EditorAiReferenceEdge::Left) ? 1.0f : (float(strip) / float(scaledW));
        return l;
    }
    const uint32_t scaledH = std::max(
        16u, uint32_t(std::lround(double(in.refH) * double(in.targetW) / double(in.refW))));
    const uint32_t strip =
        std::clamp(in.stripPx > 0u ? in.stripPx : std::max(16u, in.targetH / 2u), 1u, scaledH);
    l.canvasW = in.targetW;
    l.canvasH = in.targetH + strip;
    l.refW = in.targetW;
    l.refH = strip;
    l.refY = (in.edge == EditorAiReferenceEdge::Top) ? 0u : in.targetH;
    l.targetY = (in.edge == EditorAiReferenceEdge::Top) ? strip : 0u;
    l.refV0 = (in.edge == EditorAiReferenceEdge::Top) ? (1.0f - float(strip) / float(scaledH)) : 0.0f;
    l.refV1 = (in.edge == EditorAiReferenceEdge::Top) ? 1.0f : (float(strip) / float(scaledH));
    return l;
}

void ComputeFieldMeanAndStd(const std::vector<float> &vals, float &outMean, float &outStd)
{
    double sum = 0.0;
    for (float v : vals)
    {
        sum += double(v);
    }
    const double mean = sum / double(vals.size());
    double varSum = 0.0;
    for (float v : vals)
    {
        const double d = double(v) - mean;
        varSum += d * d;
    }
    outMean = float(mean);
    outStd = float(std::sqrt(varSum / double(vals.size())));
}

float ComputeSeamBandResidual(const std::vector<float> &predField, const std::vector<float> &refField,
                              uint32_t width, uint32_t height, EditorAiReferenceEdge seamEdge,
                              float gain, float bias)
{
    uint32_t x0 = 0u;
    uint32_t x1 = width;
    uint32_t y0 = 0u;
    uint32_t y1 = height;
    if (seamEdge == EditorAiReferenceEdge::Left)
        x0 = (width > 2u) ? (width - 2u) : 0u;
    else if (seamEdge == EditorAiReferenceEdge::Right)
        x1 = std::min(width, 2u);
    else if (seamEdge == EditorAiReferenceEdge::Top)
        y0 = (height > 2u) ? (height - 2u) : 0u;
    else if (seamEdge == EditorAiReferenceEdge::Bottom)
        y1 = std::min(height, 2u);

    double sumDiff = 0.0;
    uint64_t count = 0u;
    for (uint32_t y = y0; y < y1; y++)
    {
        for (uint32_t x = x0; x < x1; x++)
        {
            const size_t idx = size_t(y) * width + x;
            sumDiff += double(refField[idx]) - (double(gain) * double(predField[idx]) + double(bias));
            count++;
        }
    }
    return count > 0u ? float(sumDiff / double(count)) : 0.0f;
}
void BlitUvSubRectToCanvas(const std::vector<uint8_t> &srcRgba, uint32_t srcW, uint32_t srcH,
                           const EditorAiSubRect &dstRect, const float uv[4], bool nearest,
                           uint32_t canvasW, std::vector<uint8_t> &outCanvas)
{
    for (uint32_t ly = 0u; ly < dstRect.h; ly++)
    {
        const float v = uv[1] + (float(ly) + 0.5f) / float(dstRect.h) * (uv[3] - uv[1]);
        for (uint32_t lx = 0u; lx < dstRect.w; lx++)
        {
            const float u = uv[0] + (float(lx) + 0.5f) / float(dstRect.w) * (uv[2] - uv[0]);
            float sample[4] = {};
            SampleRgbaForSeam(srcRgba.data(), srcW, srcH, u, v, nearest, sample);
            uint8_t *dst = outCanvas.data() +
                           (size_t(dstRect.y + ly) * canvasW + dstRect.x + lx) * 4u;
            for (int c = 0; c < 4; c++)
            {
                dst[c] = uint8_t(std::clamp(std::lround(sample[c]), 0l, 255l));
            }
        }
    }
}

struct GridCornerPatchSpec
{
    int cornerCell = 0;
    EditorAiSubRect rect{};
    int horizCardinalIdx = 0;
    int vertCardinalIdx = 0;
    bool isLeft = true;
    bool isTop = true;
    uint32_t anchorX = 0;
    uint32_t anchorY = 0;
};

void FillGridCornerPatch(const EditorAiGridStitchInput &in, const EditorAiGridSeamLayout &layout,
                         const GridCornerPatchSpec &cSpec, std::vector<uint8_t> &outCanvas)
{
    if (cSpec.rect.w == 0u || cSpec.rect.h == 0u)
    {
        return;
    }
    const EditorAiRefTextureBuffers &cornerBuf = in.neighborGrid[size_t(cSpec.cornerCell)];
    if (cornerBuf.HasDiffuse())
    {
        const EditorAiGridStripMeta &hStrip = layout.cardinalStrips[size_t(cSpec.horizCardinalIdx)];
        const EditorAiGridStripMeta &vStrip = layout.cardinalStrips[size_t(cSpec.vertCardinalIdx)];
        const float uv[4] = { hStrip.srcU0, vStrip.srcV0, hStrip.srcU1, vStrip.srcV1 };
        BlitUvSubRectToCanvas(cornerBuf.diffuseRgba, cornerBuf.diffuseWidth,
                              cornerBuf.diffuseHeight, cSpec.rect, uv, in.nearestNeighbor,
                              layout.canvasW, outCanvas);
        return;
    }
    for (uint32_t ly = 0u; ly < cSpec.rect.h; ly++)
    {
        const uint32_t py = cSpec.rect.y + ly;
        const uint32_t dy = cSpec.isTop ? (cSpec.rect.h - ly) : (ly + 1u);
        const float wV = 1.0f / float(std::max(1u, dy));
        for (uint32_t lx = 0u; lx < cSpec.rect.w; lx++)
        {
            const uint32_t px = cSpec.rect.x + lx;
            const uint32_t dx = cSpec.isLeft ? (cSpec.rect.w - lx) : (lx + 1u);
            const float wH = 1.0f / float(std::max(1u, dx));
            const float invW = 1.0f / (wV + wH);
            const uint8_t *pV =
                outCanvas.data() + (size_t(cSpec.anchorY) * layout.canvasW + px) * 4u;
            const uint8_t *pH =
                outCanvas.data() + (size_t(py) * layout.canvasW + cSpec.anchorX) * 4u;
            uint8_t *dst = outCanvas.data() + (size_t(py) * layout.canvasW + px) * 4u;
            for (int c = 0; c < 4; c++)
            {
                const float val = (float(pV[c]) * wV + float(pH[c]) * wH) * invW;
                dst[c] = uint8_t(std::clamp(std::lround(val), 0l, 255l));
            }
        }
    }
}

void FillDarkCheckerSubRect(uint32_t canvasW, const EditorAiSubRect &rect, bool missingMapTint,
                            std::vector<uint8_t> &outCanvas)
{
    const uint8_t c0 = missingMapTint ? 38u : 24u;
    const uint8_t c1 = missingMapTint ? 52u : 34u;
    for (uint32_t ly = 0u; ly < rect.h; ly++)
    {
        for (uint32_t lx = 0u; lx < rect.w; lx++)
        {
            const bool alt = (((lx / 16u) + (ly / 16u)) & 1u) != 0u;
            const uint8_t v = alt ? c1 : c0;
            uint8_t *dst =
                outCanvas.data() + (size_t(rect.y + ly) * canvasW + rect.x + lx) * 4u;
            dst[0] = v;
            dst[1] = v;
            dst[2] = uint8_t(v + (missingMapTint ? 8u : 4u));
            dst[3] = 255u;
        }
    }
}

const std::vector<uint8_t> *SelectNeighborMapForPreview(const EditorAiRefTextureBuffers &nb,
                                                        EditorAiMapKind kind, uint32_t &outW,
                                                        uint32_t &outH)
{
    outW = 0u;
    outH = 0u;
    if (kind == EditorAiMapKind::Height && nb.HasHeight())
    {
        outW = nb.heightWidth;
        outH = nb.heightHeight;
        return &nb.heightRgba;
    }
    if (kind == EditorAiMapKind::Normals && nb.HasNormal())
    {
        outW = nb.normalWidth;
        outH = nb.normalHeight;
        return &nb.normalRgba;
    }
    if (kind == EditorAiMapKind::Gloss && nb.HasGloss())
    {
        outW = nb.glossWidth;
        outH = nb.glossHeight;
        return &nb.glossRgba;
    }
    if ((kind == EditorAiMapKind::Upscale || kind == EditorAiMapKind::Delight ||
         kind == EditorAiMapKind::Emissive) &&
        nb.HasDiffuse())
    {
        outW = nb.diffuseWidth;
        outH = nb.diffuseHeight;
        return &nb.diffuseRgba;
    }
    return nullptr;
}

void Draw3x3OuterMarginTicks(uint32_t canvasW, uint32_t canvasH, const EditorAiSubRect &center,
                             std::vector<uint8_t> &rgba)
{
    auto setTick = [&](uint32_t x, uint32_t y) {
        if (x >= canvasW || y >= canvasH)
            return;
        uint8_t *p = rgba.data() + (size_t(y) * canvasW + x) * 4u;
        p[0] = 235u;
        p[1] = 195u;
        p[2] = 95u;
        p[3] = 255u;
    };
    const uint32_t tickLen = std::min(6u, std::min(canvasW, canvasH));
    for (uint32_t d = 0u; d < tickLen; d++)
    {
        if (center.x > 0u)
        {
            setTick(center.x, d);
            setTick(center.x, canvasH - 1u - d);
        }
        if (center.x + center.w < canvasW)
        {
            setTick(center.x + center.w - 1u, d);
            setTick(center.x + center.w - 1u, canvasH - 1u - d);
        }
        if (center.y > 0u)
        {
            setTick(d, center.y);
            setTick(canvasW - 1u - d, center.y);
        }
        if (center.y + center.h < canvasH)
        {
            setTick(d, center.y + center.h - 1u);
            setTick(canvasW - 1u - d, center.y + center.h - 1u);
        }
    }
}
} // namespace

bool BuildEditorStitchedSeamRgba(const EditorAiSeamStitchInput &in, std::vector<uint8_t> &outRgba,
                                 EditorAiSeamCanvasLayout &outLayout)
{
    outRgba.clear();
    outLayout = EditorAiSeamCanvasLayout{};
    if (in.edge == EditorAiReferenceEdge::None || in.targetW == 0u || in.targetH == 0u ||
        in.refW == 0u || in.refH == 0u ||
        in.targetRgba.size() != size_t(in.targetW) * size_t(in.targetH) * 4u ||
        in.refRgba.size() != size_t(in.refW) * size_t(in.refH) * 4u)
    {
        return false;
    }

    outLayout = ComputeSeamCanvasLayout(in);
    outRgba.assign(size_t(outLayout.canvasW) * size_t(outLayout.canvasH) * 4u, 255u);

    for (uint32_t y = 0u; y < in.targetH; y++)
    {
        const uint8_t *srcRow = in.targetRgba.data() + size_t(y) * in.targetW * 4u;
        uint8_t *dstRow =
            outRgba.data() + (size_t(outLayout.targetY + y) * outLayout.canvasW + outLayout.targetX) * 4u;
        std::memcpy(dstRow, srcRow, size_t(in.targetW) * 4u);
    }

    for (uint32_t ly = 0u; ly < outLayout.refH; ly++)
    {
        const float v =
            outLayout.refV0 + (float(ly) + 0.5f) / float(outLayout.refH) * (outLayout.refV1 - outLayout.refV0);
        for (uint32_t lx = 0u; lx < outLayout.refW; lx++)
        {
            const float u =
                outLayout.refU0 + (float(lx) + 0.5f) / float(outLayout.refW) * (outLayout.refU1 - outLayout.refU0);
            float sample[4] = {};
            SampleRgbaForSeam(in.refRgba.data(), in.refW, in.refH, u, v, in.nearestNeighbor, sample);
            uint8_t *dst =
                outRgba.data() +
                (size_t(outLayout.refY + ly) * outLayout.canvasW + outLayout.refX + lx) * 4u;
            for (int c = 0; c < 4; c++)
            {
                dst[c] = uint8_t(std::clamp(std::lround(sample[c]), 0l, 255l));
            }
        }
    }
    return true;
}

namespace
{
bool ResolveGridStitchedLayout(const EditorAiGridStitchInput &in, EditorAiGridSeamLayout &outLayout)
{
    static constexpr int kCardCells[4] = { kEditorAiGridLeft, kEditorAiGridRight,
                                           kEditorAiGridTop, kEditorAiGridBottom };
    static constexpr EditorAiReferenceEdge kCardEdges[4] = {
        EditorAiReferenceEdge::Left, EditorAiReferenceEdge::Right,
        EditorAiReferenceEdge::Top, EditorAiReferenceEdge::Bottom
    };
    static constexpr uint8_t kCardBits[4] = { kEditorAiCardinalLeft, kEditorAiCardinalRight,
                                              kEditorAiCardinalTop, kEditorAiCardinalBottom };
    const uint32_t reqStrips[4] = { in.stripL, in.stripR, in.stripT, in.stripB };
    uint32_t strips[4] = {};

    for (size_t k = 0; k < 4u; k++)
    {
        const EditorAiRefTextureBuffers &buf = in.neighborGrid[size_t(kCardCells[k])];
        if (reqStrips[k] == 0u || !buf.HasDiffuse())
        {
            continue;
        }
        const bool horiz = (k < 2u);
        const uint32_t scaledMax =
            horiz ? std::max(16u, uint32_t(std::lround(double(buf.diffuseWidth) * double(in.targetH) /
                                                       double(buf.diffuseHeight))))
                  : std::max(16u, uint32_t(std::lround(double(buf.diffuseHeight) * double(in.targetW) /
                                                       double(buf.diffuseWidth))));
        const uint32_t sLen = std::clamp(reqStrips[k], 1u, scaledMax);
        strips[k] = sLen;
        EditorAiGridStripMeta &m = outLayout.cardinalStrips[k];
        m.present = true;
        m.edge = kCardEdges[k];
        m.gridCell = kCardCells[k];
        const float frac = float(sLen) / float(scaledMax);
        if (k == 0u)
        {
            m.srcU0 = 1.0f - frac;
            m.srcU1 = 1.0f;
        }
        else if (k == 1u)
        {
            m.srcU0 = 0.0f;
            m.srcU1 = frac;
        }
        else if (k == 2u)
        {
            m.srcV0 = 1.0f - frac;
            m.srcV1 = 1.0f;
        }
        else
        {
            m.srcV0 = 0.0f;
            m.srcV1 = frac;
        }
        outLayout.activeCardinalMask |= kCardBits[k];
    }

    if (!outLayout.HasAnyStrip())
    {
        return false;
    }
    outLayout.stripL = strips[0];
    outLayout.stripR = strips[1];
    outLayout.stripT = strips[2];
    outLayout.stripB = strips[3];
    outLayout.canvasW = outLayout.stripL + in.targetW + outLayout.stripR;
    outLayout.canvasH = outLayout.stripT + in.targetH + outLayout.stripB;
    outLayout.targetRect = { outLayout.stripL, outLayout.stripT, in.targetW, in.targetH };
    outLayout.cardinalStrips[0].rect = { 0u, outLayout.stripT, outLayout.stripL, in.targetH };
    outLayout.cardinalStrips[1].rect = { outLayout.stripL + in.targetW, outLayout.stripT,
                                         outLayout.stripR, in.targetH };
    outLayout.cardinalStrips[2].rect = { outLayout.stripL, 0u, in.targetW, outLayout.stripT };
    outLayout.cardinalStrips[3].rect = { outLayout.stripL, outLayout.stripT + in.targetH,
                                         in.targetW, outLayout.stripB };
    return true;
}
} // namespace

bool BuildEditorGridStitchedSeamRgba(const EditorAiGridStitchInput &in,
                                     std::vector<uint8_t> &outRgba,
                                     EditorAiGridSeamLayout &outLayout)
{
    outRgba.clear();
    outLayout = EditorAiGridSeamLayout{};
    if (in.targetW == 0u || in.targetH == 0u ||
        in.targetRgba.size() != size_t(in.targetW) * size_t(in.targetH) * 4u ||
        !ResolveGridStitchedLayout(in, outLayout))
    {
        return false;
    }

    outRgba.assign(size_t(outLayout.canvasW) * size_t(outLayout.canvasH) * 4u, 255u);
    for (uint32_t y = 0u; y < in.targetH; y++)
    {
        uint8_t *dst =
            outRgba.data() +
            (size_t(outLayout.stripT + y) * outLayout.canvasW + outLayout.stripL) * 4u;
        if (in.maskCenterForBridge)
        {
            for (uint32_t x = 0u; x < in.targetW; x++)
            {
                dst[x * 4u + 0u] = 128u;
                dst[x * 4u + 1u] = 128u;
                dst[x * 4u + 2u] = 128u;
                dst[x * 4u + 3u] = 255u;
            }
        }
        else
        {
            std::memcpy(dst, in.targetRgba.data() + size_t(y) * in.targetW * 4u,
                        size_t(in.targetW) * 4u);
        }
    }

    for (size_t k = 0; k < 4u; k++)
    {
        const EditorAiGridStripMeta &m = outLayout.cardinalStrips[k];
        if (!m.present)
        {
            continue;
        }
        const EditorAiRefTextureBuffers &nb = in.neighborGrid[size_t(m.gridCell)];
        const float uv[4] = { m.srcU0, m.srcV0, m.srcU1, m.srcV1 };
        BlitUvSubRectToCanvas(nb.diffuseRgba, nb.diffuseWidth, nb.diffuseHeight, m.rect, uv,
                              in.nearestNeighbor, outLayout.canvasW, outRgba);
    }

    const GridCornerPatchSpec corners[4] = {
        { kEditorAiGridTopLeft, { 0u, 0u, outLayout.stripL, outLayout.stripT }, 0, 2, true, true,
          outLayout.stripL, outLayout.stripT },
        { kEditorAiGridTopRight,
          { outLayout.stripL + in.targetW, 0u, outLayout.stripR, outLayout.stripT }, 1, 2, false,
          true, outLayout.stripL + in.targetW - 1u, outLayout.stripT },
        { kEditorAiGridBottomLeft,
          { 0u, outLayout.stripT + in.targetH, outLayout.stripL, outLayout.stripB }, 0, 3, true,
          false, outLayout.stripL, outLayout.stripT + in.targetH - 1u },
        { kEditorAiGridBottomRight,
          { outLayout.stripL + in.targetW, outLayout.stripT + in.targetH, outLayout.stripR,
            outLayout.stripB },
          1, 3, false, false, outLayout.stripL + in.targetW - 1u,
          outLayout.stripT + in.targetH - 1u },
    };
    for (const GridCornerPatchSpec &cs : corners)
    {
        FillGridCornerPatch(in, outLayout, cs, outRgba);
    }
    return true;
}

namespace
{
bool HasAnyCellDiffuse3(const std::array<EditorAiRefTextureBuffers, 9> &g, int c0, int c1, int c2)
{
    return g[size_t(c0)].HasDiffuse() || g[size_t(c1)].HasDiffuse() ||
           g[size_t(c2)].HasDiffuse();
}
struct PreviewGridAxes
{
    uint32_t colX[3]{};
    uint32_t colW[3]{};
    uint32_t rowY[3]{};
    uint32_t rowH[3]{};
    float u0s[3]{};
    float u1s[3]{};
    float v0s[3]{};
    float v1s[3]{};
};

void BlitCenterPreviewCell(const EditorAi3x3PreviewInput &in, const EditorAiSubRect &rect,
                           uint32_t outW, std::vector<uint8_t> &outRgba)
{
    for (uint32_t y = 0u; y < in.centerH; y++)
    {
        std::memcpy(outRgba.data() + (size_t(rect.y + y) * outW + rect.x) * 4u,
                    in.centerRgba.data() + size_t(y) * in.centerW * 4u, size_t(in.centerW) * 4u);
    }
}

void Blit3x3PreviewCell(const EditorAi3x3PreviewInput &in, const PreviewGridAxes &ax, int ry, int cx,
                        uint32_t outW, std::vector<uint8_t> &outRgba)
{
    const EditorAiSubRect rect{ ax.colX[cx], ax.rowY[ry], ax.colW[cx], ax.rowH[ry] };
    if (rect.w == 0u || rect.h == 0u)
    {
        return;
    }
    const int cell = ry * 3 + cx;
    if (cell == kEditorAiGridCenter)
    {
        BlitCenterPreviewCell(in, rect, outW, outRgba);
        return;
    }
    uint32_t mapW = 0u;
    uint32_t mapH = 0u;
    const EditorAiRefTextureBuffers &cellBuf = in.neighborGrid[size_t(cell)];
    const std::vector<uint8_t> *mapPtr =
        SelectNeighborMapForPreview(cellBuf, in.mapKind, mapW, mapH);
    if (mapPtr != nullptr)
    {
        const float uv[4] = { ax.u0s[cx], ax.v0s[ry], ax.u1s[cx], ax.v1s[ry] };
        BlitUvSubRectToCanvas(*mapPtr, mapW, mapH, rect, uv, false, outW, outRgba);
    }
    else
    {
        FillDarkCheckerSubRect(outW, rect, cellBuf.HasDiffuse(), outRgba);
    }
}
} // namespace

bool BuildEditor3x3SeamPreviewRgba(const EditorAi3x3PreviewInput &in, std::vector<uint8_t> &outRgba,
                                   uint32_t &outW, uint32_t &outH)
{
    outRgba.clear();
    outW = 0u;
    outH = 0u;
    if (in.centerW == 0u || in.centerH == 0u ||
        in.centerRgba.size() != size_t(in.centerW) * size_t(in.centerH) * 4u)
    {
        return false;
    }
    const auto &g = in.neighborGrid;
    const bool hasL = HasAnyCellDiffuse3(g, 0, 3, 6);
    const bool hasR = HasAnyCellDiffuse3(g, 2, 5, 8);
    const bool hasT = HasAnyCellDiffuse3(g, 0, 1, 2);
    const bool hasB = HasAnyCellDiffuse3(g, 6, 7, 8);
    if (!hasL && !hasR && !hasT && !hasB)
    {
        return false;
    }

    const uint32_t dispX = std::max(16u, (in.centerW * 35u) / 100u);
    const uint32_t dispY = std::max(16u, (in.centerH * 35u) / 100u);
    const uint32_t sL = hasL ? dispX : 0u;
    const uint32_t sR = hasR ? dispX : 0u;
    const uint32_t sT = hasT ? dispY : 0u;
    const uint32_t sB = hasB ? dispY : 0u;
    outW = sL + in.centerW + sR;
    outH = sT + in.centerH + sB;
    outRgba.assign(size_t(outW) * size_t(outH) * 4u, 255u);

    const PreviewGridAxes ax{
        { 0u, sL, sL + in.centerW },
        { sL, in.centerW, sR },
        { 0u, sT, sT + in.centerH },
        { sT, in.centerH, sB },
        { 1.0f - float(sL) / float(in.centerW), 0.0f, 0.0f },
        { 1.0f, 1.0f, float(sR) / float(in.centerW) },
        { 1.0f - float(sT) / float(in.centerH), 0.0f, 0.0f },
        { 1.0f, 1.0f, float(sB) / float(in.centerH) },
    };
    for (int ry = 0; ry < 3; ry++)
    {
        for (int cx = 0; cx < 3; cx++)
        {
            Blit3x3PreviewCell(in, ax, ry, cx, outW, outRgba);
        }
    }
    Draw3x3OuterMarginTicks(outW, outH, { sL, sT, in.centerW, in.centerH }, outRgba);
    return true;
}

bool CropEditorRgbaSubRect(const std::vector<uint8_t> &srcRgba, uint32_t srcW, uint32_t srcH,
                           const EditorAiSubRect &rect, std::vector<uint8_t> &outRgba)
{
    outRgba.clear();
    if (srcW == 0u || srcH == 0u || rect.w == 0u || rect.h == 0u ||
        rect.x + rect.w > srcW || rect.y + rect.h > srcH ||
        srcRgba.size() != size_t(srcW) * size_t(srcH) * 4u)
    {
        return false;
    }
    outRgba.resize(size_t(rect.w) * size_t(rect.h) * 4u);
    for (uint32_t y = 0u; y < rect.h; y++)
    {
        const uint8_t *srcRow = srcRgba.data() + (size_t(rect.y + y) * srcW + rect.x) * 4u;
        uint8_t *dstRow = outRgba.data() + size_t(y) * rect.w * 4u;
        std::memcpy(dstRow, srcRow, size_t(rect.w) * 4u);
    }
    return true;
}

void ExtractEditorSubRectHeight01(const std::vector<uint8_t> &rgba, uint32_t srcW, uint32_t srcH,
                                  const float uvRect[4], uint32_t dstW, uint32_t dstH,
                                  std::vector<float> &outField)
{
    outField.clear();
    if (srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u || uvRect == nullptr ||
        rgba.size() != size_t(srcW) * size_t(srcH) * 4u)
    {
        return;
    }
    outField.resize(size_t(dstW) * size_t(dstH));
    for (uint32_t y = 0u; y < dstH; y++)
    {
        const float v = uvRect[1] + (float(y) + 0.5f) / float(dstH) * (uvRect[3] - uvRect[1]);
        for (uint32_t x = 0u; x < dstW; x++)
        {
            const float u = uvRect[0] + (float(x) + 0.5f) / float(dstW) * (uvRect[2] - uvRect[0]);
            float sample[4] = {};
            SampleRgbaBilinear(rgba.data(), srcW, srcH, u, v, sample);
            outField[size_t(y) * dstW + x] =
                (0.2126f * sample[0] + 0.7152f * sample[1] + 0.0722f * sample[2]) / 255.0f;
        }
    }
}

void ExtractEditorSubRectRgba(const std::vector<uint8_t> &rgba, uint32_t srcW, uint32_t srcH,
                              const float uvRect[4], uint32_t dstW, uint32_t dstH,
                              std::vector<uint8_t> &outRgba)
{
    outRgba.clear();
    if (srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u || uvRect == nullptr ||
        rgba.size() != size_t(srcW) * size_t(srcH) * 4u)
    {
        return;
    }
    outRgba.resize(size_t(dstW) * size_t(dstH) * 4u);
    for (uint32_t y = 0u; y < dstH; y++)
    {
        const float v = uvRect[1] + (float(y) + 0.5f) / float(dstH) * (uvRect[3] - uvRect[1]);
        for (uint32_t x = 0u; x < dstW; x++)
        {
            const float u = uvRect[0] + (float(x) + 0.5f) / float(dstW) * (uvRect[2] - uvRect[0]);
            float sample[4] = {};
            SampleRgbaBilinear(rgba.data(), srcW, srcH, u, v, sample);
            uint8_t *dst = outRgba.data() + (size_t(y) * dstW + x) * 4u;
            for (int c = 0; c < 4; c++)
            {
                dst[c] = uint8_t(std::clamp(std::lround(sample[c]), 0l, 255l));
            }
        }
    }
}

void ExtractEditorRefSeamBorderHeight(const std::vector<uint8_t> &refHeightRgba, uint32_t refW,
                                      uint32_t refH, EditorAiReferenceEdge edge,
                                      uint32_t targetBorderLen, std::vector<float> &outBorder)
{
    outBorder.clear();
    if (edge == EditorAiReferenceEdge::None || refW == 0u || refH == 0u || targetBorderLen == 0u ||
        refHeightRgba.size() != size_t(refW) * size_t(refH) * 4u)
    {
        return;
    }
    outBorder.resize(targetBorderLen);
    for (uint32_t i = 0u; i < targetBorderLen; i++)
    {
        const float t = (float(i) + 0.5f) / float(targetBorderLen);
        float u = t;
        float v = t;
        if (edge == EditorAiReferenceEdge::Left)
            u = (float(refW) - 0.5f) / float(refW);
        else if (edge == EditorAiReferenceEdge::Right)
            u = 0.5f / float(refW);
        else if (edge == EditorAiReferenceEdge::Top)
            v = (float(refH) - 0.5f) / float(refH);
        else
            v = 0.5f / float(refH);
        float sample[4] = {};
        SampleRgbaBilinear(refHeightRgba.data(), refW, refH, u, v, sample);
        outBorder[i] =
            (0.2126f * sample[0] + 0.7152f * sample[1] + 0.0722f * sample[2]) / 255.0f;
    }
}

void ExtractEditorRefStripSeamBorderHeight(const std::vector<float> &refStripField, uint32_t stripW,
                                           uint32_t stripH, EditorAiReferenceEdge edge,
                                           std::vector<float> &outBorder)
{
    outBorder.clear();
    if (edge == EditorAiReferenceEdge::None || stripW == 0u || stripH == 0u ||
        refStripField.size() != size_t(stripW) * size_t(stripH))
    {
        return;
    }
    if (edge == EditorAiReferenceEdge::Left || edge == EditorAiReferenceEdge::Right)
    {
        const uint32_t sx = (edge == EditorAiReferenceEdge::Left) ? (stripW - 1u) : 0u;
        outBorder.resize(stripH);
        for (uint32_t y = 0u; y < stripH; y++)
        {
            outBorder[y] = refStripField[size_t(y) * stripW + sx];
        }
        return;
    }
    const uint32_t sy = (edge == EditorAiReferenceEdge::Top) ? (stripH - 1u) : 0u;
    outBorder.assign(refStripField.data() + size_t(sy) * stripW,
                     refStripField.data() + size_t(sy) * stripW + stripW);
}

EditorAiToneCalibration FitEditorScalarCalibration(const std::vector<float> &predField,
                                                   const std::vector<float> &refField,
                                                   uint32_t width, uint32_t height,
                                                   EditorAiReferenceEdge seamEdge)
{
    EditorAiToneCalibration calib;
    if (predField.empty() || refField.empty())
    {
        return calib;
    }
    float meanPred = 0.0f;
    float stdPred = 0.0f;
    float meanRef = 0.0f;
    float stdRef = 0.0f;
    ComputeFieldMeanAndStd(predField, meanPred, stdPred);
    ComputeFieldMeanAndStd(refField, meanRef, stdRef);

    calib.gain =
        (stdPred > 0.015f && stdRef > 0.015f) ? std::clamp(stdRef / stdPred, 0.35f, 2.8f) : 1.0f;
    calib.bias = meanRef - calib.gain * meanPred;
    if (seamEdge != EditorAiReferenceEdge::None && width > 0u && height > 0u &&
        predField.size() == size_t(width) * size_t(height) &&
        refField.size() == size_t(width) * size_t(height))
    {
        const float residual =
            ComputeSeamBandResidual(predField, refField, width, height, seamEdge, calib.gain, calib.bias);
        calib.bias += std::clamp(residual, -0.15f, 0.15f);
    }
    calib.valid = true;
    return calib;
}

namespace
{
bool IsValidCalibrationPair(const EditorAiCalibrationSamplePair &p)
{
    return p.predField != nullptr && p.refField != nullptr && !p.predField->empty() &&
           p.predField->size() == p.refField->size();
}

float ComputeAverageSeamBandResidual(const std::vector<EditorAiCalibrationSamplePair> &pairs,
                                     float gain, float bias)
{
    double seamResidualSum = 0.0;
    size_t seamResidualCount = 0u;
    for (const EditorAiCalibrationSamplePair &p : pairs)
    {
        if (p.seamEdge == EditorAiReferenceEdge::None || !IsValidCalibrationPair(p) ||
            p.width == 0u || p.height == 0u ||
            p.predField->size() != size_t(p.width) * size_t(p.height))
        {
            continue;
        }
        seamResidualSum += double(ComputeSeamBandResidual(
            *p.predField, *p.refField, p.width, p.height, p.seamEdge, gain, bias));
        seamResidualCount++;
    }
    if (seamResidualCount == 0u)
    {
        return 0.0f;
    }
    return std::clamp(float(seamResidualSum / double(seamResidualCount)), -0.15f, 0.15f);
}
} // namespace

EditorAiToneCalibration FitEditorMultiStripCalibration(
    const std::vector<EditorAiCalibrationSamplePair> &pairs)
{
    EditorAiToneCalibration calib;
    size_t totalPixels = 0u;
    for (const EditorAiCalibrationSamplePair &p : pairs)
    {
        if (IsValidCalibrationPair(p))
        {
            totalPixels += p.predField->size();
        }
    }
    if (totalPixels == 0u)
    {
        return calib;
    }

    std::vector<float> pooledPred;
    std::vector<float> pooledRef;
    pooledPred.reserve(totalPixels);
    pooledRef.reserve(totalPixels);
    for (const EditorAiCalibrationSamplePair &p : pairs)
    {
        if (IsValidCalibrationPair(p))
        {
            pooledPred.insert(pooledPred.end(), p.predField->begin(), p.predField->end());
            pooledRef.insert(pooledRef.end(), p.refField->begin(), p.refField->end());
        }
    }

    float meanPred = 0.0f;
    float stdPred = 0.0f;
    float meanRef = 0.0f;
    float stdRef = 0.0f;
    ComputeFieldMeanAndStd(pooledPred, meanPred, stdPred);
    ComputeFieldMeanAndStd(pooledRef, meanRef, stdRef);

    calib.gain =
        (stdPred > 0.015f && stdRef > 0.015f) ? std::clamp(stdRef / stdPred, 0.35f, 2.8f) : 1.0f;
    calib.bias = meanRef - calib.gain * meanPred;
    calib.bias += ComputeAverageSeamBandResidual(pairs, calib.gain, calib.bias);
    calib.valid = true;
    return calib;
}

void ApplyEditorToneCalibrationToField(const EditorAiToneCalibration &calib, std::vector<float> &field)
{
    if (!calib.valid)
    {
        return;
    }
    for (float &v : field)
    {
        v = std::clamp(calib.gain * v + calib.bias, 0.0f, 1.0f);
    }
}

const char *EditorAiProviderId(EditorAiProvider provider)
{
    return (provider == EditorAiProvider::GeminiApi) ? "gemini_api" : "local_gguf";
}

EditorAiProvider ParseEditorAiProvider(std::string_view text)
{
    const std::string low = LowerAscii(TrimWhitespace(text));
    if (low == "gemini_api" || low == "gemini" || low == "cloud")
    {
        return EditorAiProvider::GeminiApi;
    }
    return EditorAiProvider::LocalGguf;
}

const char *EditorAiTextureStyleId(EditorAiTextureStyle style)
{
    switch (style)
    {
    case EditorAiTextureStyle::RetroGame:
        return "retro_game";
    case EditorAiTextureStyle::PixelArt:
        return "pixel_art";
    case EditorAiTextureStyle::CartoonComic:
        return "cartoon_comic";
    case EditorAiTextureStyle::Realism:
    default:
        return "realism";
    }
}

const char *EditorAiTextureStyleLabel(EditorAiTextureStyle style)
{
    switch (style)
    {
    case EditorAiTextureStyle::RetroGame:
        return "Retro Game";
    case EditorAiTextureStyle::PixelArt:
        return "Pixel Art";
    case EditorAiTextureStyle::CartoonComic:
        return "Cartoon / Comic";
    case EditorAiTextureStyle::Realism:
    default:
        return "Realism";
    }
}

EditorAiTextureStyle ParseEditorAiTextureStyle(std::string_view text, EditorAiTextureStyle fallback)
{
    const std::string low = LowerAscii(TrimWhitespace(text));
    if (low == "retro_game" || low == "retro" || low == "vintage")
    {
        return EditorAiTextureStyle::RetroGame;
    }
    if (low == "pixel_art" || low == "pixelart" || low == "pixel")
    {
        return EditorAiTextureStyle::PixelArt;
    }
    if (low == "cartoon_comic" || low == "cartoon" || low == "comic")
    {
        return EditorAiTextureStyle::CartoonComic;
    }
    if (low == "realism" || low == "realistic" || low == "pbr")
    {
        return EditorAiTextureStyle::Realism;
    }
    return fallback;
}

std::string ResolveEffectiveGeminiApiKey(const EditorAiLocalConfig &config)
{
    std::string saved = TrimWhitespace(config.geminiApiKey);
    if (!saved.empty())
    {
        return saved;
    }
    return TrimWhitespace(GetEnvString("GEMINI_API_KEY"));
}

const char *EditorAiBackendId(EditorAiBackend backend)
{
    switch (backend)
    {
    case EditorAiBackend::PbrFusion4:
        return "pbrfusion4";
    case EditorAiBackend::StableDelight:
        return "stable_delight";
    case EditorAiBackend::RealPlksrPbrify:
        return "realplksr_pbrify";
    }
    return "pbrfusion4";
}

const char *EditorAiBackendDisplayName(EditorAiBackend backend)
{
    switch (backend)
    {
    case EditorAiBackend::PbrFusion4:
        return "PBRFusion4 (GGUF)";
    case EditorAiBackend::StableDelight:
        return "StableDelight (GGUF)";
    case EditorAiBackend::RealPlksrPbrify:
        return "4x-PBRify RealPLKSR (GGUF)";
    }
    return "PBRFusion4 (GGUF)";
}

const char *EditorAiBackendModelFilename(EditorAiBackend backend)
{
    switch (backend)
    {
    case EditorAiBackend::PbrFusion4:
        return "pbrfusion4-fp16.gguf";
    case EditorAiBackend::StableDelight:
        return "yoso-delight-v0-4-base-fp16.gguf";
    case EditorAiBackend::RealPlksrPbrify:
        return "4x-pbrify-rplksrd-v3-fp16.gguf";
    }
    return "pbrfusion4-fp16.gguf";
}

bool IsEditorAiLotusBackend(EditorAiBackend backend)
{
    return backend == EditorAiBackend::PbrFusion4;
}

bool IsEditorAiDiffusionBackend(EditorAiBackend backend)
{
    return IsEditorAiLotusBackend(backend) || backend == EditorAiBackend::StableDelight;
}

const char *EditorAiMapKindId(EditorAiMapKind kind)
{
    switch (kind)
    {
    case EditorAiMapKind::Normals:
        return "normals";
    case EditorAiMapKind::Gloss:
        return "gloss";
    case EditorAiMapKind::Emissive:
        return "emissive";
    case EditorAiMapKind::Delight:
        return "delit";
    case EditorAiMapKind::Height:
        return "height";
    case EditorAiMapKind::Upscale:
        return "upscaled";
    }
    return "normals";
}

std::filesystem::path ResolveEditorAiModelPath(EditorAiBackend backend, const std::string &exeDir,
                                               const std::string &modelsDir)
{
    const char *filename = EditorAiBackendModelFilename(backend);
    std::vector<std::filesystem::path> candidates;

    if (!modelsDir.empty())
    {
        candidates.push_back(std::filesystem::path(modelsDir) / filename);
    }
    const std::string envDir = GetEnvString("QUAKERAY_AI_MODELS_DIR");
    if (!envDir.empty())
    {
        candidates.push_back(std::filesystem::path(envDir) / filename);
    }
    if (!exeDir.empty())
    {
        candidates.push_back(std::filesystem::path(exeDir) / "models" / filename);
    }
    candidates.push_back(DefaultEditorAiModelsDir() / filename);

    for (const std::filesystem::path &candidate : candidates)
    {
        if (IsUsableRegularFile(candidate))
        {
            return candidate.lexically_normal();
        }
    }
    return {};
}

bool LoadEditorAiLocalConfig(const std::filesystem::path &path, EditorAiLocalConfig &outConfig,
                             std::string &outError)
{
    outError.clear();
    outConfig = EditorAiLocalConfig{};

    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
    {
        return true;
    }

    std::string raw;
    if (!ReadRegularTextFile(path, raw))
    {
        outError = "Failed reading AI local config file: " + path.string();
        return false;
    }

    EditorAiLocalConfig parsed;
    JsonCursor cursor{ raw, 0 };
    if (!ParseLocalConfigObject(cursor, parsed))
    {
        outError = "Invalid JSON syntax in AI local config file";
        return false;
    }
    parsed.processingRes = std::clamp(parsed.processingRes, kMinProcessingRes, kMaxProcessingRes);
    outConfig = std::move(parsed);
    return true;
}

bool SaveEditorAiLocalConfig(const std::filesystem::path &path, const EditorAiLocalConfig &config,
                             std::string &outError)
{
    outError.clear();
    const std::string json = SerializeLocalConfigJson(config);
    return WriteTextFileAtomic(path, json, outError);
}

namespace
{

uint32_t RoundToGridAtLeast64(double val, uint32_t step)
{
    const long stepL = long(step);
    const long rounded = std::lround(val / double(step)) * stepL;
    return uint32_t(std::max<long>(64l, rounded));
}

void FillPreparedLotusTensorNchw(const std::vector<uint8_t> &diffuseRgba, uint32_t srcW,
                                 uint32_t srcH, bool seamless, EditorAiLotusPrep &outPrep)
{
    const uint32_t workW = outPrep.fitW + 2u * outPrep.halo;
    const uint32_t workH = outPrep.fitH + 2u * outPrep.halo;
    const size_t plane = size_t(workW) * size_t(workH);
    outPrep.tensor.channels = 3;
    outPrep.tensor.height = int64_t(workH);
    outPrep.tensor.width = int64_t(workW);
    outPrep.tensor.data.resize(3u * plane);

    for (uint32_t y = 0; y < workH; y++)
    {
        const float v = (float(y) + 0.5f - float(outPrep.halo)) / float(outPrep.fitH);
        for (uint32_t x = 0; x < workW; x++)
        {
            const float u = (float(x) + 0.5f - float(outPrep.halo)) / float(outPrep.fitW);
            float sample[4] = {};
            SampleRgbaBilinearWrapped(diffuseRgba.data(), srcW, srcH, u, v, seamless, sample);
            const size_t idx = size_t(y) * workW + x;
            outPrep.tensor.data[0u * plane + idx] = std::clamp(sample[0] / 255.0f, 0.0f, 1.0f);
            outPrep.tensor.data[1u * plane + idx] = std::clamp(sample[1] / 255.0f, 0.0f, 1.0f);
            outPrep.tensor.data[2u * plane + idx] = std::clamp(sample[2] / 255.0f, 0.0f, 1.0f);
        }
    }
}

void AccumulateNormalEq3x3(double (&AtA)[3][3], double (&Atb)[3], const double row[3], double rhs)
{
    for (int i = 0; i < 3; i++)
    {
        Atb[i] += row[i] * rhs;
        for (int j = i; j < 3; j++)
        {
            AtA[i][j] += row[i] * row[j];
        }
    }
}

bool SolveLinearSystem3x3(double AtA[3][3], double Atb[3], double outCoef[3])
{
    for (int i = 0; i < 3; i++)
    {
        for (int j = 0; j < i; j++)
        {
            AtA[i][j] = AtA[j][i];
        }
        AtA[i][i] += 1e-6;
    }

    for (int col = 0; col < 3; col++)
    {
        int pivot = col;
        double bestVal = std::abs(AtA[col][col]);
        for (int row = col + 1; row < 3; row++)
        {
            const double val = std::abs(AtA[row][col]);
            if (val > bestVal)
            {
                bestVal = val;
                pivot = row;
            }
        }
        if (bestVal < 1e-12)
        {
            return false;
        }
        if (pivot != col)
        {
            for (int c = col; c < 3; c++)
            {
                std::swap(AtA[col][c], AtA[pivot][c]);
            }
            std::swap(Atb[col], Atb[pivot]);
        }
        const double invDiag = 1.0 / AtA[col][col];
        for (int row = col + 1; row < 3; row++)
        {
            const double factor = AtA[row][col] * invDiag;
            if (factor == 0.0)
            {
                continue;
            }
            for (int c = col; c < 3; c++)
            {
                AtA[row][c] -= factor * AtA[col][c];
            }
            Atb[row] -= factor * Atb[col];
        }
    }

    for (int i = 2; i >= 0; i--)
    {
        double sum = Atb[i];
        for (int c = i + 1; c < 3; c++)
        {
            sum -= AtA[i][c] * outCoef[c];
        }
        outCoef[i] = sum / AtA[i][i];
    }
    return true;
}

void AccumulateWrapHaloTiltEquations(const std::vector<float> &fullD, uint32_t workW,
                                      uint32_t workH, const EditorAiLotusPrep &prep,
                                      double (&AtA)[3][3], double (&Atb)[3])
{
    const uint32_t h = prep.halo;
    const uint32_t mX = std::min(h, prep.fitW / 2u);
    const uint32_t mY = std::min(h, prep.fitH / 2u);

    for (uint32_t y = h; y < h + prep.fitH && y < workH; y++)
    {
        const double vy = (double(y) + 0.5 - double(h)) / double(prep.fitH) * 2.0 - 1.0;
        for (uint32_t x = h - mX; x < h + mX && x + prep.fitW < workW; x++)
        {
            const double row[3] = { 2.0, 0.0, 2.0 * vy };
            const double diff =
                double(fullD[size_t(y) * workW + x + prep.fitW]) - double(fullD[size_t(y) * workW + x]);
            AccumulateNormalEq3x3(AtA, Atb, row, diff);
        }
    }
    for (uint32_t y = h - mY; y < h + mY && y + prep.fitH < workH; y++)
    {
        for (uint32_t x = h; x < h + prep.fitW && x < workW; x++)
        {
            const double ux = (double(x) + 0.5 - double(h)) / double(prep.fitW) * 2.0 - 1.0;
            const double row[3] = { 0.0, 2.0, 2.0 * ux };
            const double diff =
                double(fullD[size_t(y + prep.fitH) * workW + x]) - double(fullD[size_t(y) * workW + x]);
            AccumulateNormalEq3x3(AtA, Atb, row, diff);
        }
    }
}

void SolveWrapHaloTiltCoefs(const std::vector<float> &fullD, uint32_t workW, uint32_t workH,
                            const EditorAiLotusPrep &prep, double coef[3])
{
    std::fill(coef, coef + 3, 0.0);
    if (prep.halo < kMinDetrendHaloPx)
    {
        return;
    }
    double AtA[3][3] = {};
    double Atb[3] = {};
    AccumulateWrapHaloTiltEquations(fullD, workW, workH, prep, AtA, Atb);
    if (!SolveLinearSystem3x3(AtA, Atb, coef))
    {
        std::fill(coef, coef + 3, 0.0);
    }
}

void ComputeMeanRgbPlane01(const EditorAiTensorNchw &pred, size_t plane,
                           std::vector<float> &outPlane)
{
    outPlane.resize(plane);
    for (size_t i = 0; i < plane; i++)
    {
        outPlane[i] =
            (pred.data[0u * plane + i] + pred.data[1u * plane + i] + pred.data[2u * plane + i]) *
            (1.0f / 3.0f);
    }
}

void CropDetrendedHeightPlane(const std::vector<float> &fullD, uint32_t workW,
                              const EditorAiLotusPrep &prep, const double coef[3],
                              std::vector<float> &outCropped)
{
    outCropped.resize(size_t(prep.fitW) * size_t(prep.fitH));
    for (uint32_t y = 0; y < prep.fitH; y++)
    {
        const double vy = (double(y) + 0.5) / double(prep.fitH) * 2.0 - 1.0;
        const size_t srcRow = size_t(prep.halo + y) * workW + prep.halo;
        const size_t dstRow = size_t(y) * prep.fitW;
        for (uint32_t x = 0; x < prep.fitW; x++)
        {
            const double ux = (double(x) + 0.5) / double(prep.fitW) * 2.0 - 1.0;
            const double bias = coef[0] * ux + coef[1] * vy + coef[2] * ux * vy;
            outCropped[dstRow + x] = float(double(fullD[srcRow + x]) - bias);
        }
    }
}

void ResampleHeightBoxDownsample(const std::vector<float> &src, uint32_t srcW, uint32_t srcH,
                                 uint32_t dstW, uint32_t dstH, std::vector<float> &out)
{
    out.resize(size_t(dstW) * size_t(dstH));
    const float scaleX = float(srcW) / float(dstW);
    const float scaleY = float(srcH) / float(dstH);
    for (uint32_t dy = 0; dy < dstH; dy++)
    {
        const uint32_t sy0 = uint32_t(std::floor(float(dy) * scaleY));
        const uint32_t sy1 =
            std::min(srcH, std::max(sy0 + 1u, uint32_t(std::ceil(float(dy + 1u) * scaleY))));
        for (uint32_t dx = 0; dx < dstW; dx++)
        {
            const uint32_t sx0 = uint32_t(std::floor(float(dx) * scaleX));
            const uint32_t sx1 =
                std::min(srcW, std::max(sx0 + 1u, uint32_t(std::ceil(float(dx + 1u) * scaleX))));
            double sum = 0.0;
            uint32_t count = 0u;
            for (uint32_t sy = sy0; sy < sy1; sy++)
            {
                const size_t row = size_t(sy) * srcW;
                for (uint32_t sx = sx0; sx < sx1; sx++)
                {
                    sum += double(src[row + sx]);
                    count++;
                }
            }
            out[size_t(dy) * dstW + dx] = count > 0u ? float(sum / double(count)) : 0.0f;
        }
    }
}

void ResampleHeightBilinear(const std::vector<float> &src, uint32_t srcW, uint32_t srcH,
                            uint32_t dstW, uint32_t dstH, bool seamless, std::vector<float> &out)
{
    out.resize(size_t(dstW) * size_t(dstH));
    for (uint32_t dy = 0; dy < dstH; dy++)
    {
        const float v = (float(dy) + 0.5f) / float(dstH);
        const size_t row = size_t(dy) * dstW;
        for (uint32_t dx = 0; dx < dstW; dx++)
        {
            const float u = (float(dx) + 0.5f) / float(dstW);
            out[row + dx] = SampleGridBilinear(src, srcW, srcH, u, v, seamless);
        }
    }
}

void AverageNchwBoxToHwcPixel(const EditorAiTensorNchw &pred, uint32_t x0, uint32_t x1,
                              uint32_t y0, uint32_t y1, float *dstRgb)
{
    const uint32_t predW = uint32_t(pred.width);
    const size_t plane = size_t(predW) * size_t(pred.height);
    float sum[3] = {};
    uint32_t count = 0u;
    for (uint32_t sy = y0; sy < y1; sy++)
    {
        for (uint32_t sx = x0; sx < x1; sx++)
        {
            const size_t srcIdx = size_t(sy) * predW + sx;
            sum[0] += pred.data[0u * plane + srcIdx];
            sum[1] += pred.data[1u * plane + srcIdx];
            sum[2] += pred.data[2u * plane + srcIdx];
            count++;
        }
    }
    const float inv = count > 0u ? (1.0f / float(count)) : 0.0f;
    dstRgb[0] = std::clamp(sum[0] * inv, 0.0f, 1.0f);
    dstRgb[1] = std::clamp(sum[1] * inv, 0.0f, 1.0f);
    dstRgb[2] = std::clamp(sum[2] * inv, 0.0f, 1.0f);
}

struct BilateralKernelTables
{
    int radius = 1;
    int span = 3;
    std::vector<float> spatial;
    std::array<float, 513> rangeLut{};
};

BilateralKernelTables BuildBilateralKernel(float strength)
{
    BilateralKernelTables tbl;
    tbl.radius = std::clamp(int(std::lround(1.0f + 3.0f * strength)), 1, 4);
    tbl.span = 2 * tbl.radius + 1;
    const float sigmaSpace = std::max(0.75f, float(tbl.radius) * 0.75f);
    const float invTwoSpaceSq = 0.5f / (sigmaSpace * sigmaSpace);
    tbl.spatial.resize(size_t(tbl.span) * size_t(tbl.span));
    for (int dy = -tbl.radius; dy <= tbl.radius; dy++)
    {
        for (int dx = -tbl.radius; dx <= tbl.radius; dx++)
        {
            const float d2 = float(dx * dx + dy * dy);
            tbl.spatial[size_t(dy + tbl.radius) * size_t(tbl.span) + size_t(dx + tbl.radius)] =
                std::exp(-d2 * invTwoSpaceSq);
        }
    }

    const float sigmaColor = 0.02f + 0.12f * strength;
    const float invTwoColorSq = 0.5f / (sigmaColor * sigmaColor);
    for (size_t i = 0; i < tbl.rangeLut.size(); i++)
    {
        const float diff = float(i) / 512.0f;
        tbl.rangeLut[i] = std::exp(-(diff * diff) * invTwoColorSq);
    }
    return tbl;
}

std::vector<uint32_t> BuildBilateralCoordMap(uint32_t limit, int radius, bool seamless)
{
    const size_t total = size_t(limit) + size_t(2 * radius);
    std::vector<uint32_t> coords(total);
    for (size_t i = 0; i < total; i++)
    {
        coords[i] = uint32_t(WrapOrClampCoord(int(i) - radius, int(limit), seamless));
    }
    return coords;
}

float FilterBilateralPixel(const std::vector<float> &src, uint32_t width,
                           const BilateralKernelTables &tbl, const std::vector<uint32_t> &xMap,
                           const std::vector<uint32_t> &yMap, uint32_t x, uint32_t y)
{
    const float center = std::clamp(src[size_t(y) * width + x], 0.0f, 1.0f);
    float sum = 0.0f;
    float weightSum = 0.0f;
    for (int dy = -tbl.radius; dy <= tbl.radius; dy++)
    {
        const uint32_t sy = yMap[size_t(y) + size_t(tbl.radius + dy)];
        const float *srcRow = src.data() + size_t(sy) * width;
        const float *spRow = tbl.spatial.data() + size_t(dy + tbl.radius) * size_t(tbl.span);
        for (int dx = -tbl.radius; dx <= tbl.radius; dx++)
        {
            const uint32_t sx = xMap[size_t(x) + size_t(tbl.radius + dx)];
            const float nVal = std::clamp(srcRow[sx], 0.0f, 1.0f);
            const size_t lutIdx = std::min<size_t>(512u, size_t(std::abs(nVal - center) * 512.0f));
            const float w = spRow[size_t(dx + tbl.radius)] * tbl.rangeLut[lutIdx];
            sum += w * nVal;
            weightSum += w;
        }
    }
    return weightSum > 1e-6f ? std::clamp(sum / weightSum, 0.0f, 1.0f) : center;
}

} // namespace

void ComputeEditorAiUpscaleFitDimensions(uint32_t srcW, uint32_t srcH, uint32_t targetMaxSide,
                                         uint32_t &outFitW, uint32_t &outFitH)
{
    if (srcW == 0 || srcH == 0)
    {
        outFitW = 0;
        outFitH = 0;
        return;
    }
    const uint32_t clampedTarget = std::clamp(targetMaxSide, kMinProcessingRes, kMaxProcessingRes);
    const uint32_t maxSrc = std::max(srcW, srcH);
    const double scale = double(clampedTarget) / double(maxSrc);
    outFitW = RoundToGridAtLeast64(double(srcW) * scale, 64u);
    outFitH = RoundToGridAtLeast64(double(srcH) * scale, 64u);
}

void PrepareEditorLotusInputNchw(const std::vector<uint8_t> &diffuseRgba, uint32_t srcW,
                                 uint32_t srcH, uint32_t processingRes, bool seamless,
                                 EditorAiLotusPrep &outPrep)
{
    outPrep = {};
    if (srcW == 0 || srcH == 0 || diffuseRgba.size() != size_t(srcW) * size_t(srcH) * 4u)
    {
        return;
    }

    ComputeEditorAiUpscaleFitDimensions(srcW, srcH, processingRes, outPrep.fitW, outPrep.fitH);
    if (seamless)
    {
        const uint32_t maxHalo = std::min({ kSeamlessHaloMaxPx, outPrep.fitW, outPrep.fitH });
        outPrep.halo = (maxHalo / 32u) * 32u;
    }
    else
    {
        outPrep.halo = 0u;
    }

    FillPreparedLotusTensorNchw(diffuseRgba, srcW, srcH, seamless, outPrep);
}

void DownsampleEditorLotusOutputNchw(const EditorAiTensorNchw &pred, const EditorAiLotusPrep &prep,
                                     uint32_t dstW, uint32_t dstH, std::vector<float> &outHwc01)
{
    outHwc01.clear();
    if (pred.channels < 3 || pred.height <= 0 || pred.width <= 0 || prep.fitW == 0 ||
        prep.fitH == 0 || dstW == 0 || dstH == 0)
    {
        return;
    }
    const uint32_t predW = uint32_t(pred.width);
    const uint32_t predH = uint32_t(pred.height);
    const size_t plane = size_t(predW) * size_t(predH);
    if (pred.data.size() < 3u * plane || predW < prep.fitW + 2u * prep.halo ||
        predH < prep.fitH + 2u * prep.halo)
    {
        return;
    }

    outHwc01.resize(size_t(dstW) * size_t(dstH) * 3u);
    const float scaleX = float(prep.fitW) / float(dstW);
    const float scaleY = float(prep.fitH) / float(dstH);

    for (uint32_t dy = 0; dy < dstH; dy++)
    {
        const uint32_t sy0 = prep.halo + uint32_t(std::floor(float(dy) * scaleY));
        const uint32_t sy1 = std::min(
            prep.halo + prep.fitH,
            std::max(sy0 + 1u, prep.halo + uint32_t(std::ceil(float(dy + 1u) * scaleY))));
        for (uint32_t dx = 0; dx < dstW; dx++)
        {
            const uint32_t sx0 = prep.halo + uint32_t(std::floor(float(dx) * scaleX));
            const uint32_t sx1 = std::min(
                prep.halo + prep.fitW,
                std::max(sx0 + 1u, prep.halo + uint32_t(std::ceil(float(dx + 1u) * scaleX))));
            const size_t dstIdx = (size_t(dy) * dstW + dx) * 3u;
            AverageNchwBoxToHwcPixel(pred, sx0, sx1, sy0, sy1, outHwc01.data() + dstIdx);
        }
    }
}

void HealHorizontalSeamBand(std::vector<float> &heightMap, uint32_t width, uint32_t height,
                            uint32_t rx)
{
    constexpr float kPi = 3.14159265358979323846f;
    for (uint32_t y = 0u; y < height; y++)
    {
        float *row = heightMap.data() + size_t(y) * width;
        const float dx = row[width - 1u] - row[0];
        for (uint32_t i = 0u; i < rx; i++)
        {
            const float w = 0.25f * (1.0f + std::cos(kPi * (float(i) + 0.5f) / float(rx)));
            row[i] += w * dx;
            row[width - 1u - i] -= w * dx;
        }
    }
}

void HealVerticalSeamBand(std::vector<float> &heightMap, uint32_t width, uint32_t height,
                          uint32_t ry)
{
    constexpr float kPi = 3.14159265358979323846f;
    for (uint32_t x = 0u; x < width; x++)
    {
        const float dy = heightMap[size_t(height - 1u) * width + x] - heightMap[x];
        for (uint32_t j = 0u; j < ry; j++)
        {
            const float w = 0.25f * (1.0f + std::cos(kPi * (float(j) + 0.5f) / float(ry)));
            heightMap[size_t(j) * width + x] += w * dy;
            heightMap[size_t(height - 1u - j) * width + x] -= w * dy;
        }
    }
}

void HealEditorHeightPeriodicSeamsAxes(std::vector<float> &heightMap, uint32_t width,
                                       uint32_t height, bool wrapX, bool wrapY)
{
    if ((!wrapX && !wrapY) || width < 2u || height < 2u ||
        heightMap.size() != size_t(width) * size_t(height))
    {
        return;
    }
    if (wrapX && width > 8u)
    {
        for (uint32_t y = 0u; y < height; y++)
        {
            float *row = heightMap.data() + size_t(y) * width;
            row[0] = row[2];
            row[1] = 0.5f * (row[2] + row[3]);
            row[width - 1u] = row[width - 3u];
            row[width - 2u] = 0.5f * (row[width - 3u] + row[width - 4u]);
        }
    }
    if (wrapY && height > 8u)
    {
        for (uint32_t x = 0u; x < width; x++)
        {
            heightMap[x] = heightMap[size_t(2) * width + x];
            heightMap[size_t(1) * width + x] =
                0.5f * (heightMap[size_t(2) * width + x] + heightMap[size_t(3) * width + x]);
            heightMap[size_t(height - 1u) * width + x] =
                heightMap[size_t(height - 3u) * width + x];
            heightMap[size_t(height - 2u) * width + x] =
                0.5f * (heightMap[size_t(height - 3u) * width + x] +
                        heightMap[size_t(height - 4u) * width + x]);
        }
    }

    if (wrapX)
    {
        const uint32_t rx =
            std::min(width / 2u, std::max(2u, uint32_t(std::lround(double(width) * 0.05))));
        HealHorizontalSeamBand(heightMap, width, height, rx);
    }
    if (wrapY)
    {
        const uint32_t ry =
            std::min(height / 2u, std::max(2u, uint32_t(std::lround(double(height) * 0.05))));
        HealVerticalSeamBand(heightMap, width, height, ry);
    }
    for (float &v : heightMap)
    {
        v = std::clamp(v, 0.0f, 1.0f);
    }
}

void HealEditorHeightPeriodicSeams(std::vector<float> &heightMap, uint32_t width, uint32_t height)
{
    HealEditorHeightPeriodicSeamsAxes(heightMap, width, height, true, true);
}

namespace
{
bool IsValidPbrFusionPred(const EditorAiTensorNchw &pred, const EditorAiLotusPrep &prep,
                          uint32_t dstW, uint32_t dstH)
{
    if (pred.channels < 3 || pred.height <= 0 || pred.width <= 0 || prep.fitW == 0u ||
        prep.fitH == 0u || dstW == 0u || dstH == 0u)
    {
        return false;
    }
    const uint32_t workW = uint32_t(pred.width);
    const uint32_t workH = uint32_t(pred.height);
    const size_t plane = size_t(workW) * size_t(workH);
    return pred.data.size() >= 3u * plane && workW >= prep.fitW + 2u * prep.halo &&
           workH >= prep.fitH + 2u * prep.halo;
}

void ResampleCroppedHeightField(std::vector<float> &cropped, const EditorAiLotusPrep &prep,
                                uint32_t dstW, uint32_t dstH, bool wrapEdges,
                                std::vector<float> &outHeight)
{
    if (dstW == prep.fitW && dstH == prep.fitH)
    {
        outHeight = std::move(cropped);
    }
    else if (dstW <= prep.fitW && dstH <= prep.fitH)
    {
        ResampleHeightBoxDownsample(cropped, prep.fitW, prep.fitH, dstW, dstH, outHeight);
    }
    else
    {
        ResampleHeightBilinear(cropped, prep.fitW, prep.fitH, dstW, dstH, wrapEdges, outHeight);
    }
}

void ExtractPbrFusionHeightCore(const EditorAiTensorNchw &pred, const EditorAiLotusPrep &prep,
                                uint32_t dstW, uint32_t dstH, bool healSeamless,
                                std::vector<float> &outHeight)
{
    outHeight.clear();
    if (!IsValidPbrFusionPred(pred, prep, dstW, dstH))
    {
        return;
    }
    const uint32_t workW = uint32_t(pred.width);
    const uint32_t workH = uint32_t(pred.height);
    const size_t plane = size_t(workW) * size_t(workH);

    std::vector<float> fullD;
    ComputeMeanRgbPlane01(pred, plane, fullD);

    double coef[3] = {};
    SolveWrapHaloTiltCoefs(fullD, workW, workH, prep, coef);

    std::vector<float> cropped;
    CropDetrendedHeightPlane(fullD, workW, prep, coef, cropped);
    const bool healed = (healSeamless && prep.halo == 0u);
    if (healed)
    {
        HealEditorHeightPeriodicSeams(cropped, prep.fitW, prep.fitH);
    }
    ResampleCroppedHeightField(cropped, prep, dstW, dstH, prep.halo > 0u || healed, outHeight);
}

void ExtractPbrFusionHeightUnnormalized(const EditorAiTensorNchw &pred, const EditorAiLotusPrep &prep,
                                        uint32_t dstW, uint32_t dstH,
                                        std::vector<float> &outHeight)
{
    ExtractPbrFusionHeightCore(pred, prep, dstW, dstH, false, outHeight);
}
} // namespace

void ExtractEditorPbrFusionHeight(const EditorAiTensorNchw &pred, const EditorAiLotusPrep &prep,
                                  uint32_t dstW, uint32_t dstH, std::vector<float> &outHeight,
                                  bool healSeamless)
{
    ExtractPbrFusionHeightCore(pred, prep, dstW, dstH, healSeamless, outHeight);
    NormalizePercentile01(outHeight);
}

void ApplyEditorHeightBilateralSmoothAxes(const std::vector<float> &srcHeight, uint32_t width,
                                          uint32_t height, float smoothStrength, bool wrapX,
                                          bool wrapY, std::vector<float> &outHeight)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0u || height == 0u || srcHeight.size() != pixels)
    {
        outHeight.clear();
        return;
    }
    const float clamped = std::clamp(smoothStrength, 0.0f, 1.0f);
    if (!(clamped > 1e-4f))
    {
        outHeight = srcHeight;
        return;
    }

    const BilateralKernelTables tbl = BuildBilateralKernel(clamped);
    const std::vector<uint32_t> xMap = BuildBilateralCoordMap(width, tbl.radius, wrapX);
    const std::vector<uint32_t> yMap = BuildBilateralCoordMap(height, tbl.radius, wrapY);

    outHeight.resize(pixels);
    for (uint32_t y = 0u; y < height; y++)
    {
        const size_t row = size_t(y) * width;
        for (uint32_t x = 0u; x < width; x++)
        {
            outHeight[row + x] = FilterBilateralPixel(srcHeight, width, tbl, xMap, yMap, x, y);
        }
    }
}

void ApplyEditorHeightBilateralSmooth(const std::vector<float> &srcHeight, uint32_t width,
                                      uint32_t height, float smoothStrength, bool seamless,
                                      std::vector<float> &outHeight)
{
    ApplyEditorHeightBilateralSmoothAxes(srcHeight, width, height, smoothStrength, seamless,
                                         seamless, outHeight);
}

void ComputeMacroDiffuseLuminanceAxes(const std::vector<uint8_t> &diffuseRgba, uint32_t width,
                                      uint32_t height, bool wrapX, bool wrapY,
                                      std::vector<float> &outMacroLuma)
{
    const size_t pixels = size_t(width) * size_t(height);
    std::vector<float> rawLuma(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        rawLuma[i] = RgbLuminance01(diffuseRgba[i * 4u + 0u], diffuseRgba[i * 4u + 1u],
                                    diffuseRgba[i * 4u + 2u]);
    }

    const int blurRadius =
        std::clamp(int(std::lround(double(std::min(width, height)) / 48.0)), 2, 16);
    std::vector<float> pass1;
    BoxBlurScalarPassAxes(rawLuma, width, height, blurRadius, wrapX, wrapY, pass1);
    BoxBlurScalarPassAxes(pass1, width, height, blurRadius, wrapX, wrapY, outMacroLuma);
}

void ApplyEditorHeightIntensityBlendConfigured(const std::vector<float> &heightMap,
                                               const std::vector<uint8_t> &diffuseRgba,
                                               uint32_t width, uint32_t height,
                                               const EditorAiIntensityBlendParams &params,
                                               std::vector<float> &outHeight)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0u || height == 0u || heightMap.size() != pixels ||
        diffuseRgba.size() != pixels * 4u)
    {
        outHeight.clear();
        return;
    }

    const float blend = std::clamp(params.intensityBlend, 0.0f, 0.6f);
    if (!(blend > 1e-4f))
    {
        outHeight = heightMap;
        return;
    }

    std::vector<float> macroLuma;
    ComputeMacroDiffuseLuminanceAxes(diffuseRgba, width, height, params.wrapX, params.wrapY,
                                     macroLuma);

    std::vector<float> sorted = macroLuma;
    std::sort(sorted.begin(), sorted.end());
    const float lo = sorted[(sorted.size() - 1u) / 100u];
    const float hi = sorted[((sorted.size() - 1u) * 99u) / 100u];
    const float span = hi - lo;
    const float macroWeight = std::clamp((span - 0.02f) / 0.06f, 0.0f, 1.0f);
    const float effBlend = blend * macroWeight;
    if (!(effBlend > 1e-4f))
    {
        outHeight = heightMap;
        return;
    }

    const float invSpan = 1.0f / std::max(span, 1e-4f);
    outHeight.resize(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        const float baseH = std::clamp(heightMap[i], 0.0f, 1.0f);
        const float macroNorm = std::clamp((macroLuma[i] - lo) * invSpan, 0.0f, 1.0f);
        outHeight[i] = std::clamp((1.0f - effBlend) * baseH + effBlend * macroNorm, 0.0f, 1.0f);
    }
    if (!params.preserveScale)
    {
        NormalizePercentile01(outHeight);
    }
}

void ApplyEditorHeightIntensityBlend(const std::vector<float> &heightMap,
                                     const std::vector<uint8_t> &diffuseRgba, uint32_t width,
                                     uint32_t height, float intensityBlend,
                                     std::vector<float> &outHeight, bool seamless)
{
    const EditorAiIntensityBlendParams cfg{ intensityBlend, seamless, seamless, false };
    ApplyEditorHeightIntensityBlendConfigured(heightMap, diffuseRgba, width, height, cfg,
                                              outHeight);
}

void BuildEditorAdjustedHeightFieldAndRgba(const std::vector<float> &smoothedHeight,
                                           uint32_t width, uint32_t height, bool invertHeight,
                                           const EditorAiToneParams &tone,
                                           std::vector<float> &outAdjHeight,
                                           std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0u || height == 0u || smoothedHeight.size() != pixels)
    {
        outAdjHeight.clear();
        outRgba.clear();
        return;
    }
    const float gain = std::clamp(tone.contrastGain, 0.2f, 3.0f);
    const float bias = std::clamp(tone.biasThreshold, -0.5f, 0.8f);
    outAdjHeight.resize(pixels);
    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        const float clamped = std::clamp(smoothedHeight[i], 0.0f, 1.0f);
        const float baseH = invertHeight ? (1.0f - clamped) : clamped;
        const float adj = std::clamp((baseH - 0.5f) * gain + 0.5f + bias, 0.0f, 1.0f);
        outAdjHeight[i] = adj;
        const uint8_t v = FloatToByte(adj);
        outRgba[i * 4u + 0u] = v;
        outRgba[i * 4u + 1u] = v;
        outRgba[i * 4u + 2u] = v;
        outRgba[i * 4u + 3u] = 255u;
    }
}

namespace
{
bool DispatchAiPredictionBackend(const EditorAiInferenceRequest &activeReq,
                                 const std::filesystem::path &workerExe,
                                 const std::filesystem::path &modelPath,
                                 const std::atomic<bool> *cancelRequested,
                                 EditorAiInferenceResult &res)
{
    if (activeReq.backend == EditorAiBackend::StableDelight)
    {
        return RunDelightPredictionPipeline(activeReq, workerExe, modelPath, cancelRequested, res);
    }
    if (activeReq.backend == EditorAiBackend::RealPlksrPbrify)
    {
        return RunRealPlksrUpscalePipeline(activeReq, workerExe, modelPath, cancelRequested, res);
    }
    return RunPbrFusionPredictionPipeline(activeReq, workerExe, modelPath, cancelRequested, res);
}
} // namespace

namespace
{
void SynthesizeGlossForInferenceResult(const EditorAiInferenceRequest &normReq,
                                       EditorAiInferenceResult &res)
{
    std::vector<std::vector<uint8_t>> stripDiffuses;
    std::vector<size_t> stripCardinalIndices;
    for (size_t k = 0; k < 4u; k++)
    {
        const EditorAiStripOutput &st = res.refStrips[k];
        if (!st.present || st.width == 0u || st.height == 0u ||
            st.heightField.size() != size_t(st.width) * size_t(st.height) || st.gridCell < 0 ||
            st.gridCell >= 9 || !normReq.neighborGrid[size_t(st.gridCell)].HasDiffuse())
        {
            continue;
        }
        const EditorAiRefTextureBuffers &nb = normReq.neighborGrid[size_t(st.gridCell)];
        const float uvRect[4] = { st.cropU0, st.cropV0, st.cropU1, st.cropV1 };
        stripDiffuses.emplace_back();
        ExtractEditorSubRectRgba(nb.diffuseRgba, nb.diffuseWidth, nb.diffuseHeight, uvRect,
                                 st.width, st.height, stripDiffuses.back());
        stripCardinalIndices.push_back(k);
    }

    if (stripCardinalIndices.empty())
    {
        SynthesizeEditorGlossFromDiffuseAndHeight(normReq.diffuseRgba, res.rawHeight, normReq.width,
                                                  normReq.height, res.rawColorRgba);
        return;
    }

    std::vector<EditorAiGlossStripSlice> stripSlices;
    stripSlices.reserve(stripCardinalIndices.size());
    for (size_t idx = 0; idx < stripCardinalIndices.size(); idx++)
    {
        const EditorAiStripOutput &st = res.refStrips[stripCardinalIndices[idx]];
        stripSlices.push_back({ &stripDiffuses[idx], &st.heightField, st.width, st.height });
    }
    const EditorAiGlossStripSlice targetSlice{
        &normReq.diffuseRgba, &res.rawHeight, normReq.width, normReq.height
    };
    std::vector<std::vector<uint8_t>> stripGlosses;
    SynthesizeEditorGlossGroupFromDiffuseAndHeight(targetSlice, stripSlices, res.rawColorRgba,
                                                   stripGlosses);
    for (size_t idx = 0; idx < stripCardinalIndices.size() && idx < stripGlosses.size(); idx++)
    {
        res.refStrips[stripCardinalIndices[idx]].colorRgba = std::move(stripGlosses[idx]);
    }
    MirrorFirstActiveStripToLegacyResult(res);
}
} // namespace

namespace
{
bool ResolveAiWorkerAndModelPaths(const EditorAiInferenceRequest &normReq,
                                  std::filesystem::path &outWorker,
                                  std::filesystem::path &outModel, std::string &outErr)
{
    outWorker = FindEditorAiWorkerExecutable(normReq.exeDir);
    if (outWorker.empty())
    {
        outErr = "AI inference worker missing (expected quakeray_ai_worker next to quakerayeditor).";
        return false;
    }
    outModel = ResolveEditorAiModelPath(normReq.backend, normReq.exeDir, normReq.modelsDir);
    if (outModel.empty())
    {
        outErr = std::string("Missing GGUF model: ") +
                 EditorAiBackendModelFilename(normReq.backend) + " in " +
                 DefaultEditorAiModelsDir().string();
        return false;
    }
    return true;
}
EditorAiInferenceResult RunLocalGgufInference(const EditorAiInferenceRequest &normReq,
                                              const std::atomic<bool> *cancelRequested)
{
    EditorAiInferenceResult res;
    res.mapKind = normReq.mapKind;
    std::filesystem::path workerExe;
    std::filesystem::path modelPath;
    if (!ResolveAiWorkerAndModelPaths(normReq, workerExe, modelPath, res.errorMessage))
    {
        return res;
    }

    EditorAiInferenceRequest preparedStorage;
    const bool skipPrep =
        normReq.backend == EditorAiBackend::StableDelight ||
        normReq.backend == EditorAiBackend::RealPlksrPbrify ||
        normReq.mapKind == EditorAiMapKind::Delight || normReq.mapKind == EditorAiMapKind::Upscale;
    const EditorAiInferenceRequest &activeReq =
        skipPrep ? normReq : SelectPreparedAiRequest(normReq, preparedStorage);

    res.ok =
        DispatchAiPredictionBackend(activeReq, workerExe, modelPath, cancelRequested, res);
    if (!res.ok)
    {
        return res;
    }
    if (res.outputWidth == 0u || res.outputHeight == 0u)
    {
        res.outputWidth = normReq.width;
        res.outputHeight = normReq.height;
    }
    if (normReq.mapKind == EditorAiMapKind::Gloss)
    {
        SynthesizeGlossForInferenceResult(normReq, res);
    }
    return res;
}
} // namespace

EditorAiInferenceResult RunEditorAiTextureInference(const EditorAiInferenceRequest &req,
                                                    const std::atomic<bool> *cancelRequested)
{
    EditorAiInferenceResult res;
    res.mapKind = req.mapKind;
    const bool allowEmptyDiffuse =
        (EditorAiProviderSupportsGenerationWithoutReference(req.provider) &&
         req.mapKind == EditorAiMapKind::Upscale && !req.useReference);
    const size_t expectedBytes = size_t(req.width) * size_t(req.height) * 4u;
    if (!allowEmptyDiffuse &&
        (req.width == 0 || req.height == 0 || req.diffuseRgba.size() != expectedBytes))
    {
        res.errorMessage = "Invalid diffuse texture buffer.";
        return res;
    }
    if (req.mapKind == EditorAiMapKind::Emissive)
    {
        BuildLocalEmissiveMap(req.diffuseRgba, req.width, req.height, res.rawColorRgba);
        res.outputWidth = req.width;
        res.outputHeight = req.height;
        res.providerLabel = "Native C++";
        res.ok = true;
        return res;
    }

    EditorAiInferenceRequest normReq = req;
    PopulateEditorAiLegacyRefIntoGrid(normReq);
    if (normReq.provider == EditorAiProvider::GeminiApi &&
        normReq.mapKind != EditorAiMapKind::Delight)
    {
        return RunEditorAiGeminiInference(normReq, cancelRequested);
    }
    return RunLocalGgufInference(normReq, cancelRequested);
}

void ExtractEditorHeightFromRgba(const std::vector<uint8_t> &rgba, uint32_t srcWidth,
                                 uint32_t srcHeight, uint32_t dstWidth, uint32_t dstHeight,
                                 std::vector<float> &outHeight)
{
    outHeight.clear();
    if (srcWidth == 0 || srcHeight == 0 || dstWidth == 0 || dstHeight == 0 ||
        rgba.size() != size_t(srcWidth) * size_t(srcHeight) * 4u)
    {
        return;
    }

    const size_t pixels = size_t(dstWidth) * size_t(dstHeight);
    outHeight.resize(pixels);

    if (srcWidth == dstWidth && srcHeight == dstHeight)
    {
        for (size_t i = 0; i < pixels; i++)
        {
            outHeight[i] =
                RgbLuminance01(rgba[i * 4u + 0u], rgba[i * 4u + 1u], rgba[i * 4u + 2u]);
        }
        return;
    }

    for (uint32_t y = 0; y < dstHeight; y++)
    {
        const float v = (float(y) + 0.5f) / float(dstHeight);
        for (uint32_t x = 0; x < dstWidth; x++)
        {
            const float u = (float(x) + 0.5f) / float(dstWidth);
            float sample[4] = {};
            SampleRgbaBilinear(rgba.data(), srcWidth, srcHeight, u, v, sample);
            outHeight[size_t(y) * dstWidth + x] =
                (0.2126f * sample[0] + 0.7152f * sample[1] + 0.0722f * sample[2]) / 255.0f;
        }
    }
}

void ResizeEditorRgbaBilinear(const std::vector<uint8_t> &srcRgba, uint32_t srcWidth,
                              uint32_t srcHeight, uint32_t dstWidth, uint32_t dstHeight,
                              std::vector<uint8_t> &outRgba)
{
    outRgba.clear();
    if (srcWidth == 0 || srcHeight == 0 || dstWidth == 0 || dstHeight == 0 ||
        srcRgba.size() != size_t(srcWidth) * size_t(srcHeight) * 4u)
    {
        return;
    }
    if (srcWidth == dstWidth && srcHeight == dstHeight)
    {
        outRgba = srcRgba;
        return;
    }

    outRgba.resize(size_t(dstWidth) * size_t(dstHeight) * 4u);
    for (uint32_t y = 0; y < dstHeight; y++)
    {
        const float v = (float(y) + 0.5f) / float(dstHeight);
        for (uint32_t x = 0; x < dstWidth; x++)
        {
            const float u = (float(x) + 0.5f) / float(dstWidth);
            float sample[4] = {};
            SampleRgbaBilinear(srcRgba.data(), srcWidth, srcHeight, u, v, sample);
            uint8_t *dst = outRgba.data() + (size_t(y) * dstWidth + x) * 4u;
            for (int c = 0; c < 4; c++)
            {
                dst[c] = uint8_t(std::clamp(std::lround(sample[c]), 0l, 255l));
            }
        }
    }
}

namespace
{
void CopyLegacySeamBorder(const EditorAiNormalParams &params, uint32_t width, uint32_t height,
                          EditorAiSeamBorders &outBorders)
{
    if (outBorders.hasLeft || outBorders.hasRight || outBorders.hasTop || outBorders.hasBottom ||
        params.referenceEdge == EditorAiReferenceEdge::None || params.refSeamBorderHeight.empty())
    {
        return;
    }
    if (params.referenceEdge == EditorAiReferenceEdge::Left &&
        params.refSeamBorderHeight.size() == height)
    {
        outBorders.hasLeft = true;
        outBorders.left = params.refSeamBorderHeight;
    }
    else if (params.referenceEdge == EditorAiReferenceEdge::Right &&
             params.refSeamBorderHeight.size() == height)
    {
        outBorders.hasRight = true;
        outBorders.right = params.refSeamBorderHeight;
    }
    else if (params.referenceEdge == EditorAiReferenceEdge::Top &&
             params.refSeamBorderHeight.size() == width)
    {
        outBorders.hasTop = true;
        outBorders.top = params.refSeamBorderHeight;
    }
    else if (params.referenceEdge == EditorAiReferenceEdge::Bottom &&
             params.refSeamBorderHeight.size() == width)
    {
        outBorders.hasBottom = true;
        outBorders.bottom = params.refSeamBorderHeight;
    }
}

uint8_t ComputeNormalCardinalMask(const EditorAiSeamBorders &borders, EditorAiReferenceEdge refEdge)
{
    uint8_t mask = 0u;
    if (borders.hasLeft || refEdge == EditorAiReferenceEdge::Left)
        mask |= kEditorAiCardinalLeft;
    if (borders.hasRight || refEdge == EditorAiReferenceEdge::Right)
        mask |= kEditorAiCardinalRight;
    if (borders.hasTop || refEdge == EditorAiReferenceEdge::Top)
        mask |= kEditorAiCardinalTop;
    if (borders.hasBottom || refEdge == EditorAiReferenceEdge::Bottom)
        mask |= kEditorAiCardinalBottom;
    return mask;
}

void ResolveEffectiveNormalBorders(const EditorAiNormalParams &params, uint32_t width,
                                 uint32_t height, EditorAiSeamBorders &outBorders,
                                 uint8_t &outCardinalMask)
{
    outBorders = params.seamBorders;
    CopyLegacySeamBorder(params, width, height, outBorders);
    outCardinalMask = ComputeNormalCardinalMask(outBorders, params.referenceEdge);
}
} // namespace

void BuildEditorNormalMapFromHeight(const std::vector<float> &heightMap, uint32_t width,
                                    uint32_t height, const std::vector<uint8_t> *diffuseRgba,
                                    const EditorAiNormalParams &params,
                                    std::vector<uint8_t> &outNormalRgba)
{
    outNormalRgba.clear();
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || heightMap.size() != pixels)
    {
        return;
    }

    std::vector<float> field(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        const float h = std::clamp(heightMap[i], 0.0f, 1.0f);
        field[i] = params.invertHeight ? (1.0f - h) : h;
    }
    AddDiffuseMicroDetailField(width, height, diffuseRgba, params, field);
    outNormalRgba.resize(pixels * 4u);

    EditorAiSeamBorders effectiveBorders;
    uint8_t cardinalMask = 0u;
    ResolveEffectiveNormalBorders(params, width, height, effectiveBorders, cardinalMask);
    bool wrapX = false;
    bool wrapY = false;
    ResolveEditorAiSeamlessAxesMask(params.seamless, cardinalMask, wrapX, wrapY);

    const float scale = 4.0f * std::clamp(params.strength, 0.05f, 6.0f);
    const float ySign = params.invertY ? 1.0f : -1.0f;
    const ScalarFieldView fieldView{ field, width, height, wrapX, wrapY, &effectiveBorders };
    for (int y = 0; y < int(height); y++)
    {
        for (int x = 0; x < int(width); x++)
        {
            float dhdx = 0.0f;
            float dhdy = 0.0f;
            ComputeScharrSlopeAt(fieldView, x, y, dhdx, dhdy);
            WriteNormalizedNormalPixel(-dhdx * scale, ySign * dhdy * scale, 1.0f,
                                       outNormalRgba.data() + (size_t(y) * width + size_t(x)) * 4u);
        }
    }
}

namespace
{
void UnpackTangentNormalXy01(const std::vector<uint8_t> &rgba, size_t pixels,
                              std::vector<float> &outNx01, std::vector<float> &outNy01)
{
    outNx01.resize(pixels);
    outNy01.resize(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        const uint8_t *p = rgba.data() + i * 4u;
        const float nx = (float(p[0]) - 128.0f) / 127.0f;
        const float ny = (float(p[1]) - 128.0f) / 127.0f;
        const float nz = std::max(0.05f, (float(p[2]) - 128.0f) / 127.0f);
        const float invLen = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
        outNx01[i] = std::clamp(0.5f * (nx * invLen) + 0.5f, 0.0f, 1.0f);
        outNy01[i] = std::clamp(0.5f * (ny * invLen) + 0.5f, 0.0f, 1.0f);
    }
}

void ReconstructUnitNormalFromXy01(float nx01, float ny01, float &outNx, float &outNy,
                                   float &outNz)
{
    float nx = 2.0f * nx01 - 1.0f;
    float ny = 2.0f * ny01 - 1.0f;
    const float lenSq = nx * nx + ny * ny;
    if (lenSq > 0.98f)
    {
        const float s = std::sqrt(0.98f / lenSq);
        nx *= s;
        ny *= s;
    }
    const float nz = std::sqrt(std::max(0.02f, 1.0f - std::min(nx * nx + ny * ny, 0.98f)));
    const float invLen = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
    outNx = nx * invLen;
    outNy = ny * invLen;
    outNz = nz * invLen;
}

void BuildDiffuseHighPassField(const std::vector<uint8_t> *diffuseRgba, uint32_t width,
                               uint32_t height, float microDetail, bool wrapX, bool wrapY,
                               std::vector<float> &outField)
{
    outField.clear();
    const size_t pixels = size_t(width) * size_t(height);
    if (diffuseRgba == nullptr || diffuseRgba->size() != pixels * 4u || !(microDetail > 1e-4f))
    {
        return;
    }
    std::vector<float> luma(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        luma[i] = RgbLuminance01((*diffuseRgba)[i * 4u + 0u], (*diffuseRgba)[i * 4u + 1u],
                                 (*diffuseRgba)[i * 4u + 2u]);
    }
    std::vector<float> blurred;
    BoxBlurScalarPassAxes(luma, width, height, 2, wrapX, wrapY, blurred);
    outField.resize(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        outField[i] = microDetail * (luma[i] - blurred[i]);
    }
}
} // namespace

void SanitizeEditorTangentNormalMapAxes(const EditorAiNormalSanitizeInput &in,
                                        std::vector<uint8_t> &outNormalRgba)
{
    outNormalRgba.clear();
    const size_t srcPixels = size_t(in.srcWidth) * size_t(in.srcHeight);
    const size_t dstPixels = size_t(in.dstWidth) * size_t(in.dstHeight);
    if (in.srcWidth == 0u || in.srcHeight == 0u || in.dstWidth == 0u || in.dstHeight == 0u ||
        in.srcRgba.size() != srcPixels * 4u)
    {
        return;
    }

    std::vector<uint8_t> resized;
    ResizeEditorRgbaBilinear(in.srcRgba, in.srcWidth, in.srcHeight, in.dstWidth, in.dstHeight,
                             resized);
    if (resized.size() != dstPixels * 4u)
    {
        return;
    }

    std::vector<float> nx01;
    std::vector<float> ny01;
    UnpackTangentNormalXy01(resized, dstPixels, nx01, ny01);
    if (in.seamless && (in.wrapX || in.wrapY))
    {
        HealEditorHeightPeriodicSeamsAxes(nx01, in.dstWidth, in.dstHeight, in.wrapX, in.wrapY);
        HealEditorHeightPeriodicSeamsAxes(ny01, in.dstWidth, in.dstHeight, in.wrapX, in.wrapY);
    }

    outNormalRgba.resize(dstPixels * 4u);
    for (size_t i = 0; i < dstPixels; i++)
    {
        float nx = 0.0f;
        float ny = 0.0f;
        float nz = 1.0f;
        ReconstructUnitNormalFromXy01(nx01[i], ny01[i], nx, ny, nz);
        WriteNormalizedNormalPixel(nx, ny, nz, outNormalRgba.data() + i * 4u);
    }
}

void ApplyEditorNormalPostProcessAxes(const EditorAiNormalPostProcessInput &in,
                                      std::vector<uint8_t> &outNormalRgba)
{
    outNormalRgba.clear();
    const size_t pixels = size_t(in.width) * size_t(in.height);
    if (in.width == 0u || in.height == 0u || in.rawNormalRgba.size() != pixels * 4u)
    {
        return;
    }

    std::vector<float> nx01;
    std::vector<float> ny01;
    UnpackTangentNormalXy01(in.rawNormalRgba, pixels, nx01, ny01);
    if (in.params.directSmooth > 1e-4f)
    {
        std::vector<float> smX;
        std::vector<float> smY;
        ApplyEditorHeightBilateralSmoothAxes(nx01, in.width, in.height, in.params.directSmooth,
                                             in.wrapX, in.wrapY, smX);
        ApplyEditorHeightBilateralSmoothAxes(ny01, in.width, in.height, in.params.directSmooth,
                                             in.wrapX, in.wrapY, smY);
        nx01 = std::move(smX);
        ny01 = std::move(smY);
    }

    std::vector<float> microField;
    BuildDiffuseHighPassField(in.diffuseRgba, in.width, in.height, in.params.directMicroDetail,
                              in.wrapX, in.wrapY, microField);
    const bool hasMicro = (microField.size() == pixels);
    const ScalarFieldView microView{ microField, in.width, in.height, in.wrapX, in.wrapY, nullptr };

    const float strength = std::clamp(in.params.strength, 0.05f, 6.0f);
    const float microScale = 4.0f * strength;
    const float microXSign = in.params.invert ? 1.0f : -1.0f;
    const float microYSign = (in.params.invertY != in.params.invert) ? 1.0f : -1.0f;

    outNormalRgba.resize(pixels * 4u);
    for (uint32_t y = 0u; y < in.height; y++)
    {
        for (uint32_t x = 0u; x < in.width; x++)
        {
            const size_t i = size_t(y) * in.width + x;
            float nx = 0.0f;
            float ny = 0.0f;
            float nz = 1.0f;
            ReconstructUnitNormalFromXy01(nx01[i], ny01[i], nx, ny, nz);
            float sx = (nx / nz) * strength * (in.params.invert ? -1.0f : 1.0f);
            float sy = (ny / nz) * strength * ((in.params.invert != in.params.invertY) ? -1.0f : 1.0f);
            if (hasMicro)
            {
                float dhdx = 0.0f;
                float dhdy = 0.0f;
                ComputeScharrSlopeAt(microView, int(x), int(y), dhdx, dhdy);
                sx += microXSign * dhdx * microScale;
                sy += microYSign * dhdy * microScale;
            }
            WriteNormalizedNormalPixel(sx, sy, 1.0f, outNormalRgba.data() + i * 4u);
        }
    }
}

void BuildEditorHeightPreviewRgba(const std::vector<float> &heightMap, uint32_t width,
                                  uint32_t height, bool invertHeight,
                                  std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || heightMap.size() != pixels)
    {
        outRgba.clear();
        return;
    }

    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        const float h = invertHeight ? (1.0f - heightMap[i]) : heightMap[i];
        const uint8_t v = FloatToByte(h);
        outRgba[i * 4u + 0u] = v;
        outRgba[i * 4u + 1u] = v;
        outRgba[i * 4u + 2u] = v;
        outRgba[i * 4u + 3u] = 255u;
    }
}

void BuildEditorNormalLitPreviewRgba(const std::vector<uint8_t> &diffuseRgba,
                                     const std::vector<uint8_t> &normalRgba, uint32_t width,
                                     uint32_t height, float lightAngleDeg,
                                     std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || diffuseRgba.size() != pixels * 4u ||
        normalRgba.size() != pixels * 4u)
    {
        outRgba.clear();
        return;
    }

    float l[3] = {};
    ComputeLightDirection(lightAngleDeg, l);
    float hVec[3] = { l[0], l[1], l[2] + 1.0f };
    const float hInv = 1.0f / std::sqrt(hVec[0] * hVec[0] + hVec[1] * hVec[1] + hVec[2] * hVec[2]);
    hVec[0] *= hInv;
    hVec[1] *= hInv;
    hVec[2] *= hInv;

    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        const uint8_t *d = diffuseRgba.data() + i * 4u;
        const uint8_t *n = normalRgba.data() + i * 4u;
        float nx = (float(n[0]) - 128.0f) / 127.0f;
        float ny = (float(n[1]) - 128.0f) / 127.0f;
        float nz = std::max(0.05f, (float(n[2]) - 128.0f) / 127.0f);
        const float invN = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
        nx *= invN;
        ny *= invN;
        nz *= invN;

        const float ndl = std::max(0.0f, nx * l[0] + ny * l[1] + nz * l[2]);
        const float ndh = std::max(0.0f, nx * hVec[0] + ny * hVec[1] + nz * hVec[2]);
        const float spec = 0.32f * std::pow(ndh, 28.0f);
        const float lightMul = 0.22f + 0.85f * ndl;

        for (int c = 0; c < 3; c++)
        {
            const float lit = (float(d[c]) / 255.0f) * lightMul + spec;
            outRgba[i * 4u + size_t(c)] = FloatToByte(lit);
        }
        outRgba[i * 4u + 3u] = 255u;
    }
}

void SynthesizeEditorGlossFromDiffuseAndHeight(const std::vector<uint8_t> &diffuseRgba,
                                               const std::vector<float> &height, uint32_t width,
                                               uint32_t heightPx, std::vector<uint8_t> &outGlossRgba)
{
    SynthesizeGlossFromDiffuseAndHeight(diffuseRgba, height, width, heightPx, outGlossRgba);
}

void SynthesizeEditorGlossPairFromDiffuseAndHeight(const EditorAiGlossPairInput &in,
                                                   std::vector<uint8_t> &outTargetGlossRgba,
                                                   std::vector<uint8_t> &outRefGlossRgba)
{
    outTargetGlossRgba.clear();
    outRefGlossRgba.clear();
    const size_t targetPx = size_t(in.targetW) * size_t(in.targetH);
    const size_t refPx = size_t(in.refW) * size_t(in.refH);
    if (targetPx == 0u || in.targetDiffuseRgba.size() < targetPx * 4u)
    {
        return;
    }
    if (refPx == 0u || in.refStripDiffuseRgba.size() < refPx * 4u)
    {
        SynthesizeGlossFromDiffuseAndHeight(in.targetDiffuseRgba, in.targetHeight, in.targetW,
                                            in.targetH, outTargetGlossRgba);
        return;
    }

    std::vector<float> rawTarget;
    std::vector<float> rawRef;
    ComputeRawGlossValues(in.targetDiffuseRgba, in.targetHeight, in.targetW, in.targetH, rawTarget);
    ComputeRawGlossValues(in.refStripDiffuseRgba, in.refStripHeight, in.refW, in.refH, rawRef);

    std::vector<float> combined;
    combined.reserve(rawTarget.size() + rawRef.size());
    combined.insert(combined.end(), rawTarget.begin(), rawTarget.end());
    combined.insert(combined.end(), rawRef.begin(), rawRef.end());

    float pLo = 0.0f;
    float span = 0.0f;
    float normStrength = 0.0f;
    ComputeGlossRangeStats(combined, pLo, span, normStrength);
    EncodeGlossRgbaFromRaw(rawTarget, pLo, span, normStrength, outTargetGlossRgba);
    EncodeGlossRgbaFromRaw(rawRef, pLo, span, normStrength, outRefGlossRgba);
}

void SynthesizeEditorGlossGroupFromDiffuseAndHeight(const EditorAiGlossStripSlice &target,
                                                    const std::vector<EditorAiGlossStripSlice> &strips,
                                                    std::vector<uint8_t> &outTargetGloss,
                                                    std::vector<std::vector<uint8_t>> &outStripGlosses)
{
    outTargetGloss.clear();
    outStripGlosses.clear();
    const size_t targetPx = size_t(target.width) * size_t(target.heightPx);
    if (targetPx == 0u || target.diffuseRgba == nullptr || target.height == nullptr ||
        target.diffuseRgba->size() < targetPx * 4u)
    {
        return;
    }

    std::vector<float> rawTarget;
    ComputeRawGlossValues(*target.diffuseRgba, *target.height, target.width, target.heightPx,
                          rawTarget);
    std::vector<float> combined = rawTarget;

    std::vector<std::vector<float>> rawStrips(strips.size());
    for (size_t k = 0; k < strips.size(); k++)
    {
        const EditorAiGlossStripSlice &s = strips[k];
        const size_t spx = size_t(s.width) * size_t(s.heightPx);
        if (spx == 0u || s.diffuseRgba == nullptr || s.height == nullptr ||
            s.diffuseRgba->size() < spx * 4u)
        {
            continue;
        }
        ComputeRawGlossValues(*s.diffuseRgba, *s.height, s.width, s.heightPx, rawStrips[k]);
        combined.insert(combined.end(), rawStrips[k].begin(), rawStrips[k].end());
    }

    float pLo = 0.0f;
    float span = 0.0f;
    float normStrength = 0.0f;
    ComputeGlossRangeStats(combined, pLo, span, normStrength);
    EncodeGlossRgbaFromRaw(rawTarget, pLo, span, normStrength, outTargetGloss);

    outStripGlosses.resize(strips.size());
    for (size_t k = 0; k < strips.size(); k++)
    {
        if (!rawStrips[k].empty())
        {
            EncodeGlossRgbaFromRaw(rawStrips[k], pLo, span, normStrength, outStripGlosses[k]);
        }
    }
}

void ApplyEditorGlossAdjustments(const std::vector<uint8_t> &rawRgba, uint32_t width,
                                 uint32_t height, const EditorAiToneParams &tone,
                                 std::vector<uint8_t> &outGlossRgba)
{
    EditorAiPbrGlossParams params;
    params.tone = tone;
    ApplyEditorGlossPostProcess(rawRgba, width, height, true, params, outGlossRgba);
}

void ApplyEditorGlossPostProcessAxes(const std::vector<uint8_t> &rawRgba, uint32_t width,
                                     uint32_t height, bool wrapX, bool wrapY,
                                     const EditorAiPbrGlossParams &params,
                                     std::vector<uint8_t> &outGlossRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || rawRgba.size() != pixels * 4u)
    {
        outGlossRgba.clear();
        return;
    }

    std::vector<float> field(pixels);
    for (size_t i = 0; i < pixels; i++)
    {
        field[i] = RgbLuminance01(rawRgba[i * 4u + 0u], rawRgba[i * 4u + 1u], rawRgba[i * 4u + 2u]);
    }
    if (params.smooth > 1e-4f)
    {
        std::vector<float> smoothed;
        ApplyEditorHeightBilateralSmoothAxes(field, width, height, params.smooth, wrapX, wrapY,
                                             smoothed);
        field = std::move(smoothed);
    }

    const float gain = std::clamp(params.tone.contrastGain, 0.1f, 4.0f);
    const float bias = std::clamp(params.tone.biasThreshold, -1.0f, 1.0f);
    outGlossRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        const float lum = params.invert ? (1.0f - field[i]) : field[i];
        const uint8_t v = FloatToByte((lum - 0.5f) * gain + 0.5f + bias);
        outGlossRgba[i * 4u + 0u] = v;
        outGlossRgba[i * 4u + 1u] = v;
        outGlossRgba[i * 4u + 2u] = v;
        outGlossRgba[i * 4u + 3u] = 255u;
    }
}

void ApplyEditorGlossPostProcess(const std::vector<uint8_t> &rawRgba, uint32_t width,
                                 uint32_t height, bool seamless,
                                 const EditorAiPbrGlossParams &params,
                                 std::vector<uint8_t> &outGlossRgba)
{
    ApplyEditorGlossPostProcessAxes(rawRgba, width, height, seamless, seamless, params,
                                    outGlossRgba);
}

void BuildEditorGlossSpecularPreviewRgba(const std::vector<uint8_t> &diffuseRgba,
                                         const std::vector<uint8_t> &glossRgba, uint32_t width,
                                         uint32_t height, float lightAngleDeg,
                                         std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || diffuseRgba.size() != pixels * 4u ||
        glossRgba.size() != pixels * 4u)
    {
        outRgba.clear();
        return;
    }

    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float rad = lightAngleDeg * kDegToRad;
    const float dx = std::cos(rad);
    const float dy = std::sin(rad);

    outRgba.resize(pixels * 4u);
    for (uint32_t y = 0; y < height; y++)
    {
        const float ny = (float(y) + 0.5f) / float(height) * 2.0f - 1.0f;
        for (uint32_t x = 0; x < width; x++)
        {
            const float nx = (float(x) + 0.5f) / float(width) * 2.0f - 1.0f;
            const float align = std::clamp(0.55f + 0.45f * (nx * dx + ny * dy), 0.0f, 1.0f);
            const size_t i = size_t(y) * width + x;
            const float gloss = float(glossRgba[i * 4u]) / 255.0f;
            const float shininess = 4.0f + gloss * 72.0f;
            const float highlight = (0.08f + 0.92f * gloss) * std::pow(align, shininess * 0.14f);

            for (int c = 0; c < 3; c++)
            {
                const float base = (float(diffuseRgba[i * 4u + size_t(c)]) / 255.0f) * 0.65f;
                outRgba[i * 4u + size_t(c)] = FloatToByte(base + highlight * 0.85f);
            }
            outRgba[i * 4u + 3u] = 255u;
        }
    }
}

void ApplyEditorEmissiveAdjustments(const std::vector<uint8_t> &rawRgba, uint32_t width,
                                    uint32_t height, const EditorAiToneParams &tone,
                                    std::vector<uint8_t> &outEmissiveRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || rawRgba.size() != pixels * 4u)
    {
        outEmissiveRgba.clear();
        return;
    }

    const float gain = std::clamp(tone.contrastGain, 0.1f, 4.0f);
    const float bias = std::clamp(tone.biasThreshold, -0.5f, 0.9f);
    const float floorCut = std::max(0.0f, bias);
    const float lift = std::max(0.0f, -bias);
    outEmissiveRgba.resize(pixels * 4u);

    for (size_t i = 0; i < pixels; i++)
    {
        const uint8_t *src = rawRgba.data() + i * 4u;
        const float maxChan = float(std::max({ src[0], src[1], src[2] })) / 255.0f;
        if (maxChan <= floorCut)
        {
            outEmissiveRgba[i * 4u + 0u] = 0u;
            outEmissiveRgba[i * 4u + 1u] = 0u;
            outEmissiveRgba[i * 4u + 2u] = 0u;
            outEmissiveRgba[i * 4u + 3u] = 255u;
            continue;
        }

        const float denom = std::max(1e-4f, 1.0f - floorCut);
        const float maskGain =
            ((maxChan - floorCut) / denom + lift) * gain / std::max(maxChan, 1e-4f);
        for (int c = 0; c < 3; c++)
        {
            outEmissiveRgba[i * 4u + size_t(c)] = FloatToByte((float(src[c]) / 255.0f) * maskGain);
        }
        outEmissiveRgba[i * 4u + 3u] = 255u;
    }
}

void BuildEditorEmissiveCompositePreviewRgba(const std::vector<uint8_t> &diffuseRgba,
                                             const std::vector<uint8_t> &emissiveRgba,
                                             uint32_t width, uint32_t height,
                                             std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || diffuseRgba.size() != pixels * 4u ||
        emissiveRgba.size() != pixels * 4u)
    {
        outRgba.clear();
        return;
    }

    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        for (int c = 0; c < 3; c++)
        {
            const float d = (float(diffuseRgba[i * 4u + size_t(c)]) / 255.0f) * 0.35f;
            const float e = float(emissiveRgba[i * 4u + size_t(c)]) / 255.0f;
            outRgba[i * 4u + size_t(c)] = FloatToByte(d + e);
        }
        outRgba[i * 4u + 3u] = 255u;
    }
}

void ApplyEditorDelightAdjustments(const std::vector<uint8_t> &diffuseRgba,
                                   const std::vector<uint8_t> &rawDelitRgba, uint32_t width,
                                   uint32_t height, const EditorAiDelightParams &params,
                                   std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || diffuseRgba.size() != pixels * 4u ||
        rawDelitRgba.size() != pixels * 4u)
    {
        outRgba.clear();
        return;
    }

    const float strength = std::clamp(params.strength, 0.0f, 1.0f);
    const float detailPreserve = std::clamp(params.detailPreserve, 0.0f, 1.0f);

    std::vector<float> origRgb;
    std::vector<float> origBlur;
    if (detailPreserve > 1e-4f)
    {
        origRgb.resize(pixels * 3u);
        for (size_t i = 0; i < pixels; i++)
        {
            origRgb[i * 3u + 0u] = float(diffuseRgba[i * 4u + 0u]) / 255.0f;
            origRgb[i * 3u + 1u] = float(diffuseRgba[i * 4u + 1u]) / 255.0f;
            origRgb[i * 3u + 2u] = float(diffuseRgba[i * 4u + 2u]) / 255.0f;
        }
        SmoothRgb3x3Pass(origRgb, width, height, params.seamless, origBlur);
    }

    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        const float origLum = RgbLuminance01(diffuseRgba[i * 4u + 0u], diffuseRgba[i * 4u + 1u],
                                             diffuseRgba[i * 4u + 2u]);
        const float delitLum = RgbLuminance01(rawDelitRgba[i * 4u + 0u], rawDelitRgba[i * 4u + 1u],
                                              rawDelitRgba[i * 4u + 2u]);
        // Reduce detail re-injection where bright highlights were stripped so glare stays cleanly removed.
        const float glareAtten =
            1.0f - std::clamp((origLum - delitLum) * 4.0f, 0.0f, 0.85f);
        for (size_t c = 0; c < 3u; c++)
        {
            const float d0 = float(diffuseRgba[i * 4u + c]) / 255.0f;
            const float d1 = float(rawDelitRgba[i * 4u + c]) / 255.0f;
            float val = d0 + strength * (d1 - d0);
            if (!origBlur.empty())
            {
                const float detail = d0 - origBlur[i * 3u + c];
                val += detailPreserve * strength * glareAtten * detail;
            }
            outRgba[i * 4u + c] = FloatToByte(val);
        }
        outRgba[i * 4u + 3u] = diffuseRgba[i * 4u + 3u];
    }
}

void BuildEditorDelightRemovedGlarePreviewRgba(const std::vector<uint8_t> &diffuseRgba,
                                               const std::vector<uint8_t> &delitRgba,
                                               uint32_t width, uint32_t height,
                                               std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || diffuseRgba.size() != pixels * 4u ||
        delitRgba.size() != pixels * 4u)
    {
        outRgba.clear();
        return;
    }

    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        for (size_t c = 0; c < 3u; c++)
        {
            const float d0 = float(diffuseRgba[i * 4u + c]) / 255.0f;
            const float d1 = float(delitRgba[i * 4u + c]) / 255.0f;
            outRgba[i * 4u + c] = FloatToByte(std::abs(d0 - d1) * 2.0f);
        }
        outRgba[i * 4u + 3u] = 255u;
    }
}

namespace
{
void BoxDownsample2xRgba(const std::vector<uint8_t> &rawRgba, uint32_t rawW, uint32_t rawH,
                         std::vector<uint8_t> &outRgba, uint32_t &outW, uint32_t &outH)
{
    outW = rawW / 2u;
    outH = rawH / 2u;
    outRgba.resize(size_t(outW) * size_t(outH) * 4u);
    for (uint32_t y = 0u; y < outH; y++)
    {
        const uint32_t sy = y * 2u;
        for (uint32_t x = 0u; x < outW; x++)
        {
            const uint32_t sx = x * 2u;
            const uint8_t *p00 = rawRgba.data() + (size_t(sy) * rawW + sx) * 4u;
            const uint8_t *p10 = rawRgba.data() + (size_t(sy) * rawW + sx + 1u) * 4u;
            const uint8_t *p01 = rawRgba.data() + (size_t(sy + 1u) * rawW + sx) * 4u;
            const uint8_t *p11 = rawRgba.data() + (size_t(sy + 1u) * rawW + sx + 1u) * 4u;
            uint8_t *dst = outRgba.data() + (size_t(y) * outW + x) * 4u;
            for (int c = 0; c < 4; c++)
            {
                dst[c] = uint8_t(
                    (uint32_t(p00[c]) + uint32_t(p10[c]) + uint32_t(p01[c]) + uint32_t(p11[c]) +
                     2u) /
                    4u);
            }
        }
    }
}

void ApplyUpscaleUnsharpPass(uint32_t outW, uint32_t outH, bool seamless, float sharpen,
                             std::vector<uint8_t> &outRgba)
{
    if (!(sharpen > 1e-4f))
    {
        return;
    }
    const size_t outPixels = size_t(outW) * size_t(outH);
    std::vector<float> workRgb(outPixels * 3u);
    for (size_t i = 0; i < outPixels; i++)
    {
        workRgb[i * 3u + 0u] = float(outRgba[i * 4u + 0u]) / 255.0f;
        workRgb[i * 3u + 1u] = float(outRgba[i * 4u + 1u]) / 255.0f;
        workRgb[i * 3u + 2u] = float(outRgba[i * 4u + 2u]) / 255.0f;
    }
    std::vector<float> blurredRgb;
    SmoothRgb3x3Pass(workRgb, outW, outH, seamless, blurredRgb);
    const float sharpAmt = sharpen * 0.6f;
    for (size_t i = 0; i < outPixels; i++)
    {
        for (size_t c = 0; c < 3u; c++)
        {
            const float v = workRgb[i * 3u + c];
            outRgba[i * 4u + c] = FloatToByte(v + sharpAmt * (v - blurredRgb[i * 3u + c]));
        }
    }
}

void BlendUpscaledWithOriginal(const EditorAiUpscaleInput &in, uint32_t outW, uint32_t outH,
                               float strength, std::vector<uint8_t> &outRgba)
{
    if (!(strength < 0.999f) || in.origW == 0u || in.origH == 0u ||
        in.origDiffuseRgba.size() != size_t(in.origW) * size_t(in.origH) * 4u)
    {
        return;
    }
    std::vector<uint8_t> baseResized;
    ResizeEditorRgbaBilinear(in.origDiffuseRgba, in.origW, in.origH, outW, outH, baseResized);
    const size_t outPixels = size_t(outW) * size_t(outH);
    for (size_t i = 0; i < outPixels; i++)
    {
        for (size_t c = 0; c < 3u; c++)
        {
            const float o = float(baseResized[i * 4u + c]) / 255.0f;
            const float u = float(outRgba[i * 4u + c]) / 255.0f;
            outRgba[i * 4u + c] = FloatToByte(o + strength * (u - o));
        }
    }
}
} // namespace

void ApplyEditorUpscaleAdjustments(const EditorAiUpscaleInput &in,
                                   const EditorAiUpscaleParams &params,
                                   std::vector<uint8_t> &outRgba, uint32_t &outW, uint32_t &outH)
{
    const bool validOrig =
        (in.origW > 0u && in.origH > 0u &&
         in.origDiffuseRgba.size() == size_t(in.origW) * size_t(in.origH) * 4u);
    const bool explicitlyEmptyOrig =
        (in.origW == 0u && in.origH == 0u && in.origDiffuseRgba.empty());
    if ((!validOrig && !explicitlyEmptyOrig) || in.rawW == 0u || in.rawH == 0u ||
        in.rawUpscaledRgba.size() != size_t(in.rawW) * size_t(in.rawH) * 4u)
    {
        outRgba.clear();
        outW = 0u;
        outH = 0u;
        return;
    }

    if (params.outputScale == 2 && in.rawW >= 2u && in.rawH >= 2u)
    {
        BoxDownsample2xRgba(in.rawUpscaledRgba, in.rawW, in.rawH, outRgba, outW, outH);
    }
    else
    {
        outW = in.rawW;
        outH = in.rawH;
        outRgba = in.rawUpscaledRgba;
    }

    ApplyUpscaleUnsharpPass(outW, outH, params.seamless, std::clamp(params.sharpen, 0.0f, 1.0f),
                            outRgba);
    BlendUpscaledWithOriginal(in, outW, outH, std::clamp(params.strength, 0.0f, 1.0f), outRgba);
}

void BuildEditorUpscaleComparePreviewRgba(const std::vector<uint8_t> &origDiffuseRgba,
                                          uint32_t origW, uint32_t origH,
                                          const std::vector<uint8_t> &upscaledRgba, uint32_t outW,
                                          uint32_t outH, std::vector<uint8_t> &outRgba)
{
    if (origW == 0u || origH == 0u || outW == 0u || outH == 0u ||
        origDiffuseRgba.size() != size_t(origW) * size_t(origH) * 4u ||
        upscaledRgba.size() != size_t(outW) * size_t(outH) * 4u)
    {
        outRgba.clear();
        return;
    }

    std::vector<uint8_t> origResized;
    ResizeEditorRgbaBilinear(origDiffuseRgba, origW, origH, outW, outH, origResized);
    const size_t pixels = size_t(outW) * size_t(outH);
    outRgba.resize(pixels * 4u);
    const uint32_t splitX = outW / 2u;
    for (uint32_t y = 0u; y < outH; y++)
    {
        for (uint32_t x = 0u; x < outW; x++)
        {
            const size_t idx = (size_t(y) * outW + x) * 4u;
            if (x == splitX || (splitX > 0u && x == splitX - 1u))
            {
                outRgba[idx + 0u] = 245u;
                outRgba[idx + 1u] = 245u;
                outRgba[idx + 2u] = 245u;
                outRgba[idx + 3u] = 255u;
                continue;
            }
            const std::vector<uint8_t> &src = (x < splitX) ? origResized : upscaledRgba;
            outRgba[idx + 0u] = src[idx + 0u];
            outRgba[idx + 1u] = src[idx + 1u];
            outRgba[idx + 2u] = src[idx + 2u];
            outRgba[idx + 3u] = 255u;
        }
    }
}

void BuildEditorUpscaleDetailPreviewRgba(const std::vector<uint8_t> &origDiffuseRgba,
                                         uint32_t origW, uint32_t origH,
                                         const std::vector<uint8_t> &upscaledRgba, uint32_t outW,
                                         uint32_t outH, std::vector<uint8_t> &outRgba)
{
    if (origW == 0u || origH == 0u || outW == 0u || outH == 0u ||
        origDiffuseRgba.size() != size_t(origW) * size_t(origH) * 4u ||
        upscaledRgba.size() != size_t(outW) * size_t(outH) * 4u)
    {
        outRgba.clear();
        return;
    }

    std::vector<uint8_t> origResized;
    ResizeEditorRgbaBilinear(origDiffuseRgba, origW, origH, outW, outH, origResized);
    const size_t pixels = size_t(outW) * size_t(outH);
    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        for (size_t c = 0; c < 3u; c++)
        {
            const float o = float(origResized[i * 4u + c]) / 255.0f;
            const float u = float(upscaledRgba[i * 4u + c]) / 255.0f;
            outRgba[i * 4u + c] = FloatToByte(0.5f + 2.0f * (u - o));
        }
        outRgba[i * 4u + 3u] = 255u;
    }
}

void PreprocessEditorAiDiffuse(const std::vector<uint8_t> &diffuseRgba, uint32_t width,
                               uint32_t height, const EditorAiDiffusePrepParams &params,
                               std::vector<uint8_t> &outRgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || diffuseRgba.size() != pixels * 4u)
    {
        outRgba.clear();
        return;
    }

    const float flatten = std::clamp(params.flattenLighting, 0.0f, 1.0f);
    const float smooth = std::clamp(params.preSmooth, 0.0f, 1.0f);
    if (!(flatten > 1e-4f) && !(smooth > 1e-4f))
    {
        outRgba = diffuseRgba;
        return;
    }

    std::vector<float> rgb(pixels * 3u);
    for (size_t i = 0; i < pixels; i++)
    {
        rgb[i * 3u + 0u] = float(diffuseRgba[i * 4u + 0u]) / 255.0f;
        rgb[i * 3u + 1u] = float(diffuseRgba[i * 4u + 1u]) / 255.0f;
        rgb[i * 3u + 2u] = float(diffuseRgba[i * 4u + 2u]) / 255.0f;
    }

    ApplyPreSmoothRgb(width, height, params, rgb);
    ApplyFlattenLightingRgb(width, height, params, rgb);

    outRgba.resize(pixels * 4u);
    for (size_t i = 0; i < pixels; i++)
    {
        outRgba[i * 4u + 0u] = FloatToByte(rgb[i * 3u + 0u]);
        outRgba[i * 4u + 1u] = FloatToByte(rgb[i * 3u + 1u]);
        outRgba[i * 4u + 2u] = FloatToByte(rgb[i * 3u + 2u]);
        outRgba[i * 4u + 3u] = diffuseRgba[i * 4u + 3u];
    }
}

bool WriteEditorRgbaTga(const std::filesystem::path &path, uint32_t width, uint32_t height,
                        const std::vector<uint8_t> &rgba)
{
    const size_t pixels = size_t(width) * size_t(height);
    if (width == 0 || height == 0 || width > 65535u || height > 65535u ||
        rgba.size() != pixels * 4u)
    {
        return false;
    }

    std::error_code ec;
    if (path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec)
        {
            return false;
        }
    }

    std::vector<uint8_t> bytes(18u + pixels * 4u, 0u);
    bytes[2] = 2u;
    bytes[12] = uint8_t(width & 0xFFu);
    bytes[13] = uint8_t((width >> 8u) & 0xFFu);
    bytes[14] = uint8_t(height & 0xFFu);
    bytes[15] = uint8_t((height >> 8u) & 0xFFu);
    bytes[16] = 32u;
    bytes[17] = 0x08u;

    uint8_t *dst = bytes.data() + 18u;
    for (uint32_t row = 0; row < height; row++)
    {
        const uint32_t srcY = height - 1u - row;
        const uint8_t *srcRow = rgba.data() + size_t(srcY) * width * 4u;
        for (uint32_t x = 0; x < width; x++)
        {
            dst[0] = srcRow[x * 4u + 2u];
            dst[1] = srcRow[x * 4u + 1u];
            dst[2] = srcRow[x * 4u + 0u];
            dst[3] = srcRow[x * 4u + 3u];
            dst += 4;
        }
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        return false;
    }
    out.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
    return out.good();
}

const char *EditorAiMapKindSubdir(EditorAiMapKind kind)
{
    switch (kind)
    {
    case EditorAiMapKind::Normals:
        return "normal_map";
    case EditorAiMapKind::Height:
        return "height_map";
    case EditorAiMapKind::Gloss:
        return "gloss_map";
    case EditorAiMapKind::Emissive:
        return "emissive_map";
    case EditorAiMapKind::Delight:
        return "delit_map";
    case EditorAiMapKind::Upscale:
        return "diffuse_map";
    }
    return "normal_map";
}

std::string BuildGeneratedTextureRelativePath(const std::string &materialName, EditorAiMapKind kind)
{
    static constexpr std::string_view kInvalidChars = ":*?\"<>| ";
    std::string stem = LowerAscii(materialName);
    for (char &ch : stem)
    {
        if (ch == '\\')
        {
            ch = '/';
        }
        else if (kInvalidChars.find(ch) != std::string_view::npos)
        {
            ch = '_';
        }
    }
    while (stem.rfind("./", 0) == 0)
    {
        stem.erase(0, 2);
    }
    while (!stem.empty() && stem.front() == '/')
    {
        stem.erase(stem.begin());
    }
    if (stem.rfind("textures/", 0) == 0)
    {
        stem.erase(0, 9);
    }
    const size_t dot = stem.find_last_of('.');
    const size_t slash = stem.find_last_of('/');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
    {
        stem.resize(dot);
    }
    if (stem.empty())
    {
        stem = "material";
    }
    return std::string("textures/upscaled/") + EditorAiMapKindSubdir(kind) + "/" + stem + "_" +
           EditorAiMapKindId(kind) + ".tga";
}
