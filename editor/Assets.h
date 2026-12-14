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

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct EditorAssetCatalogEntry
{
    std::string path;
    std::string source;
    std::string tree;
};

struct EditorAssetVfsCallbacks
{
    std::function<bool(const std::string &path)> exists;
    std::function<bool(const std::string &path, std::vector<uint8_t> &out)> readFile;
    std::function<void(const std::string &prefix, const std::string &extension,
                       std::vector<EditorAssetCatalogEntry> &out)>
        listFiles;
};

// Resolves editor assets across loose game directories, Quake PAK archives, and ZIP/PKZ/PK3
// packs, plus optional host VFS fallbacks. Lookup is case-insensitive because Quake data mixes
// "PAK0.PAK", "maps/E1M1.BSP" and "textures/city4_2.wal" spellings in the same installation.
class EditorAssetSource
{
public:
    void Clear();
    void SetVfsCallbacks(EditorAssetVfsCallbacks callbacks);
    bool AddDirectory(const std::string &path);
    bool AddPak(const std::string &path);
    bool AddZip(const std::string &path);
    bool AddArchiveOrDirectory(const std::string &path);

    bool Exists(const std::string &name) const;
    bool ReadFile(const std::string &name, std::vector<uint8_t> &out) const;
    void ListTextureAssets(std::vector<EditorAssetCatalogEntry> &out) const;
    void ListMapAssets(std::vector<EditorAssetCatalogEntry> &out) const;
    void ListModelAssets(std::vector<EditorAssetCatalogEntry> &out) const;
    void ListFilesWithPrefixAndExtension(const std::string &prefix, const std::string &extension,
                                         std::vector<EditorAssetCatalogEntry> &out) const;

    const std::vector<std::string> &Directories() const { return m_directories; }
    const std::vector<std::string> &Archives() const { return m_archives; }

private:
    struct PakEntry
    {
        std::string name;
        uint32_t offset = 0;
        uint32_t size = 0;
    };

    struct Pak
    {
        std::string path;
        std::vector<PakEntry> entries;
    };

    struct ZipEntry
    {
        std::string name;
        uint16_t method = 0;
        uint32_t compressedSize = 0;
        uint32_t uncompressedSize = 0;
        uint32_t localHeaderOffset = 0;
    };

    struct ZipArchive
    {
        std::string path;
        std::vector<ZipEntry> entries;
    };

    const PakEntry *FindInPak(const Pak &pak, const std::string &name) const;
    const ZipEntry *FindInZip(const ZipArchive &zip, const std::string &name) const;
    bool ReadFromDirectories(const std::string &normalized, std::vector<uint8_t> &out) const;
    bool ReadFromZips(const std::string &normalized, std::vector<uint8_t> &out) const;
    bool ReadFromPaks(const std::string &normalized, std::vector<uint8_t> &out) const;

    std::vector<std::string> m_directories;
    std::vector<std::string> m_archives;
    std::vector<Pak> m_paks;
    std::vector<ZipArchive> m_zips;
    EditorAssetVfsCallbacks m_vfs;
};

// Mounts a game/mod directory and its .pkz/.pk3/.pak archives in descending override order.
void MountEditorGameDirectory(EditorAssetSource &assets, const std::string &dir);

// Decodes PNG/TGA/JPG/etc. bytes in memory into tightly-packed 8-bit RGBA pixels.
bool DecodeEditorImageRgba(const std::vector<uint8_t> &bytes, uint32_t &outWidth,
                           uint32_t &outHeight, std::vector<uint8_t> &outRgba);

// Returns the directory part of a path, without the trailing separator.
std::string EditorDirectoryOf(const std::string &path);

// Searches the given Steam root directories (and their libraryfolders.vdf libraries)
// for an installed Steam app, returning its normalized install directory or empty.
std::string FindSteamAppInRoots(const std::vector<std::string> &steamRoots, uint32_t appId,
                                const char *fallbackInstallDir);

// Searches platform-standard Steam roots (Windows registry / Linux & macOS paths)
// for an installed Steam app.
std::string FindSteamAppDirectory(uint32_t appId, const char *fallbackInstallDir);

// Given a Quake install root, prefers its `rerelease/` directory when QuakeEX.kpf or
// `rerelease/id1/` exists; otherwise returns the root itself.
std::string SelectQuakeGameDirectoryFromRoot(const std::string &quakeRoot);

// Resolves the default game directory for standalone editor browsers:
// - If an external EditorFormatAdapter is registered, uses adapter->findDefaultGameDir()
//   when provided (never falling back to Quake 1 Steam dir for non-Quake adapters).
// - Otherwise (built-in Quake 1 mode), locates Steam Quake (AppID 2310) via
//   FindSteamAppDirectory + SelectQuakeGameDirectoryFromRoot.
std::string FindEditorDefaultGameDirectory();

// Formats a directory/file browser entry label ("name/" for directories, "name" for files).
std::string FormatEditorBrowserEntryLabel(const std::string &name, bool isDir);

// Formats display labels for discovered mod directories. Unique folder names stay unadorned
// (e.g. "ad"), while case-insensitive duplicates are disambiguated by ancestor path segments
// (e.g. "id1 (Quake)", "id1 (rerelease)", or "id1 (a/build)" if parents also match).
std::vector<std::string> FormatEditorSwitchModLabels(const std::vector<std::string> &modDirs);
