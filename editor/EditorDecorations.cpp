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

#include "EditorDecorations.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

std::string Lowercase(std::string_view text)
{
    std::string lowered(text);
    for (char &c : lowered)
    {
        if (c >= 'A' && c <= 'Z')
        {
            c = char(c - 'A' + 'a');
        }
    }
    return lowered;
}

bool IsSpace(char c)
{
    return c == ' ' || c == '\t';
}

size_t LeadingWhitespace(std::string_view line)
{
    size_t count = 0;
    while (count < line.size() && IsSpace(line[count]))
    {
        count++;
    }
    return count;
}

bool IsBodyLine(std::string_view line)
{
    if (line.empty() || IsSpace(line[0]))
    {
        return true;
    }
    return line[0] == '\r' || line[0] == '\n';
}

std::string_view KeyOf(std::string_view line)
{
    const size_t start = LeadingWhitespace(line);
    if (start >= line.size() || line[start] == '#' || line[start] == '-')
    {
        return {};
    }

    size_t end = start;
    while (end < line.size() && (std::isalnum(uint8_t(line[end])) || line[end] == '_'))
    {
        end++;
    }
    if (end == start || end >= line.size() || line[end] != ':')
    {
        return {};
    }
    return line.substr(start, end - start);
}

std::string_view ItemKeyOf(std::string_view line)
{
    const size_t start = LeadingWhitespace(line);
    if (start >= line.size() || line[start] != '-')
    {
        return {};
    }
    return KeyOf(line.substr(start + 1));
}

std::string_view ValueOf(std::string_view line)
{
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos)
    {
        return {};
    }
    size_t start = colon + 1;
    while (start < line.size() && IsSpace(line[start]))
    {
        start++;
    }
    size_t end = start;
    while (end < line.size() && line[end] != '\r' && line[end] != '\n')
    {
        if (line[end] == '#' && (end == start || IsSpace(line[end - 1])))
        {
            break;
        }
        end++;
    }
    while (end > start && IsSpace(line[end - 1]))
    {
        end--;
    }
    return line.substr(start, end - start);
}

std::string TrimmedLine(std::string_view line)
{
    size_t end = line.size();
    while (end > 0 && (line[end - 1] == '\r' || line[end - 1] == '\n'))
    {
        end--;
    }
    return std::string(line.substr(0, end));
}

std::string FormatFloat(float value)
{
    char buffer[32];
    const float clean = (std::fabs(value) < 1.0e-5f) ? 0.0f : value;
    std::snprintf(buffer, sizeof(buffer), "%.6g", double(clean));
    return buffer;
}

std::string FormatVector(const float v[3])
{
    return FormatFloat(v[0]) + " " + FormatFloat(v[1]) + " " + FormatFloat(v[2]);
}

float FloatOf(std::string_view value, float fallback)
{
    const std::string text(value);
    char *end = nullptr;
    const float parsed = std::strtof(text.c_str(), &end);
    return (end == text.c_str() || !std::isfinite(parsed)) ? fallback : parsed;
}

int32_t IntOf(std::string_view value, int32_t fallback)
{
    const std::string text(value);
    char *end = nullptr;
    const long parsed = std::strtol(text.c_str(), &end, 10);
    return end == text.c_str() ? fallback : int32_t(parsed);
}

bool BoolOf(std::string_view value, bool fallback)
{
    const std::string lower = Lowercase(value);
    if (lower == "true" || lower == "1" || lower == "yes")
    {
        return true;
    }
    if (lower == "false" || lower == "0" || lower == "no")
    {
        return false;
    }
    return fallback;
}

std::string TextOf(std::string_view value)
{
    std::string text(value);
    if (text.size() >= 2 && (text.front() == '"' || text.front() == '\'') &&
        text.back() == text.front())
    {
        text = text.substr(1, text.size() - 2);
    }
    return Lowercase(text) == "none" ? std::string() : text;
}

void ParseVector(std::string_view value, float out[3])
{
    const std::string text(value);
    std::sscanf(text.c_str(), "%f %f %f", &out[0], &out[1], &out[2]);
}

struct TextLine
{
    size_t offset = 0;
    size_t length = 0;

    std::string_view View(const std::string &text) const
    {
        return std::string_view(text.data() + offset, length);
    }
};

std::vector<TextLine> SplitLines(const std::string &text)
{
    std::vector<TextLine> lines;
    size_t start = 0;
    for (size_t i = 0; i < text.size(); i++)
    {
        if (text[i] == '\n')
        {
            lines.push_back({ start, i - start + 1 });
            start = i + 1;
        }
    }
    if (start < text.size())
    {
        lines.push_back({ start, text.size() - start });
    }
    return lines;
}

struct SubBlock
{
    std::string key;
    size_t head = 0;
    size_t first = 0;
    size_t last = 0;
};

struct DecorationEntryBlock
{
    EditorModelDecoration model;
    std::vector<std::string> extra;
};

size_t SectionEnd(const std::vector<TextLine> &lines, const std::string &text, size_t head)
{
    size_t end = head + 1;
    while (end < lines.size() && IsBodyLine(lines[end].View(text)))
    {
        end++;
    }
    return end;
}

size_t SectionChildIndent(const std::vector<TextLine> &lines, const std::string &text, size_t first,
                          size_t last)
{
    size_t indent = 0;
    for (size_t i = first; i < last; i++)
    {
        const std::string_view line = lines[i].View(text);
        if (KeyOf(line).empty())
        {
            continue;
        }
        const size_t current = LeadingWhitespace(line);
        if (indent == 0 || current < indent)
        {
            indent = current;
        }
    }
    return indent == 0 ? 2 : indent;
}

std::vector<SubBlock> SectionBlocks(const std::vector<TextLine> &lines, const std::string &text,
                                    size_t first, size_t last)
{
    const size_t indent = SectionChildIndent(lines, text, first, last);
    std::vector<SubBlock> blocks;
    size_t i = first;

    while (i < last)
    {
        const std::string_view line = lines[i].View(text);
        const std::string key = Lowercase(KeyOf(line));
        if (key.empty() || LeadingWhitespace(line) != indent)
        {
            i++;
            continue;
        }

        SubBlock block;
        block.key = key;
        block.head = i;
        block.first = i + 1;
        size_t end = block.first;

        while (end < last)
        {
            const std::string_view body = lines[end].View(text);
            if (!IsBodyLine(body))
            {
                break;
            }
            if (LeadingWhitespace(body) <= indent && !KeyOf(body).empty())
            {
                break;
            }
            end++;
        }

        block.last = end;
        blocks.push_back(std::move(block));
        i = end;
    }
    return blocks;
}

void ApplyDecorationField(std::string_view key, std::string_view value, std::string_view line,
                          EditorModelDecoration &out, std::vector<std::string> &extra)
{
    if (key == "name")
    {
        out.name = TextOf(value);
    }
    else if (key == "model")
    {
        out.model = NormalizeEditorAssetPath(TextOf(value));
    }
    else if (key == "origin")
    {
        ParseVector(value, out.origin);
    }
    else if (key == "angles")
    {
        ParseVector(value, out.angles);
    }
    else if (key == "scale")
    {
        out.scale = ClampEditorDecorationScale(FloatOf(value, out.scale));
    }
    else if (key == "skin")
    {
        out.skin = std::max(0, IntOf(value, out.skin));
    }
    else if (key == "frame")
    {
        out.frame = std::max(0, IntOf(value, out.frame));
    }
    else if (key == "animate")
    {
        out.animate = BoolOf(value, out.animate);
    }
    else if (key == "fps")
    {
        const float parsed = FloatOf(value, out.fps);
        out.fps = parsed > 0.0f ? std::clamp(parsed, 0.1f, 240.0f) : 0.0f;
    }
    else if (key == "enabled")
    {
        out.enabled = BoolOf(value, out.enabled);
    }
    else
    {
        extra.push_back(TrimmedLine(line));
    }
}

std::vector<DecorationEntryBlock> ParseDecorationEntries(const std::vector<TextLine> &lines,
                                                         const std::string &text,
                                                         const SubBlock &block)
{
    std::vector<DecorationEntryBlock> entries;
    size_t i = block.first;

    while (i < block.last)
    {
        const std::string_view headLine = lines[i].View(text);
        const std::string firstKey = Lowercase(ItemKeyOf(headLine));
        if (firstKey.empty())
        {
            i++;
            continue;
        }

        DecorationEntryBlock entry;
        ApplyDecorationField(firstKey, ValueOf(headLine), headLine, entry.model, entry.extra);
        const size_t indent = LeadingWhitespace(headLine);
        i++;

        while (i < block.last)
        {
            const std::string_view line = lines[i].View(text);
            if (!ItemKeyOf(line).empty() || !IsBodyLine(line))
            {
                break;
            }
            if (LeadingWhitespace(line) <= indent && !KeyOf(line).empty())
            {
                break;
            }
            const std::string key = Lowercase(KeyOf(line));
            if (!key.empty())
            {
                ApplyDecorationField(key, ValueOf(line), line, entry.model, entry.extra);
            }
            i++;
        }

        entries.push_back(std::move(entry));
    }

    return entries;
}

std::string RenderDecorationEntry(const EditorModelDecoration &dec,
                                  const std::vector<std::string> &extra, size_t childIndent)
{
    const std::string head(childIndent + 2, ' ');
    const std::string field(childIndent + 4, ' ');
    std::string text;

    if (!dec.name.empty())
    {
        text += head + "- name: " + dec.name + "\n";
        text += field + "model: " + dec.model + "\n";
    }
    else
    {
        text += head + "- model: " + dec.model + "\n";
    }

    text += field + "origin: " + FormatVector(dec.origin) + "\n";
    text += field + "angles: " + FormatVector(dec.angles) + "\n";
    text += field + "scale: " + FormatFloat(ClampEditorDecorationScale(dec.scale)) + "\n";
    text += field + "skin: " + std::to_string(std::max(0, dec.skin)) + "\n";
    text += field + "frame: " + std::to_string(std::max(0, dec.frame)) + "\n";
    text += field + "animate: " + (dec.animate ? "true" : "false") + "\n";
    if (dec.fps > 0.0f)
    {
        text += field + "fps: " + FormatFloat(dec.fps) + "\n";
    }
    text += field + "enabled: " + (dec.enabled ? "true" : "false") + "\n";

    for (const std::string &line : extra)
    {
        text += line + "\n";
    }
    return text;
}

std::vector<std::string> ClaimMatchingOldExtra(const EditorModelDecoration &dec,
                                               const std::vector<DecorationEntryBlock> &oldEntries,
                                               std::vector<bool> &used)
{
    int fallback = -1;
    for (size_t i = 0; i < oldEntries.size(); i++)
    {
        if (used[i] || Lowercase(oldEntries[i].model.model) != Lowercase(dec.model))
        {
            continue;
        }
        if (!dec.name.empty() && oldEntries[i].model.name == dec.name)
        {
            used[i] = true;
            return oldEntries[i].extra;
        }
        if (fallback < 0 && oldEntries[i].model.origin[0] == dec.origin[0] &&
            oldEntries[i].model.origin[1] == dec.origin[1] &&
            oldEntries[i].model.origin[2] == dec.origin[2])
        {
            fallback = int(i);
        }
    }
    if (fallback >= 0)
    {
        used[size_t(fallback)] = true;
        return oldEntries[size_t(fallback)].extra;
    }
    return {};
}

bool WriteMergedModelsBlock(const std::vector<EditorModelDecoration> &models,
                            const std::vector<DecorationEntryBlock> &oldEntries,
                            size_t childIndent, bool includeEmpty, std::string &merged)
{
    if (!models.empty())
    {
        merged += std::string(childIndent, ' ') + "models:\n";
        std::vector<bool> used(oldEntries.size(), false);
        for (const EditorModelDecoration &dec : models)
        {
            const std::vector<std::string> extra = ClaimMatchingOldExtra(dec, oldEntries, used);
            merged += RenderDecorationEntry(dec, extra, childIndent);
        }
        return true;
    }
    if (includeEmpty)
    {
        merged += std::string(childIndent, ' ') + "models: []\n";
        return true;
    }
    return false;
}

size_t RewriteMatchedLevelSection(const std::vector<TextLine> &lines, const std::string &text,
                                  size_t head, const std::vector<EditorModelDecoration> &models,
                                  bool includeEmpty, std::string &merged)
{
    merged += lines[head].View(text);
    const size_t end = SectionEnd(lines, text, head);
    const size_t childIndent = SectionChildIndent(lines, text, head + 1, end);
    const std::vector<SubBlock> blocks = SectionBlocks(lines, text, head + 1, end);

    const SubBlock *oldModels = nullptr;
    for (const SubBlock &b : blocks)
    {
        if (b.key == "models")
        {
            oldModels = &b;
            break;
        }
    }

    const std::vector<DecorationEntryBlock> oldEntries =
        oldModels != nullptr ? ParseDecorationEntries(lines, text, *oldModels)
                             : std::vector<DecorationEntryBlock>{};

    bool modelsWritten = false;
    size_t cursor = head + 1;
    while (cursor < end)
    {
        const SubBlock *block = nullptr;
        for (const SubBlock &cand : blocks)
        {
            if (cand.head == cursor)
            {
                block = &cand;
                break;
            }
        }
        if (block == nullptr)
        {
            merged += lines[cursor].View(text);
            cursor++;
            continue;
        }
        if (block->key == "models")
        {
            modelsWritten =
                WriteMergedModelsBlock(models, oldEntries, childIndent, includeEmpty, merged);
        }
        else
        {
            for (size_t i = block->head; i < block->last; i++)
            {
                merged += lines[i].View(text);
            }
        }
        cursor = block->last;
    }

    if (!modelsWritten)
    {
        WriteMergedModelsBlock(models, {}, childIndent, includeEmpty, merged);
    }
    return end;
}

void MultiplyMatrix3x3(const float a[3][3], const float b[3][3], float out[3][3])
{
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            out[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c];
        }
    }
}

void BuildAxisAngleRotation3x3(const float unitAxis[3], float angleDegrees, float out[3][3])
{
    const float len =
        std::sqrt(unitAxis[0] * unitAxis[0] + unitAxis[1] * unitAxis[1] + unitAxis[2] * unitAxis[2]);
    const float ax = len > 1e-6f ? unitAxis[0] / len : 0.0f;
    const float ay = len > 1e-6f ? unitAxis[1] / len : 0.0f;
    const float az = len > 1e-6f ? unitAxis[2] / len : 1.0f;

    const float rad = angleDegrees * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float t = 1.0f - c;

    out[0][0] = c + ax * ax * t;
    out[0][1] = ax * ay * t - az * s;
    out[0][2] = ax * az * t + ay * s;
    out[1][0] = ay * ax * t + az * s;
    out[1][1] = c + ay * ay * t;
    out[1][2] = ay * az * t - ax * s;
    out[2][0] = az * ax * t - ay * s;
    out[2][1] = az * ay * t + ax * s;
    out[2][2] = c + az * az * t;
}

double DeterministicSeedPhase01(uint32_t seed)
{
    uint32_t x = seed * 0x9E3779B1u + 0x85EBCA6Bu;
    x ^= x >> 13;
    x *= 0xC2B2AE35u;
    x ^= x >> 16;
    return double(x & 0xFFFFFFu) / double(0x1000000u);
}

void AccumulateVerticesBounds(const EditorModelDecoration &dec, const float rot[3][3],
                              const std::vector<QrVertex> &verts, const float center[3],
                              float scale, bool &hasPoint, float outMin[3], float outMax[3])
{
    for (const QrVertex &v : verts)
    {
        const float lx = (v.position[0] + center[0]) * scale;
        const float ly = (v.position[1] + center[1]) * scale;
        const float lz = (v.position[2] + center[2]) * scale;
        const float world[3] = {
            dec.origin[0] + rot[0][0] * lx + rot[0][1] * ly + rot[0][2] * lz,
            dec.origin[1] + rot[1][0] * lx + rot[1][1] * ly + rot[1][2] * lz,
            dec.origin[2] + rot[2][0] * lx + rot[2][1] * ly + rot[2][2] * lz,
        };
        for (int axis = 0; axis < 3; axis++)
        {
            outMin[axis] = hasPoint ? std::min(outMin[axis], world[axis]) : world[axis];
            outMax[axis] = hasPoint ? std::max(outMax[axis], world[axis]) : world[axis];
        }
        hasPoint = true;
    }
}

bool RayIntersectsAabb(const float origin[3], const float dir[3], const float bmin[3],
                       const float bmax[3], float &outDist)
{
    float tMin = 0.0f;
    float tMax = 1e30f;

    for (int axis = 0; axis < 3; axis++)
    {
        if (std::fabs(dir[axis]) < 1.0e-7f)
        {
            if (origin[axis] < bmin[axis] || origin[axis] > bmax[axis])
            {
                return false;
            }
            continue;
        }
        const float inv = 1.0f / dir[axis];
        float t0 = (bmin[axis] - origin[axis]) * inv;
        float t1 = (bmax[axis] - origin[axis]) * inv;
        if (t0 > t1)
        {
            std::swap(t0, t1);
        }
        tMin = std::max(tMin, t0);
        tMax = std::min(tMax, t1);
        if (tMin > tMax)
        {
            return false;
        }
    }

    outDist = tMin;
    return true;
}

} // namespace

bool EditorDecorationsDocument::Load(const std::string &path, std::string &error)
{
    m_text.clear();
    m_exists = false;
    error.clear();

    if (path.empty())
    {
        return true;
    }

    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
    {
        return true;
    }

    if (!std::filesystem::is_regular_file(path, ec))
    {
        error = "cannot read " + path;
        return false;
    }

    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        error = "cannot read " + path;
        return false;
    }

    std::ostringstream ss;
    ss << file.rdbuf();
    m_text = ss.str();
    if (!m_text.empty() && m_text.back() != '\n')
    {
        m_text += '\n';
    }
    m_exists = true;
    return true;
}

bool EditorDecorationsDocument::LoadFromText(std::string text)
{
    m_text = std::move(text);
    if (!m_text.empty() && m_text.back() != '\n')
    {
        m_text += '\n';
    }
    m_exists = true;
    return true;
}

EditorDecorationsDocument::ReadResult
EditorDecorationsDocument::ReadLevel(const std::string &level) const
{
    ReadResult result;
    const std::vector<TextLine> lines = SplitLines(m_text);
    const std::string key = Lowercase(level);

    for (size_t head = 0; head < lines.size(); head++)
    {
        const std::string_view line = lines[head].View(m_text);
        if (LeadingWhitespace(line) != 0 || Lowercase(KeyOf(line)) != key)
        {
            continue;
        }

        result.present = true;
        const size_t end = SectionEnd(lines, m_text, head);
        for (const SubBlock &block : SectionBlocks(lines, m_text, head + 1, end))
        {
            if (block.key != "models")
            {
                continue;
            }
            result.hasModels = true;
            for (const DecorationEntryBlock &entry : ParseDecorationEntries(lines, m_text, block))
            {
                if (!entry.model.model.empty())
                {
                    result.models.push_back(entry.model);
                }
            }
        }
        return result;
    }

    return result;
}

std::string RenderEditorLevelModelsSection(const std::string &level,
                                           const std::vector<EditorModelDecoration> &models,
                                           bool includeEmpty)
{
    if (models.empty() && !includeEmpty)
    {
        return {};
    }

    std::string text = level + ":\n";
    if (!models.empty())
    {
        text += "  models:\n";
        for (const EditorModelDecoration &dec : models)
        {
            text += RenderDecorationEntry(dec, {}, 2);
        }
    }
    else
    {
        text += "  models: []\n";
    }
    return text;
}

std::string EditorDecorationsDocument::WriteMerged(const std::string &level,
                                                   const std::vector<EditorModelDecoration> &models,
                                                   bool includeEmpty) const
{
    const std::vector<TextLine> lines = SplitLines(m_text);
    const std::string key = Lowercase(level);
    std::string merged;
    bool found = false;

    for (size_t head = 0; head < lines.size();)
    {
        const std::string_view line = lines[head].View(m_text);
        if (LeadingWhitespace(line) != 0 || Lowercase(KeyOf(line)) != key)
        {
            merged += line;
            head++;
            continue;
        }
        found = true;
        head = RewriteMatchedLevelSection(lines, m_text, head, models, includeEmpty, merged);
    }

    if (!found && (!models.empty() || includeEmpty))
    {
        if (merged.empty() && !m_exists)
        {
            merged = "# QuakeRay level models\n\n";
        }
        else if (!merged.empty())
        {
            if (merged.back() != '\n')
            {
                merged += '\n';
            }
            merged += '\n';
        }
        merged += RenderEditorLevelModelsSection(level, models, includeEmpty);
    }

    return merged;
}

float ClampEditorDecorationScale(float scale)
{
    if (!std::isfinite(scale))
    {
        return 1.0f;
    }
    return std::clamp(scale, 0.05f, 10.0f);
}

void BuildEditorDecorationRotation3x3(const float anglesDeg[3], float outRot[3][3])
{
    const float pitch = -anglesDeg[0] * kDegToRad;
    const float yaw = anglesDeg[1] * kDegToRad;
    const float roll = anglesDeg[2] * kDegToRad;

    const float cy = std::cos(yaw);
    const float sy = std::sin(yaw);
    const float cp = std::cos(pitch);
    const float sp = std::sin(pitch);
    const float cr = std::cos(roll);
    const float sr = std::sin(roll);

    outRot[0][0] = cy * cp;
    outRot[0][1] = cy * sp * sr - sy * cr;
    outRot[0][2] = cy * sp * cr + sy * sr;
    outRot[1][0] = sy * cp;
    outRot[1][1] = sy * sp * sr + cy * cr;
    outRot[1][2] = sy * sp * cr - cy * sr;
    outRot[2][0] = -sp;
    outRot[2][1] = cp * sr;
    outRot[2][2] = cp * cr;
}

void ExtractEditorDecorationAnglesDeg3x3(const float rot[3][3], float outAnglesDeg[3])
{
    const float sp = std::clamp(-rot[2][0], -1.0f, 1.0f);
    const float pitchRad = std::asin(sp);
    float rollRad = 0.0f;
    float yawRad = 0.0f;

    if (std::fabs(rot[2][0]) < 0.9999f)
    {
        rollRad = std::atan2(rot[2][1], rot[2][2]);
        yawRad = std::atan2(rot[1][0], rot[0][0]);
    }
    else
    {
        rollRad = std::atan2(-rot[1][2], rot[1][1]);
        yawRad = 0.0f;
    }

    outAnglesDeg[0] = -pitchRad * kRadToDeg;
    outAnglesDeg[1] = yawRad * kRadToDeg;
    outAnglesDeg[2] = rollRad * kRadToDeg;
}

void RotateEditorDecorationAnglesAroundAxis(const float startAnglesDeg[3],
                                            const float unitAxis[3], float angleDegrees,
                                            float outAnglesDeg[3])
{
    float startRot[3][3] = {};
    float deltaRot[3][3] = {};
    float combined[3][3] = {};
    BuildEditorDecorationRotation3x3(startAnglesDeg, startRot);
    BuildAxisAngleRotation3x3(unitAxis, angleDegrees, deltaRot);
    MultiplyMatrix3x3(deltaRot, startRot, combined);
    ExtractEditorDecorationAnglesDeg3x3(combined, outAnglesDeg);
}

void TransformEditorDecorationPoint(const EditorModelDecoration &dec, const float localPos[3],
                                    const float frameCenter[3], float outWorld[3])
{
    float rot[3][3] = {};
    BuildEditorDecorationRotation3x3(dec.angles, rot);
    const float s = ClampEditorDecorationScale(dec.scale);
    const float lx = (localPos[0] + frameCenter[0]) * s;
    const float ly = (localPos[1] + frameCenter[1]) * s;
    const float lz = (localPos[2] + frameCenter[2]) * s;

    for (int row = 0; row < 3; row++)
    {
        outWorld[row] = dec.origin[row] + rot[row][0] * lx + rot[row][1] * ly + rot[row][2] * lz;
    }
}

void TransformEditorDecorationNormal(const float rot[3][3], const float localNormal[3],
                                     float outNormal[3])
{
    float wn[3] = {};
    for (int row = 0; row < 3; row++)
    {
        wn[row] =
            rot[row][0] * localNormal[0] + rot[row][1] * localNormal[1] + rot[row][2] * localNormal[2];
    }
    const float len = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
    if (len > 1.0e-6f)
    {
        outNormal[0] = wn[0] / len;
        outNormal[1] = wn[1] / len;
        outNormal[2] = wn[2] / len;
    }
    else
    {
        outNormal[0] = 0.0f;
        outNormal[1] = 0.0f;
        outNormal[2] = 1.0f;
    }
}

bool EditorDecorationModelCanAnimate(const EditorPreviewModel &model, int32_t frameIndex)
{
    if (model.frames.empty())
    {
        return false;
    }
    if (model.frames.size() > 1)
    {
        return true;
    }
    const size_t idx =
        std::clamp<size_t>(size_t(std::max(0, frameIndex)), 0, model.frames.size() - 1);
    return model.frames[idx].groupPoses.size() > 1;
}

std::string DescribeEditorDecorationNativeTiming(const EditorPreviewModel &model,
                                                 int32_t frameIndex)
{
    if (model.frames.empty())
    {
        return "No frames";
    }
    const size_t idx =
        std::clamp<size_t>(size_t(std::max(0, frameIndex)), 0, model.frames.size() - 1);
    const EditorPreviewModelFrame &fr = model.frames[idx];
    if (fr.groupPoses.size() > 1)
    {
        double total = 0.0;
        for (const EditorPreviewModelGroupPose &pose : fr.groupPoses)
        {
            total += double(std::max(1.0e-4f, pose.intervalSeconds));
        }
        const double avgFps = total > 1.0e-5 ? double(fr.groupPoses.size()) / total : 10.0;
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Native (%zu poses, %.2fs / %.1f fps)",
                      fr.groupPoses.size(), total, avgFps);
        return buf;
    }
    if (model.frames.size() > 1)
    {
        const float fps = model.defaultAnimationFps > 0.0f ? model.defaultAnimationFps : 10.0f;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "Native (%.1f fps, %zu frames)", double(fps),
                      model.frames.size());
        return buf;
    }
    return "Static (1 pose)";
}

namespace
{
EditorDecorationPoseRef ResolveGroupPose(const EditorModelDecoration &dec,
                                         const EditorPreviewModel &model,
                                         const EditorPreviewModelFrame &baseFrame,
                                         double timeSeconds, uint32_t instanceSeed)
{
    const size_t count = baseFrame.groupPoses.size();
    const bool overrideFps = dec.fps > 0.0f;
    const double overrideStep = overrideFps ? (1.0 / double(dec.fps)) : 0.0;

    double totalDur = 0.0;
    for (size_t g = 0; g < count; g++)
    {
        totalDur +=
            overrideFps ? overrideStep
                        : double(std::max(1.0e-4f, baseFrame.groupPoses[g].intervalSeconds));
    }

    const double syncBase =
        model.randomSync ? (DeterministicSeedPhase01(instanceSeed) * totalDur) : 0.0;
    const double wrapped =
        totalDur > 1.0e-6 ? std::fmod(std::max(0.0, timeSeconds) + syncBase, totalDur) : 0.0;

    size_t chosen = count - 1;
    double accum = 0.0;
    for (size_t g = 0; g < count; g++)
    {
        accum +=
            overrideFps ? overrideStep
                        : double(std::max(1.0e-4f, baseFrame.groupPoses[g].intervalSeconds));
        if (accum > wrapped)
        {
            chosen = g;
            break;
        }
    }

    const EditorPreviewModelGroupPose &pose = baseFrame.groupPoses[chosen];
    EditorDecorationPoseRef ref;
    ref.vertices = &pose.vertices;
    ref.indices = &pose.indices;
    ref.sections = pose.sections.empty() ? &baseFrame.sections : &pose.sections;
    std::copy_n(pose.center, 3, ref.center);
    ref.radius = pose.radius;
    ref.valid = true;
    return ref;
}

size_t ResolveAnimatedFrameIndex(const EditorModelDecoration &dec,
                                 const EditorPreviewModel &model, double timeSeconds,
                                 uint32_t instanceSeed)
{
    const float defaultFps = model.defaultAnimationFps > 0.0f ? model.defaultAnimationFps : 10.0f;
    const double fps = dec.fps > 0.0f ? double(dec.fps) : double(defaultFps);
    const double syncFrames =
        model.randomSync ? (DeterministicSeedPhase01(instanceSeed) * double(model.frames.size()))
                         : 0.0;
    const double step = std::floor(std::max(0.0, timeSeconds) * fps + syncFrames);
    return size_t(std::fmod(step, double(model.frames.size())));
}
} // namespace

EditorDecorationPoseRef ResolveEditorDecorationPose(const EditorModelDecoration &dec,
                                                    const EditorPreviewModel &model,
                                                    double timeSeconds, uint32_t instanceSeed,
                                                    bool forceStaticPose)
{
    EditorDecorationPoseRef ref;
    if (model.frames.empty())
    {
        return ref;
    }

    const size_t baseFrameIdx =
        std::clamp<size_t>(size_t(std::max(0, dec.frame)), 0, model.frames.size() - 1);
    const EditorPreviewModelFrame &baseFrame = model.frames[baseFrameIdx];

    if (dec.animate && !forceStaticPose && baseFrame.groupPoses.size() > 1)
    {
        return ResolveGroupPose(dec, model, baseFrame, timeSeconds, instanceSeed);
    }

    const bool animateFrames = dec.animate && !forceStaticPose && model.frames.size() > 1;
    const size_t frameIdx =
        animateFrames ? ResolveAnimatedFrameIndex(dec, model, timeSeconds, instanceSeed)
                      : baseFrameIdx;

    const EditorPreviewModelFrame &fr = model.frames[frameIdx];
    ref.vertices = &fr.vertices;
    ref.indices = &fr.indices;
    ref.sections = &fr.sections;
    std::copy_n(fr.center, 3, ref.center);
    ref.radius = fr.radius;
    ref.valid = true;
    return ref;
}

bool ComputeEditorDecorationBounds(const EditorModelDecoration &dec,
                                   const EditorPreviewModel &model, float outMin[3],
                                   float outMax[3], float &outModelSizeMeters)
{
    if (model.frames.empty())
    {
        return false;
    }

    const size_t frameIdx =
        std::clamp<size_t>(size_t(std::max(0, dec.frame)), 0, model.frames.size() - 1);
    const EditorPreviewModelFrame &frame = model.frames[frameIdx];

    float rot[3][3] = {};
    BuildEditorDecorationRotation3x3(dec.angles, rot);
    const float scale = ClampEditorDecorationScale(dec.scale);
    bool hasPoint = false;

    auto accumPose = [&](const std::vector<QrVertex> &verts,
                         const std::vector<EditorPreviewModelSection> &sections,
                         const float center[3]) {
        if (model.hasMultiSections && !sections.empty())
        {
            for (const EditorPreviewModelSection &sec : sections)
            {
                AccumulateVerticesBounds(dec, rot, sec.vertices, center, scale, hasPoint, outMin,
                                         outMax);
            }
        }
        else
        {
            AccumulateVerticesBounds(dec, rot, verts, center, scale, hasPoint, outMin, outMax);
        }
    };

    if (dec.animate && frame.groupPoses.size() > 1)
    {
        for (const EditorPreviewModelGroupPose &pose : frame.groupPoses)
        {
            accumPose(pose.vertices, pose.sections.empty() ? frame.sections : pose.sections,
                      pose.center);
        }
    }
    else
    {
        accumPose(frame.vertices, frame.sections, frame.center);
    }

    if (!hasPoint)
    {
        return false;
    }

    const float dx = outMax[0] - outMin[0];
    const float dy = outMax[1] - outMin[1];
    const float dz = outMax[2] - outMin[2];
    const float diag = std::sqrt(dx * dx + dy * dy + dz * dz);
    outModelSizeMeters = std::max(0.5f * diag / kEditorUnitsPerMeter, 0.001f);
    return true;
}

int32_t PickEditorDecorationBounds(const std::vector<EditorModelDecoration> &decorations,
                                   const std::vector<EditorAliasInstance> &aliasInstances,
                                   const float rayOrigin[3], const float rayDir[3],
                                   float &outDistance)
{
    int32_t bestIdx = -1;
    float bestDist = 1e30f;

    for (size_t i = 0; i < decorations.size(); i++)
    {
        const EditorModelDecoration &dec = decorations[i];
        if (!dec.enabled)
        {
            continue;
        }

        float bmin[3] = { dec.origin[0] - 8.0f, dec.origin[1] - 8.0f, dec.origin[2] - 8.0f };
        float bmax[3] = { dec.origin[0] + 8.0f, dec.origin[1] + 8.0f, dec.origin[2] + 8.0f };
        for (const EditorAliasInstance &inst : aliasInstances)
        {
            if (inst.isDecoration && inst.decorationIndex == int32_t(i) && inst.hasBounds)
            {
                for (int axis = 0; axis < 3; axis++)
                {
                    const float half = std::max(0.5f * (inst.boundsMax[axis] - inst.boundsMin[axis]),
                                                1.0f);
                    const float mid = 0.5f * (inst.boundsMin[axis] + inst.boundsMax[axis]);
                    bmin[axis] = mid - half;
                    bmax[axis] = mid + half;
                }
                break;
            }
        }

        float dist = 0.0f;
        if (RayIntersectsAabb(rayOrigin, rayDir, bmin, bmax, dist) && dist < bestDist)
        {
            bestDist = dist;
            bestIdx = int32_t(i);
        }
    }

    if (bestIdx >= 0)
    {
        outDistance = bestDist;
    }
    return bestIdx;
}
