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

#ifndef CAUSTICS_CONSTANTS_H_
#define CAUSTICS_CONSTANTS_H_
#define CAUSTICS_MAX_BIN_LEVEL 16u
#define CAUSTICS_BIN_LEVEL_WORDS 7u
#define CAUSTICS_INDEX_HEADER_WORDS (1u + (CAUSTICS_MAX_BIN_LEVEL + 1u) * CAUSTICS_BIN_LEVEL_WORDS)
#define CAUSTICS_MAP_MAX_RESOLUTION 1024u
#define CAUSTICS_MAP_PARAMS_STRIDE 80u
#define CAUSTICS_MAP_ENERGY_SCALE 65536.0f
#define CAUSTICS_FLAG_MAP 4u
#define CAUSTICS_FLAG_PROJECTED 8u
#endif
