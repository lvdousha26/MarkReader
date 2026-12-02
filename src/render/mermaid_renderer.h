#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mr {

// Mermaid is an optional helper installed beside the application.
bool MermaidRendererAvailable();

// Render Mermaid source to PNG bytes. An empty result means that the optional
// helper is unavailable or rejected the diagram.
std::vector<uint8_t> RenderMermaidPng(const std::wstring& source);

}  // namespace mr
