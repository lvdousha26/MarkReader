#include "render/mermaid_renderer.h"

#include "core/types.h"

#include <windows.h>

#include <algorithm>
#include <array>

namespace mr {
namespace {

constexpr DWORD kRenderTimeoutMs = 2000;
constexpr ULONGLONG kMaxPngBytes = 16ull * 1024ull * 1024ull;
constexpr size_t kMaxSourceBytes = 4u * 1024u * 1024u;

std::wstring RendererPath() {
    return GetExecutableDir() + L"\\plugins\\mermaid\\mmdr.exe";
}

bool IsRegularFile(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring QuoteArgument(const std::wstring& value) {
    // All paths are generated or obtained from GetModuleFileNameW. Escaping
    // backslashes before quotes keeps this suitable for CommandLineToArgvW.
    std::wstring quoted;
    quoted.reserve(value.size() + 2);
    quoted.push_back(L'"');
    size_t backslashes = 0;
    for (wchar_t ch : value) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
            backslashes = 0;
        } else {
            quoted.append(backslashes, L'\\');
            backslashes = 0;
            quoted.push_back(ch);
        }
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

bool WriteUtf8File(const std::wstring& path, const std::string& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    size_t offset = 0;
    bool ok = true;
    while (offset < bytes.size()) {
        const DWORD count = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + offset, count, &written, nullptr) || written != count) {
            ok = false;
            break;
        }
        offset += written;
    }
    CloseHandle(file);
    return ok;
}

std::wstring MakeTempDirectory() {
    std::array<wchar_t, 32768> temp_path{};
    const DWORD length = GetTempPathW(static_cast<DWORD>(temp_path.size()), temp_path.data());
    if (length == 0 || length >= temp_path.size()) return {};

    const std::wstring base(temp_path.data(), length);
    const DWORD pid = GetCurrentProcessId();
    const ULONGLONG tick = GetTickCount64();
    for (unsigned int attempt = 0; attempt != 32; ++attempt) {
        const std::wstring candidate = base + L"MarkReaderMermaid-" + std::to_wstring(pid) + L"-" +
                                       std::to_wstring(tick) + L"-" + std::to_wstring(attempt);
        if (CreateDirectoryW(candidate.c_str(), nullptr)) return candidate;
        if (GetLastError() != ERROR_ALREADY_EXISTS) return {};
    }
    return {};
}

void RemoveTempFiles(const std::wstring& directory, const std::wstring& input,
                     const std::wstring& output) {
    DeleteFileW(input.c_str());
    DeleteFileW(output.c_str());
    RemoveDirectoryW(directory.c_str());
}

std::vector<uint8_t> ReadPng(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};

    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= 24 &&
              static_cast<ULONGLONG>(size.QuadPart) <= kMaxPngBytes;
    std::vector<uint8_t> bytes;
    if (ok) {
        bytes.resize(static_cast<size_t>(size.QuadPart));
        size_t offset = 0;
        while (offset < bytes.size()) {
            const DWORD count = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 1u << 20));
            DWORD read = 0;
            if (!ReadFile(file, bytes.data() + offset, count, &read, nullptr) || read != count) {
                ok = false;
                break;
            }
            offset += read;
        }
    }
    CloseHandle(file);
    if (!ok || bytes.size() < 8 ||
        !std::equal(bytes.begin(), bytes.begin() + 8,
                    std::array<uint8_t, 8>{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a}.begin())) {
        return {};
    }
    return bytes;
}

}  // namespace

bool MermaidRendererAvailable() {
    return IsRegularFile(RendererPath());
}

std::vector<uint8_t> RenderMermaidPng(const std::wstring& source) {
    if (source.empty() || !MermaidRendererAvailable()) return {};

    const std::wstring directory = MakeTempDirectory();
    if (directory.empty()) return {};
    const std::wstring input = directory + L"\\diagram.mmd";
    const std::wstring output = directory + L"\\diagram.png";
    const std::string utf8 = WideToUtf8(source);
    if (utf8.empty() || utf8.size() > kMaxSourceBytes || !WriteUtf8File(input, utf8)) {
        RemoveTempFiles(directory, input, output);
        return {};
    }

    std::wstring command = QuoteArgument(RendererPath()) + L" -i " + QuoteArgument(input) +
                           L" -o " + QuoteArgument(output) + L" -e png --fastText";
    std::vector<wchar_t> command_line(command.begin(), command.end());
    command_line.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(RendererPath().c_str(), command_line.data(), nullptr, nullptr,
                                        FALSE, CREATE_NO_WINDOW, nullptr, GetExecutableDir().c_str(),
                                        &startup, &process);
    if (!started) {
        RemoveTempFiles(directory, input, output);
        return {};
    }

    const DWORD wait_result = WaitForSingleObject(process.hProcess, kRenderTimeoutMs);
    if (wait_result != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 500);
    }

    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    std::vector<uint8_t> result;
    if (wait_result == WAIT_OBJECT_0 && exit_code == 0) result = ReadPng(output);
    RemoveTempFiles(directory, input, output);
    return result;
}

}  // namespace mr
