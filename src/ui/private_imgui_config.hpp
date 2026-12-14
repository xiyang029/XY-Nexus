#pragma once

// The same add-on also uses ReShade's ImGui function table. Give the private
// implementation different symbols, including the classes with table wrappers.
#define ImGui NexusImGui
#define ImGuiContext NexusImGuiContext
struct NexusImGuiContext;
inline thread_local NexusImGuiContext* GNexusImGui = nullptr;
#define GImGui GNexusImGui
#define ImVector NexusImVector
#define ImGuiIO NexusImGuiIO
#define ImGuiPlatformIO NexusImGuiPlatformIO
#define ImGuiViewport NexusImGuiViewport
#define ImGuiListClipper NexusImGuiListClipper
#define ImGuiStorage NexusImGuiStorage
#define ImFont NexusImFont
#define ImFontAtlas NexusImFontAtlas
#define ImFontBaked NexusImFontBaked
#define ImFontConfig NexusImFontConfig
#define ImDrawData NexusImDrawData
#define ImDrawList NexusImDrawList
#define ImDrawListSplitter NexusImDrawListSplitter
#define ImDrawListSharedData NexusImDrawListSharedData
#define ImDrawCmd NexusImDrawCmd
#define ImDrawChannel NexusImDrawChannel
#define ImTextureData NexusImTextureData
#define ImTextureRef NexusImTextureRef
