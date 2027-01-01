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

#include "EditorAiTexture.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct EditorAiPromptPreset
{
    const char *id;
    const char *label;
    const char *prompt;
    bool preservePixelArt = false;
    EditorAiTextureStyle defaultStyle = EditorAiTextureStyle::Realism;
    const char *heightPrompt = "";
    const char *normalPrompt = "";
    const char *glossPrompt = "";
};

struct EditorAiGeminiHttpResponse
{
    long statusCode = 0;
    std::string body;
    bool cancelled = false;
    std::string transportError;
};

struct ParsedGeminiImageResponse
{
    bool hasImage = false;
    std::string mimeType;
    std::vector<uint8_t> imageBytes;
    std::string textMessage;
    std::string errorMessage;
};

using EditorAiGeminiTransportFn = std::function<bool(
    const std::string &url, const std::string &apiKey, const std::string &requestBody,
    const std::atomic<bool> *cancelRequested, EditorAiGeminiHttpResponse &outResp)>;

const std::vector<EditorAiPromptPreset> &GetEditorAiPromptPresets();
const std::vector<std::string> &GetEditorAiGeminiModelPresets();
std::string SanitizeGeminiModelId(std::string_view modelId);
std::string SelectGeminiAspectRatio(uint32_t width, uint32_t height);
void ComputeEditorAiGeminiTargetDimensions(uint32_t srcW, uint32_t srcH,
                                           std::string_view geminiImageSize,
                                           uint32_t &outW, uint32_t &outH);
struct EditorAiGridStripRequest
{
    uint32_t workW = 0;
    uint32_t workH = 0;
    bool hasLeft = false;
    bool hasRight = false;
    bool hasTop = false;
    bool hasBottom = false;
    uint32_t maxLeft = 0;
    uint32_t maxRight = 0;
    uint32_t maxTop = 0;
    uint32_t maxBottom = 0;
};

uint32_t SelectGeminiStitchedStripSize(uint32_t workW, uint32_t workH, uint32_t refScaledW,
                                       uint32_t refScaledH, EditorAiReferenceEdge edge);
void SelectGeminiGridStripSizes(const EditorAiGridStripRequest &in, uint32_t &outStripL,
                                uint32_t &outStripR, uint32_t &outStripT, uint32_t &outStripB);

bool EncodeEditorRgbPng(uint32_t width, uint32_t height, const std::vector<uint8_t> &rgba,
                        std::vector<uint8_t> &outPng);
std::string EncodeBase64(const uint8_t *data, size_t size);
bool DecodeBase64(std::string_view text, std::vector<uint8_t> &outBytes);

std::string BuildGeminiPbrPrompt(const EditorAiInferenceRequest &req);
std::string BuildGeminiGenerateContentJson(const std::string &prompt, const std::string &pngBase64,
                                           const std::string &aspectRatio,
                                           const std::string &imageSize);
std::string BuildGeminiGenerateContentJsonWithImages(const std::string &prompt,
                                                     const std::vector<std::string> &pngBase64Images,
                                                     const std::string &aspectRatio,
                                                     const std::string &imageSize);
bool ParseGeminiGenerateContentResponse(const std::string &responseJson,
                                        ParsedGeminiImageResponse &out);

bool PostGeminiGenerateContentHttps(const std::string &url, const std::string &apiKey,
                                    const std::string &requestBody,
                                    const std::atomic<bool> *cancelRequested,
                                    EditorAiGeminiHttpResponse &outResp);

struct EditorAiBatchResult
{
    std::vector<EditorAiInferenceResult> items;
    bool cancelled = false;
    std::string errorMessage;
};

EditorAiInferenceResult RunEditorAiGeminiInferenceWithTransport(
    const EditorAiInferenceRequest &req, const EditorAiGeminiTransportFn &transport,
    const std::atomic<bool> *cancelRequested = nullptr);
EditorAiInferenceResult RunEditorAiGeminiInference(
    const EditorAiInferenceRequest &req, const std::atomic<bool> *cancelRequested = nullptr);
EditorAiBatchResult RunEditorAiGeminiBatchWithTransport(
    const std::vector<EditorAiInferenceRequest> &requests,
    const EditorAiGeminiTransportFn &transport,
    const EditorAiProgressCallback &progressCb,
    const std::atomic<bool> *cancelRequested = nullptr);
EditorAiBatchResult RunEditorAiInferenceBatch(
    const std::vector<EditorAiInferenceRequest> &requests,
    const EditorAiProgressCallback &progressCb,
    const std::atomic<bool> *cancelRequested = nullptr);
void CancelActiveEditorAiGeminiRequest();
