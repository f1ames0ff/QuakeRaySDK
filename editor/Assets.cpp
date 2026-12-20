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

#include "Assets.h"
#include "Scene.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <stb_image.h>

namespace
{

constexpr uint32_t PakEntrySize = 64;
constexpr uint32_t PakHeaderSize = 12;

char LowerAscii(char value)
{
    return (value >= 'A' && value <= 'Z') ? char(value - 'A' + 'a') : value;
}

bool EqualsIgnoreCase(const std::string &left, const std::string &right)
{
    if (left.size() != right.size())
    {
        return false;
    }

    for (size_t i = 0; i < left.size(); i++)
    {
        if (LowerAscii(left[i]) != LowerAscii(right[i]))
        {
            return false;
        }
    }

    return true;
}

std::string NormalizeAssetName(const std::string &name)
{
    std::string result;
    result.reserve(name.size());

    for (char character : name)
    {
        result.push_back(character == '\\' ? '/' : character);
    }

    return result;
}

bool ReadWholeFile(const std::string &path, std::vector<uint8_t> &out)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
    {
        return false;
    }

    std::ifstream file(path, std::ios::binary);

    if (!file)
    {
        return false;
    }

    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

uint16_t ReadUint16(const uint8_t *bytes)
{
    return uint16_t(bytes[0]) | (uint16_t(bytes[1]) << 8);
}

uint32_t ReadUint32(const uint8_t *bytes)
{
    return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) |
           (uint32_t(bytes[3]) << 24);
}

constexpr size_t kZipEocdSize = 22;
constexpr size_t kZipMaxComment = 65535;
constexpr uint32_t kZipEocdSignature = 0x06054b50u;
constexpr uint32_t kZipCentralSignature = 0x02014b50u;
constexpr uint32_t kZipLocalSignature = 0x04034b50u;
constexpr uint32_t kZipMaxEntryBytes = 256u * 1024u * 1024u;

bool FindZipEocd(const std::vector<uint8_t> &bytes, size_t &outOffset)
{
    if (bytes.size() < kZipEocdSize)
    {
        return false;
    }

    const size_t minOffset =
        bytes.size() > kZipEocdSize + kZipMaxComment ? bytes.size() - (kZipEocdSize + kZipMaxComment) : 0;

    for (size_t pos = bytes.size() - kZipEocdSize;; pos--)
    {
        if (ReadUint32(&bytes[pos]) == kZipEocdSignature)
        {
            const uint16_t commentLen = ReadUint16(&bytes[pos + 20]);

            if (pos + kZipEocdSize + commentLen <= bytes.size())
            {
                outOffset = pos;
                return true;
            }
        }

        if (pos == minOffset)
        {
            break;
        }
    }

    return false;
}

bool PathsMatch(const std::string &left, const std::string &right)
{
#if defined(_WIN32)
    return EqualsIgnoreCase(left, right);
#else
    return left == right;
#endif
}

bool HasArchivePath(const std::vector<std::string> &archives, const std::string &path)
{
    for (const std::string &existing : archives)
    {
        if (PathsMatch(existing, path))
        {
            return true;
        }
    }

    return false;
}

std::string NormalizeZipEntryName(const char *raw, size_t length)
{
    std::string name = NormalizeAssetName(std::string(raw, length));
    size_t leading = 0;

    while (leading < name.size() && name[leading] == '/')
    {
        leading++;
    }

    return leading > 0 ? name.substr(leading) : name;
}

#if !defined(_WIN32)
bool FindEntryIgnoreCase(const std::filesystem::path &directory, const std::string &segment,
                         std::filesystem::path &out)
{
    std::error_code ec;
    const std::filesystem::path direct = directory / segment;

    if (std::filesystem::exists(direct, ec))
    {
        out = direct;
        return true;
    }

    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(directory, ec))
    {
        if (EqualsIgnoreCase(entry.path().filename().string(), segment))
        {
            out = entry.path();
            return true;
        }
    }

    return false;
}

bool ResolveCaseInsensitivePath(const std::string &directory, const std::string &normalized,
                                std::string &resolved)
{
    std::error_code ec;
    std::filesystem::path current(directory);

    if (!std::filesystem::is_directory(current, ec))
    {
        return false;
    }

    size_t start = 0;

    while (start < normalized.size())
    {
        const size_t slash = normalized.find('/', start);
        const std::string segment = (slash == std::string::npos)
                                        ? normalized.substr(start)
                                        : normalized.substr(start, slash - start);
        start = (slash == std::string::npos) ? normalized.size() : slash + 1;

        if (segment.empty())
        {
            continue;
        }

        if (!FindEntryIgnoreCase(current, segment, current))
        {
            return false;
        }
    }

    resolved = current.string();
    return !resolved.empty();
}
#endif

} // namespace

std::string EditorDirectoryOf(const std::string &path)
{
    const size_t separator = path.find_last_of("\\/");

    if (separator == std::string::npos)
    {
        return {};
    }

    return path.substr(0, separator);
}

void EditorAssetSource::Clear()
{
    m_directories.clear();
    m_archives.clear();
    m_paks.clear();
    m_zips.clear();
    m_vfs = EditorAssetVfsCallbacks{};
}

void EditorAssetSource::SetVfsCallbacks(EditorAssetVfsCallbacks callbacks)
{
    m_vfs = std::move(callbacks);
}

bool EditorAssetSource::AddDirectory(const std::string &path)
{
    if (path.empty())
    {
        return false;
    }

    for (const std::string &existing : m_directories)
    {
        if (PathsMatch(existing, path))
        {
            return false;
        }
    }

    m_directories.push_back(path);
    return true;
}

namespace
{

bool ReadPakDirectory(const std::string &path, std::vector<uint8_t> &directoryBytes,
                      uint64_t &outFileSize)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);

    if (!file)
    {
        return false;
    }

    const std::streamoff endPos = file.tellg();

    if (endPos < std::streamoff(PakHeaderSize))
    {
        return false;
    }

    const uint64_t fileSize = uint64_t(endPos);
    uint8_t header[PakHeaderSize] = {};
    file.seekg(0);
    file.read(reinterpret_cast<char *>(header), PakHeaderSize);

    if (!file || std::memcmp(header, "PACK", 4) != 0)
    {
        return false;
    }

    const uint32_t directoryOffset = ReadUint32(header + 4);
    const uint32_t directoryLength = ReadUint32(header + 8);

    if (directoryLength % PakEntrySize != 0 || uint64_t(directoryOffset) > fileSize ||
        uint64_t(directoryLength) > fileSize - uint64_t(directoryOffset))
    {
        return false;
    }

    directoryBytes.resize(directoryLength);

    if (directoryLength > 0)
    {
        file.seekg(std::streamoff(directoryOffset));
        file.read(reinterpret_cast<char *>(directoryBytes.data()),
                  std::streamsize(directoryLength));

        if (!file)
        {
            return false;
        }
    }

    outFileSize = fileSize;
    return true;
}

} // namespace

bool EditorAssetSource::AddPak(const std::string &path)
{
    if (path.empty() || HasArchivePath(m_archives, path))
    {
        return false;
    }

    std::vector<uint8_t> directoryBytes;
    uint64_t fileSize = 0;

    if (!ReadPakDirectory(path, directoryBytes, fileSize))
    {
        return false;
    }

    Pak pak;
    pak.path = path;

    const uint32_t entryCount = uint32_t(directoryBytes.size() / PakEntrySize);
    pak.entries.reserve(entryCount);

    for (uint32_t i = 0; i < entryCount; i++)
    {
        const uint8_t *entry = directoryBytes.data() + size_t(i) * PakEntrySize;

        PakEntry pakEntry;
        const char *nameEnd = static_cast<const char *>(std::memchr(entry, '\0', 56));
        pakEntry.name = std::string(static_cast<const char *>(static_cast<const void *>(entry)),
                                    nameEnd ? size_t(nameEnd - reinterpret_cast<const char *>(entry)) : 56);
        pakEntry.offset = ReadUint32(entry + 56);
        pakEntry.size = ReadUint32(entry + 60);

        if (pakEntry.name.empty() || uint64_t(pakEntry.offset) > fileSize ||
            uint64_t(pakEntry.size) > fileSize - uint64_t(pakEntry.offset))
        {
            continue;
        }

        pak.entries.push_back(std::move(pakEntry));
    }

    m_archives.push_back(path);
    m_paks.push_back(std::move(pak));
    return true;
}

bool ReadZipCentralDirectory(const std::string &path, uint16_t &outEntryCount,
                             std::vector<uint8_t> &outCdBytes)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
    {
        return false;
    }

    const std::streamoff fileSize = file.tellg();
    if (fileSize < std::streamoff(kZipEocdSize))
    {
        return false;
    }

    const size_t tailSize = size_t(std::min<std::streamoff>(
        fileSize, std::streamoff(kZipEocdSize + kZipMaxComment)));
    std::vector<uint8_t> tail(tailSize);
    file.seekg(fileSize - std::streamoff(tailSize));
    file.read(reinterpret_cast<char *>(tail.data()), std::streamsize(tailSize));

    size_t eocdOffset = 0;
    if (!file || !FindZipEocd(tail, eocdOffset))
    {
        return false;
    }

    outEntryCount = ReadUint16(&tail[eocdOffset + 10]);
    const uint32_t cdSize = ReadUint32(&tail[eocdOffset + 12]);
    const uint32_t cdOffset = ReadUint32(&tail[eocdOffset + 16]);
    const std::streamoff eocdFilePos = fileSize - std::streamoff(tailSize) + std::streamoff(eocdOffset);

    if (std::streamoff(cdOffset) > eocdFilePos ||
        std::streamoff(cdSize) > eocdFilePos - std::streamoff(cdOffset) ||
        cdSize > kZipMaxEntryBytes)
    {
        return false;
    }

    outCdBytes.resize(cdSize);
    if (cdSize > 0)
    {
        file.seekg(std::streamoff(cdOffset));
        file.read(reinterpret_cast<char *>(outCdBytes.data()), std::streamsize(cdSize));
    }

    return bool(file);
}

bool EditorAssetSource::AddZip(const std::string &path)
{
    if (path.empty() || HasArchivePath(m_archives, path))
    {
        return false;
    }

    uint16_t entryCount = 0;
    std::vector<uint8_t> cdBytes;
    if (!ReadZipCentralDirectory(path, entryCount, cdBytes))
    {
        return false;
    }

    ZipArchive zip;
    zip.path = path;
    zip.entries.reserve(entryCount);

    size_t cursor = 0;
    const size_t cdEnd = cdBytes.size();

    while (cursor + 46 <= cdEnd && zip.entries.size() < entryCount)
    {
        if (ReadUint32(&cdBytes[cursor]) != kZipCentralSignature)
        {
            break;
        }

        const uint16_t nameLen = ReadUint16(&cdBytes[cursor + 28]);
        const uint16_t extraLen = ReadUint16(&cdBytes[cursor + 30]);
        const uint16_t commentLen = ReadUint16(&cdBytes[cursor + 32]);
        const size_t next = cursor + 46 + nameLen + extraLen + commentLen;

        if (next > cdEnd)
        {
            break;
        }

        const uint16_t method = ReadUint16(&cdBytes[cursor + 10]);
        std::string entryName =
            NormalizeZipEntryName(reinterpret_cast<const char *>(&cdBytes[cursor + 46]), nameLen);

        if (!entryName.empty() && entryName.back() != '/' && (method == 0 || method == 8))
        {
            ZipEntry entry;
            entry.name = std::move(entryName);
            entry.method = method;
            entry.compressedSize = ReadUint32(&cdBytes[cursor + 20]);
            entry.uncompressedSize = ReadUint32(&cdBytes[cursor + 24]);
            entry.localHeaderOffset = ReadUint32(&cdBytes[cursor + 42]);
            zip.entries.push_back(std::move(entry));
        }

        cursor = next;
    }

    m_archives.push_back(path);
    m_zips.push_back(std::move(zip));
    return true;
}

bool EditorAssetSource::AddArchiveOrDirectory(const std::string &path)
{
    std::error_code ec;

    if (std::filesystem::is_directory(path, ec))
    {
        return AddDirectory(path);
    }

    return AddPak(path) || AddZip(path);
}

const EditorAssetSource::PakEntry *EditorAssetSource::FindInPak(const Pak &pak,
                                                               const std::string &name) const
{
    for (const PakEntry &entry : pak.entries)
    {
        if (EqualsIgnoreCase(entry.name, name))
        {
            return &entry;
        }
    }

    return nullptr;
}

const EditorAssetSource::ZipEntry *EditorAssetSource::FindInZip(const ZipArchive &zip,
                                                               const std::string &name) const
{
    for (const ZipEntry &entry : zip.entries)
    {
        if (EqualsIgnoreCase(entry.name, name))
        {
            return &entry;
        }
    }

    return nullptr;
}

namespace
{

bool ReadZipEntryPayload(const std::string &archivePath, uint16_t method, uint32_t compressedSize,
                         uint32_t uncompressedSize, uint32_t localHeaderOffset,
                         std::vector<uint8_t> &out)
{
    if (compressedSize > kZipMaxEntryBytes || uncompressedSize > kZipMaxEntryBytes)
    {
        return false;
    }

    std::ifstream file(archivePath, std::ios::binary);

    if (!file)
    {
        return false;
    }

    uint8_t local[30] = {};
    file.seekg(std::streamoff(localHeaderOffset));
    file.read(reinterpret_cast<char *>(local), sizeof(local));

    if (!file || ReadUint32(local) != kZipLocalSignature)
    {
        return false;
    }

    const uint16_t localNameLen = ReadUint16(local + 26);
    const uint16_t localExtraLen = ReadUint16(local + 28);
    file.seekg(std::streamoff(localHeaderOffset) + 30 + std::streamoff(localNameLen) +
               std::streamoff(localExtraLen));

    std::vector<uint8_t> compressed(compressedSize);

    if (!compressed.empty())
    {
        file.read(reinterpret_cast<char *>(compressed.data()), std::streamsize(compressed.size()));
    }

    if (!file)
    {
        return false;
    }

    if (method == 0)
    {
        if (compressedSize != uncompressedSize)
        {
            return false;
        }

        out = std::move(compressed);
        return true;
    }

    if (method == 8)
    {
        if (uncompressedSize == 0)
        {
            out.clear();
            return true;
        }

        if (compressedSize > uint32_t(INT_MAX) - 8 || uncompressedSize > uint32_t(INT_MAX))
        {
            return false;
        }

        // stbi__zhuffman_decode bails out when num_bits < 16 at EOF; pad 8 bytes past raw DEFLATE.
        compressed.resize(size_t(compressedSize) + 8, 0);
        out.resize(uncompressedSize);
        const int decoded = stbi_zlib_decode_noheader_buffer(
            reinterpret_cast<char *>(out.data()), int(out.size()),
            reinterpret_cast<const char *>(compressed.data()), int(compressed.size()));
        return decoded == int(uncompressedSize);
    }

    return false;
}

} // namespace

bool EditorAssetSource::ReadFromDirectories(const std::string &normalized,
                                            std::vector<uint8_t> &out) const
{
    for (const std::string &directory : m_directories)
    {
        std::string candidate = directory;

        if (!candidate.empty() && candidate.back() != '/' && candidate.back() != '\\')
        {
            candidate.push_back('/');
        }

        candidate += normalized;

        if (ReadWholeFile(candidate, out))
        {
            return true;
        }

#if !defined(_WIN32)
        std::string resolved;

        if (ResolveCaseInsensitivePath(directory, normalized, resolved) &&
            ReadWholeFile(resolved, out))
        {
            return true;
        }
#endif
    }

    return false;
}

bool EditorAssetSource::ReadFromZips(const std::string &normalized, std::vector<uint8_t> &out) const
{
    for (const ZipArchive &zip : m_zips)
    {
        const ZipEntry *entry = FindInZip(zip, normalized);

        if (entry != nullptr &&
            ReadZipEntryPayload(zip.path, entry->method, entry->compressedSize,
                                entry->uncompressedSize, entry->localHeaderOffset, out))
        {
            return true;
        }
    }

    return false;
}

bool EditorAssetSource::ReadFromPaks(const std::string &normalized, std::vector<uint8_t> &out) const
{
    for (const Pak &pak : m_paks)
    {
        const PakEntry *entry = FindInPak(pak, normalized);

        if (entry == nullptr)
        {
            continue;
        }

        std::ifstream file(pak.path, std::ios::binary);

        if (!file)
        {
            continue;
        }

        out.resize(entry->size);
        file.seekg(std::streamoff(entry->offset));

        if (!out.empty())
        {
            file.read(reinterpret_cast<char *>(out.data()), std::streamsize(out.size()));
        }

        if (file)
        {
            return true;
        }
    }

    return false;
}

namespace
{

bool ExistsInDirectories(const std::vector<std::string> &directories, const std::string &normalized)
{
    std::error_code ec;
    for (const std::string &directory : directories)
    {
        std::filesystem::path direct = std::filesystem::path(directory) / normalized;
        if (std::filesystem::is_regular_file(direct, ec))
        {
            return true;
        }
#if !defined(_WIN32)
        std::string resolved;
        if (ResolveCaseInsensitivePath(directory, normalized, resolved) &&
            std::filesystem::is_regular_file(resolved, ec))
        {
            return true;
        }
#endif
    }
    return false;
}

} // namespace

bool EditorAssetSource::Exists(const std::string &name) const
{
    const std::string normalized = NormalizeAssetName(name);
    if (normalized.empty())
    {
        return false;
    }

    if (ExistsInDirectories(m_directories, normalized))
    {
        return true;
    }

    for (const ZipArchive &zip : m_zips)
    {
        if (FindInZip(zip, normalized) != nullptr)
        {
            return true;
        }
    }

    for (const Pak &pak : m_paks)
    {
        if (FindInPak(pak, normalized) != nullptr)
        {
            return true;
        }
    }

    if (m_vfs.exists && m_vfs.exists(normalized))
    {
        return true;
    }

    return false;
}

bool EditorAssetSource::ReadFile(const std::string &name, std::vector<uint8_t> &out) const
{
    const std::string normalized = NormalizeAssetName(name);

    if (ReadFromDirectories(normalized, out) || ReadFromZips(normalized, out) ||
        ReadFromPaks(normalized, out))
    {
        return true;
    }

    if (m_vfs.readFile && m_vfs.readFile(normalized, out))
    {
        return true;
    }

    out.clear();
    return false;
}

namespace
{

std::string LowerString(const std::string &text)
{
    std::string lowered = text;

    for (char &character : lowered)
    {
        character = LowerAscii(character);
    }

    return lowered;
}

std::string ExtensionOf(const std::string &path)
{
    const size_t dot = path.find_last_of('.');
    const size_t slash = path.find_last_of('/');

    if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
    {
        return {};
    }

    return LowerString(path.substr(dot));
}

bool HasImageExtension(const std::string &path)
{
    const std::string ext = ExtensionOf(path);
    return ext == ".png" || ext == ".tga" || ext == ".jpg" || ext == ".jpeg";
}

bool HasMapExtension(const std::string &path)
{
    const std::string ext = ExtensionOf(path);
    if (ext == ".bsp" || ext == ".obj")
    {
        return true;
    }

    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter())
    {
        for (const std::string &extraExt : adapter->extraMapExtensions)
        {
            if (EqualsIgnoreCase(ext, extraExt))
            {
                return true;
            }
        }
    }

    return false;
}

bool HasModelExtension(const std::string &path)
{
    const std::string ext = ExtensionOf(path);
    if (ext == ".mdl")
    {
        return true;
    }

    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter())
    {
        for (const std::string &extraExt : adapter->extraModelExtensions)
        {
            if (EqualsIgnoreCase(ext, extraExt))
            {
                return true;
            }
        }
    }

    return false;
}

std::string TreeDirOf(const std::string &path)
{
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string MapArchiveSourceLabel(const std::string &path)
{
    const std::filesystem::path normalized = std::filesystem::path(path).lexically_normal();
    const std::string name = normalized.filename().string();
    const std::string parent = normalized.parent_path().filename().string();

    if (!parent.empty() && parent != "." && !name.empty())
    {
        return parent + "/" + name;
    }

    return !name.empty() ? name : path;
}

std::string CatalogSourceLabel(const std::string &path)
{
    const std::filesystem::path normalized = std::filesystem::path(path).lexically_normal();
    std::string parent = normalized.parent_path().filename().string();

    if (!parent.empty())
    {
        return parent;
    }

    std::string name = normalized.filename().string();
    return !name.empty() ? name : path;
}

template <typename Predicate>
void AppendMatchingCatalogEntry(const std::string &rawPath, const std::string &source,
                                Predicate &&predicate, std::unordered_set<std::string> &seen,
                                std::vector<EditorAssetCatalogEntry> &out)
{
    std::string normalized = NormalizeAssetName(rawPath);

    while (!normalized.empty() && normalized.front() == '/')
    {
        normalized.erase(normalized.begin());
    }

    if (normalized.empty() || !predicate(normalized))
    {
        return;
    }

    const std::string key = LowerString(normalized);

    if (!seen.insert(key).second)
    {
        return;
    }

    out.push_back(EditorAssetCatalogEntry{ normalized, source, TreeDirOf(normalized) });
}

void AppendCatalogEntry(const std::string &rawPath, const std::string &source,
                        std::unordered_set<std::string> &seen,
                        std::vector<EditorAssetCatalogEntry> &out)
{
    AppendMatchingCatalogEntry(rawPath, source, HasImageExtension, seen, out);
}

void AppendMapCatalogEntry(const std::string &rawPath, const std::string &source,
                           std::unordered_set<std::string> &seen,
                           std::vector<EditorAssetCatalogEntry> &out)
{
    AppendMatchingCatalogEntry(rawPath, source, HasMapExtension, seen, out);
}

void AppendModelCatalogEntry(const std::string &rawPath, const std::string &source,
                             std::unordered_set<std::string> &seen,
                             std::vector<EditorAssetCatalogEntry> &out)
{
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
        adapter != nullptr && adapter->shouldHideModelCatalogEntry != nullptr &&
        adapter->shouldHideModelCatalogEntry(LowerString(NormalizeAssetName(rawPath))))
    {
        return;
    }
    AppendMatchingCatalogEntry(rawPath, source, HasModelExtension, seen, out);
}

void ScanDirectorySubtree(const std::string &directory, std::unordered_set<std::string> &seen,
                          std::vector<EditorAssetCatalogEntry> &out)
{
    static constexpr const char *kAssetFolders[] = {
        "textures", "progs", "gfx", "vault", "maps", "env", "models", "mat", "mdl_skins",
    };

    const std::filesystem::path root(directory);
    std::error_code ec;

    if (!std::filesystem::is_directory(root, ec))
    {
        return;
    }

    const std::string source = root.lexically_normal().filename().string();
    const std::string sourceLabel = source.empty() ? directory : source;

    for (const char *folder : kAssetFolders)
    {
        const std::filesystem::path sub = root / folder;

        if (!std::filesystem::is_directory(sub, ec))
        {
            continue;
        }

        for (const std::filesystem::directory_entry &entry :
             std::filesystem::recursive_directory_iterator(sub, ec))
        {
            if (!entry.is_regular_file(ec))
            {
                continue;
            }

            const std::filesystem::path rel = std::filesystem::relative(entry.path(), root, ec);

            if (!ec)
            {
                AppendCatalogEntry(rel.generic_string(), sourceLabel, seen, out);
            }
        }
    }
}

void ScanDirectoryMaps(const std::string &directory, std::unordered_set<std::string> &seen,
                       std::vector<EditorAssetCatalogEntry> &out)
{
    const std::filesystem::path root(directory);
    std::error_code ec;

    if (!std::filesystem::is_directory(root, ec))
    {
        return;
    }

    const std::string source = root.lexically_normal().filename().string();
    const std::string sourceLabel = source.empty() ? directory : source;

    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(root, ec))
    {
        if (!entry.is_regular_file(ec))
        {
            continue;
        }

        const std::filesystem::path rel = std::filesystem::relative(entry.path(), root, ec);

        if (!ec)
        {
            AppendMapCatalogEntry(rel.generic_string(), sourceLabel, seen, out);
        }
    }

    const std::filesystem::path mapsSub = root / "maps";

    if (!std::filesystem::is_directory(mapsSub, ec))
    {
        return;
    }

    for (const std::filesystem::directory_entry &entry :
         std::filesystem::recursive_directory_iterator(mapsSub, ec))
    {
        if (!entry.is_regular_file(ec))
        {
            continue;
        }

        const std::filesystem::path rel = std::filesystem::relative(entry.path(), root, ec);

        if (!ec)
        {
            AppendMapCatalogEntry(rel.generic_string(), sourceLabel, seen, out);
        }
    }
}

void ScanDirectoryModels(const std::string &directory, std::unordered_set<std::string> &seen,
                         std::vector<EditorAssetCatalogEntry> &out)
{
    static constexpr const char *kModelFolders[] = { "progs", "models", "decorations" };

    const std::filesystem::path root(directory);
    std::error_code ec;

    if (!std::filesystem::is_directory(root, ec))
    {
        return;
    }

    const std::string source = root.lexically_normal().filename().string();
    const std::string sourceLabel = source.empty() ? directory : source;

    for (const char *folder : kModelFolders)
    {
        const std::filesystem::path sub = root / folder;

        if (!std::filesystem::is_directory(sub, ec))
        {
            continue;
        }

        for (const std::filesystem::directory_entry &entry :
             std::filesystem::recursive_directory_iterator(sub, ec))
        {
            if (!entry.is_regular_file(ec))
            {
                continue;
            }

            const std::filesystem::path rel = std::filesystem::relative(entry.path(), root, ec);

            if (!ec)
            {
                AppendModelCatalogEntry(rel.generic_string(), sourceLabel, seen, out);
            }
        }
    }
}

} // namespace

void EditorAssetSource::ListTextureAssets(std::vector<EditorAssetCatalogEntry> &out) const
{
    out.clear();
    std::unordered_set<std::string> seen;

    for (const std::string &directory : m_directories)
    {
        ScanDirectorySubtree(directory, seen, out);
    }

    for (const ZipArchive &zip : m_zips)
    {
        const std::string source = CatalogSourceLabel(zip.path);

        for (const ZipEntry &entry : zip.entries)
        {
            AppendCatalogEntry(entry.name, source, seen, out);
        }
    }

    for (const Pak &pak : m_paks)
    {
        const std::string source = CatalogSourceLabel(pak.path);

        for (const PakEntry &entry : pak.entries)
        {
            AppendCatalogEntry(entry.name, source, seen, out);
        }
    }

    std::sort(out.begin(), out.end(),
              [](const EditorAssetCatalogEntry &a, const EditorAssetCatalogEntry &b) {
                  return LowerString(a.path) < LowerString(b.path);
              });
}

void EditorAssetSource::ListMapAssets(std::vector<EditorAssetCatalogEntry> &out) const
{
    out.clear();
    std::unordered_set<std::string> seen;

    for (const std::string &directory : m_directories)
    {
        ScanDirectoryMaps(directory, seen, out);
    }

    for (const ZipArchive &zip : m_zips)
    {
        const std::string source = MapArchiveSourceLabel(zip.path);

        for (const ZipEntry &entry : zip.entries)
        {
            AppendMapCatalogEntry(entry.name, source, seen, out);
        }
    }

    for (const Pak &pak : m_paks)
    {
        const std::string source = MapArchiveSourceLabel(pak.path);

        for (const PakEntry &entry : pak.entries)
        {
            AppendMapCatalogEntry(entry.name, source, seen, out);
        }
    }

    std::sort(out.begin(), out.end(),
              [](const EditorAssetCatalogEntry &a, const EditorAssetCatalogEntry &b) {
                  return LowerString(a.path) < LowerString(b.path);
              });
}

namespace
{

void ScanDirectoryByPrefixAndExt(const std::string &directory, const std::string &prefixLower,
                                 const std::string &extLower, std::unordered_set<std::string> &seen,
                                 std::vector<EditorAssetCatalogEntry> &out)
{
    const std::string source = CatalogSourceLabel(directory);
    std::error_code ec;
    const std::filesystem::path root(directory);
    if (!std::filesystem::is_directory(root, ec))
    {
        return;
    }
    const auto opts = std::filesystem::directory_options::skip_permission_denied;
    for (std::filesystem::recursive_directory_iterator it(root, opts, ec), end; it != end; it.increment(ec))
    {
        if (ec || !it->is_regular_file(ec))
        {
            continue;
        }
        std::string rel = NormalizeAssetName(it->path().lexically_relative(root).generic_string());
        const std::string relLower = LowerString(rel);
        if ((prefixLower.empty() || relLower.compare(0, prefixLower.size(), prefixLower) == 0) &&
            ExtensionOf(relLower) == extLower && seen.insert(relLower).second)
        {
            out.push_back(EditorAssetCatalogEntry{ std::move(rel), source, TreeDirOf(relLower) });
        }
    }
}

void AppendMatchingCatalogItem(const std::string &name, const std::string &source,
                               const std::string &prefixLower, const std::string &extLower,
                               std::unordered_set<std::string> &seen,
                               std::vector<EditorAssetCatalogEntry> &out)
{
    const std::string pathLower = LowerString(NormalizeAssetName(name));
    if ((prefixLower.empty() || pathLower.compare(0, prefixLower.size(), prefixLower) == 0) &&
        ExtensionOf(pathLower) == extLower && seen.insert(pathLower).second)
    {
        out.push_back(EditorAssetCatalogEntry{ name, source, TreeDirOf(name) });
    }
}

void AppendVfsEntriesByPrefixAndExt(const EditorAssetVfsCallbacks &vfs, const std::string &prefix,
                                    const std::string &extension, const std::string &prefixLower,
                                    const std::string &extLower,
                                    std::unordered_set<std::string> &seen,
                                    std::vector<EditorAssetCatalogEntry> &out)
{
    if (!vfs.listFiles)
    {
        return;
    }
    std::vector<EditorAssetCatalogEntry> vfsEntries;
    vfs.listFiles(prefix, extension, vfsEntries);
    for (EditorAssetCatalogEntry &entry : vfsEntries)
    {
        AppendMatchingCatalogItem(entry.path, entry.source, prefixLower, extLower, seen, out);
    }
}

} // namespace

void EditorAssetSource::ListModelAssets(std::vector<EditorAssetCatalogEntry> &out) const
{
    out.clear();
    std::unordered_set<std::string> seen;

    for (const std::string &directory : m_directories)
    {
        ScanDirectoryModels(directory, seen, out);
    }

    for (const ZipArchive &zip : m_zips)
    {
        const std::string source = CatalogSourceLabel(zip.path);

        for (const ZipEntry &entry : zip.entries)
        {
            AppendModelCatalogEntry(entry.name, source, seen, out);
        }
    }

    for (const Pak &pak : m_paks)
    {
        const std::string source = CatalogSourceLabel(pak.path);

        for (const PakEntry &entry : pak.entries)
        {
            AppendModelCatalogEntry(entry.name, source, seen, out);
        }
    }

    std::sort(out.begin(), out.end(),
              [](const EditorAssetCatalogEntry &a, const EditorAssetCatalogEntry &b) {
                  return LowerString(a.path) < LowerString(b.path);
              });

    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
        adapter != nullptr && adapter->postProcessModelCatalog != nullptr)
    {
        adapter->postProcessModelCatalog(out);
    }
}

void EditorAssetSource::ListFilesWithPrefixAndExtension(
    const std::string &prefix, const std::string &extension,
    std::vector<EditorAssetCatalogEntry> &out) const
{
    out.clear();
    const std::string prefixLower = LowerString(NormalizeAssetName(prefix));
    const std::string extLower = LowerString(extension);
    std::unordered_set<std::string> seen;

    for (const std::string &directory : m_directories)
    {
        ScanDirectoryByPrefixAndExt(directory, prefixLower, extLower, seen, out);
    }

    for (const ZipArchive &zip : m_zips)
    {
        const std::string source = CatalogSourceLabel(zip.path);
        for (const ZipEntry &entry : zip.entries)
        {
            AppendMatchingCatalogItem(entry.name, source, prefixLower, extLower, seen, out);
        }
    }

    for (const Pak &pak : m_paks)
    {
        const std::string source = CatalogSourceLabel(pak.path);
        for (const PakEntry &entry : pak.entries)
        {
            AppendMatchingCatalogItem(entry.name, source, prefixLower, extLower, seen, out);
        }
    }

    AppendVfsEntriesByPrefixAndExt(m_vfs, prefix, extension, prefixLower, extLower, seen, out);
}

namespace
{

bool IsZipPackExt(const std::filesystem::path &path)
{
    const std::string ext = ExtensionOf(path.filename().string());
    if (ext == ".pkz" || ext == ".pk3")
    {
        return true;
    }
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter())
    {
        for (const std::string &extraExt : adapter->extraArchiveExtensions)
        {
            if (LowerString(extraExt) == ext)
            {
                return true;
            }
        }
    }
    return false;
}

template <typename Pred, typename AddFn>
void AddSortedArchivesInDir(const std::string &directory, Pred &&matches, AddFn &&add)
{
    std::error_code ec;
    std::vector<std::string> archives;
    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(directory, ec))
    {
        if (entry.is_regular_file(ec) && matches(entry.path()))
        {
            archives.push_back(entry.path().string());
        }
    }
    std::sort(archives.begin(), archives.end(), [](const std::string &a, const std::string &b) {
        return LowerString(a) > LowerString(b);
    });
    for (const std::string &archive : archives)
    {
        add(archive);
    }
}

void StripTrailingSeparators(std::string &path)
{
    while (!path.empty() && (path.back() == '/' || path.back() == '\\'))
    {
        path.pop_back();
    }
}

bool ReadQuotedVdfValueAfterKey(const std::string &line, const char *quotedKey,
                                std::string &outValue)
{
    const size_t keyPos = line.find(quotedKey);
    if (keyPos == std::string::npos)
    {
        return false;
    }

    const size_t openQuote = line.find('"', keyPos + std::strlen(quotedKey));
    if (openQuote == std::string::npos)
    {
        return false;
    }

    std::string parsed;
    for (size_t i = openQuote + 1; i < line.size(); i++)
    {
        if (line[i] == '"')
        {
            StripTrailingSeparators(parsed);
            outValue = std::move(parsed);
            return !outValue.empty();
        }
        if (line[i] == '\\' && i + 1 < line.size() && line[i + 1] == '\\')
        {
            i++;
        }
        parsed.push_back(line[i]);
    }
    return false;
}

std::string NormalizeExistingDirectory(const std::filesystem::path &dir)
{
    std::error_code ec;
    if (dir.empty() || !std::filesystem::is_directory(dir, ec))
    {
        return {};
    }
    const std::filesystem::path absPath = std::filesystem::absolute(dir, ec);
    return (ec ? dir : absPath).lexically_normal().string();
}

std::string ReadSteamManifestInstallDir(const std::filesystem::path &manifestPath)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(manifestPath, ec))
    {
        return {};
    }

    std::ifstream stream(manifestPath);
    if (!stream)
    {
        return {};
    }

    std::string line;
    std::string installDir;
    while (std::getline(stream, line))
    {
        if (ReadQuotedVdfValueAfterKey(line, "\"installdir\"", installDir))
        {
            return installDir;
        }
    }
    return {};
}

std::string TrySteamLibraryForApp(const std::filesystem::path &library, uint32_t appId,
                                  const char *fallbackInstallDir)
{
    if (library.empty())
    {
        return {};
    }

    const std::filesystem::path manifestPath =
        library / "steamapps" / ("appmanifest_" + std::to_string(appId) + ".acf");
    std::string installDir = ReadSteamManifestInstallDir(manifestPath);
    if (installDir.empty() && fallbackInstallDir != nullptr && fallbackInstallDir[0] != '\0')
    {
        installDir = fallbackInstallDir;
    }
    if (installDir.empty())
    {
        return {};
    }

    return NormalizeExistingDirectory(library / "steamapps" / "common" / installDir);
}

std::string ScanSteamLibraryFolders(const std::filesystem::path &steamRoot, uint32_t appId,
                                    const char *fallbackInstallDir)
{
    std::error_code ec;
    std::filesystem::path vdfPath = steamRoot / "config" / "libraryfolders.vdf";
    if (!std::filesystem::is_regular_file(vdfPath, ec))
    {
        vdfPath = steamRoot / "steamapps" / "libraryfolders.vdf";
        if (!std::filesystem::is_regular_file(vdfPath, ec))
        {
            return {};
        }
    }

    std::ifstream stream(vdfPath);
    if (!stream)
    {
        return {};
    }

    std::string line;
    std::string libraryStr;
    while (std::getline(stream, line))
    {
        if (!ReadQuotedVdfValueAfterKey(line, "\"path\"", libraryStr))
        {
            continue;
        }
        std::string found = TrySteamLibraryForApp(libraryStr, appId, fallbackInstallDir);
        if (!found.empty())
        {
            return found;
        }
    }
    return {};
}

#ifdef _WIN32
bool ReadWindowsRegString(HKEY root, const wchar_t *subkey, const wchar_t *value,
                          std::string &outPath)
{
    wchar_t buf[1024] = {};
    DWORD len = sizeof(buf);
    if (RegGetValueW(root, subkey, value, RRF_RT_REG_SZ, nullptr, buf, &len) != ERROR_SUCCESS)
    {
        return false;
    }
    const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    if (utf8Len <= 1)
    {
        return false;
    }
    std::string converted(size_t(utf8Len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, converted.data(), utf8Len, nullptr, nullptr);
    if (!converted.empty() && converted.back() == '\0')
    {
        converted.pop_back();
    }
    StripTrailingSeparators(converted);
    if (converted.empty())
    {
        return false;
    }
    outPath = std::move(converted);
    return true;
}
#endif

std::vector<std::string> CollectPlatformSteamRoots()
{
    std::vector<std::string> roots;
#ifdef _WIN32
    std::string regPath;
    if (ReadWindowsRegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", regPath))
    {
        roots.push_back(regPath);
    }
    if (ReadWindowsRegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam",
                             L"InstallPath", regPath))
    {
        roots.push_back(regPath);
    }
    if (ReadWindowsRegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath",
                             regPath))
    {
        roots.push_back(regPath);
    }
    roots.emplace_back("C:/Program Files (x86)/Steam");
    roots.emplace_back("C:/Program Files/Steam");
#else
    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && xdg[0] != '\0')
    {
        roots.push_back((std::filesystem::path(xdg) / "Steam").string());
    }
    if (const char *home = std::getenv("HOME"); home != nullptr && home[0] != '\0')
    {
        const std::filesystem::path homePath(home);
        static constexpr const char *kRelRoots[] = {
            ".local/share/Steam",
            ".steam/steam",
            ".steam/root",
            ".steam/debian-installation",
            ".var/app/com.valvesoftware.Steam/.local/share/Steam",
            "snap/steam/common/.local/share/Steam",
#ifdef __APPLE__
            "Library/Application Support/Steam",
#endif
        };
        for (const char *rel : kRelRoots)
        {
            roots.push_back((homePath / rel).string());
        }
    }
#endif
    return roots;
}

} // namespace

void MountEditorGameDirectory(EditorAssetSource &assets, const std::string &dir)
{
    if (dir.empty())
    {
        return;
    }
    assets.AddDirectory(dir);
    AddSortedArchivesInDir(dir, IsZipPackExt,
                           [&assets](const std::string &path) { assets.AddZip(path); });
    AddSortedArchivesInDir(
        dir, [](const std::filesystem::path &p) { return ExtensionOf(p.filename().string()) == ".pak"; },
        [&assets](const std::string &path) { assets.AddPak(path); });
}

bool DecodeEditorImageRgba(const std::vector<uint8_t> &bytes, uint32_t &outWidth,
                           uint32_t &outHeight, std::vector<uint8_t> &outRgba)
{
    if (bytes.empty() || bytes.size() > size_t(INT_MAX))
    {
        return false;
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc *pixels =
        stbi_load_from_memory(bytes.data(), int(bytes.size()), &width, &height, &channels, 4);

    if (pixels == nullptr || width <= 0 || height <= 0)
    {
        if (pixels != nullptr)
        {
            stbi_image_free(pixels);
        }

        return false;
    }

    outWidth = uint32_t(width);
    outHeight = uint32_t(height);
    outRgba.assign(pixels, pixels + size_t(width) * size_t(height) * 4);
    stbi_image_free(pixels);
    return true;
}

std::string FindSteamAppInRoots(const std::vector<std::string> &steamRoots, uint32_t appId,
                                const char *fallbackInstallDir)
{
    std::error_code ec;
    for (const std::string &rootStr : steamRoots)
    {
        if (rootStr.empty())
        {
            continue;
        }
        const std::filesystem::path rootPath(rootStr);
        if (!std::filesystem::is_directory(rootPath, ec))
        {
            continue;
        }
        std::string found = TrySteamLibraryForApp(rootPath, appId, fallbackInstallDir);
        if (!found.empty())
        {
            return found;
        }
        found = ScanSteamLibraryFolders(rootPath, appId, fallbackInstallDir);
        if (!found.empty())
        {
            return found;
        }
    }
    return {};
}

std::string FindSteamAppDirectory(uint32_t appId, const char *fallbackInstallDir)
{
    return FindSteamAppInRoots(CollectPlatformSteamRoots(), appId, fallbackInstallDir);
}

std::string SelectQuakeGameDirectoryFromRoot(const std::string &quakeRoot)
{
    std::string normalizedRoot = NormalizeExistingDirectory(quakeRoot);
    if (normalizedRoot.empty())
    {
        return {};
    }

    std::error_code ec;
    const std::filesystem::path rerelease = std::filesystem::path(normalizedRoot) / "rerelease";
    if (std::filesystem::is_directory(rerelease, ec) &&
        (std::filesystem::is_regular_file(rerelease / "QuakeEX.kpf", ec) ||
         std::filesystem::is_directory(rerelease / "id1", ec)))
    {
        return NormalizeExistingDirectory(rerelease);
    }

    return normalizedRoot;
}

std::string FindEditorDefaultGameDirectory()
{
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter(); adapter != nullptr)
    {
        if (adapter->findDefaultGameDir != nullptr)
        {
            return NormalizeExistingDirectory(adapter->findDefaultGameDir());
        }
        return {};
    }

    return SelectQuakeGameDirectoryFromRoot(FindSteamAppDirectory(2310u, "Quake"));
}

std::string FormatEditorBrowserEntryLabel(const std::string &name, bool isDir)
{
    return isDir ? (name + "/") : name;
}

namespace
{

void SplitModDirPath(const std::string &modDir, std::string &outName,
                     std::vector<std::string> &outAncestors)
{
    std::string trimmed = modDir;
    while (trimmed.size() > 1 && (trimmed.back() == '/' || trimmed.back() == '\\'))
    {
        if (trimmed.size() == 3 && trimmed[1] == ':')
        {
            break;
        }
        trimmed.pop_back();
    }

    const std::filesystem::path norm = std::filesystem::path(trimmed).lexically_normal();
    outName = norm.filename().string();
    if (outName.empty())
    {
        outName = modDir;
    }

    outAncestors.clear();
    std::filesystem::path cur = norm.parent_path();
    while (!cur.empty() && cur != cur.root_path())
    {
        const std::string seg = cur.filename().string();
        if (!seg.empty() && seg != ".")
        {
            outAncestors.push_back(seg);
        }
        const std::filesystem::path next = cur.parent_path();
        if (next == cur)
        {
            break;
        }
        cur = next;
    }
}

std::string BuildModAncestorSuffix(const std::vector<std::string> &ancestors, size_t depth)
{
    if (depth == 0 || ancestors.empty())
    {
        return {};
    }
    const size_t count = std::min(depth, ancestors.size());
    std::string suffix;
    for (size_t i = count; i > 0; --i)
    {
        if (!suffix.empty())
        {
            suffix.push_back('/');
        }
        suffix += ancestors[i - 1];
    }
    return suffix;
}

void DisambiguateModLabelGroup(const std::vector<size_t> &group,
                               const std::vector<std::string> &names,
                               const std::vector<std::vector<std::string>> &ancestors,
                               std::vector<std::string> &outLabels)
{
    if (group.size() == 1)
    {
        outLabels[group[0]] = names[group[0]];
        return;
    }

    std::vector<size_t> depths(group.size(), 1u);
    for (;;)
    {
        std::unordered_map<std::string, size_t> suffixCounts;
        std::vector<std::string> keys(group.size());
        for (size_t k = 0; k < group.size(); ++k)
        {
            keys[k] = LowerString(BuildModAncestorSuffix(ancestors[group[k]], depths[k]));
            ++suffixCounts[keys[k]];
        }

        bool expanded = false;
        for (size_t k = 0; k < group.size(); ++k)
        {
            if (suffixCounts[keys[k]] > 1 && depths[k] < ancestors[group[k]].size())
            {
                ++depths[k];
                expanded = true;
            }
        }
        if (!expanded)
        {
            break;
        }
    }

    for (size_t k = 0; k < group.size(); ++k)
    {
        const size_t idx = group[k];
        const std::string suffix = BuildModAncestorSuffix(ancestors[idx], depths[k]);
        outLabels[idx] = suffix.empty() ? names[idx] : (names[idx] + " (" + suffix + ")");
    }
}

} // namespace

std::vector<std::string> FormatEditorSwitchModLabels(const std::vector<std::string> &modDirs)
{
    if (modDirs.empty())
    {
        return {};
    }

    std::vector<std::string> names(modDirs.size());
    std::vector<std::vector<std::string>> ancestors(modDirs.size());
    std::unordered_map<std::string, std::vector<size_t>> groups;
    groups.reserve(modDirs.size());

    for (size_t i = 0; i < modDirs.size(); ++i)
    {
        SplitModDirPath(modDirs[i], names[i], ancestors[i]);
        groups[LowerString(names[i])].push_back(i);
    }

    std::vector<std::string> outLabels(modDirs.size());
    for (const auto &[key, group] : groups)
    {
        (void)key;
        DisambiguateModLabelGroup(group, names, ancestors, outLabels);
    }
    return outLabels;
}
