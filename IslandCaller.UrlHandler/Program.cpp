#define NOMINMAX
#include <windows.h>
#include <urlmon.h>
#include <wrl/client.h>
#include <charconv>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace {
constexpr auto pipeName = LR"(\\.\pipe\IslandCaller.Lite)";

// 参数的合法取值均为 ASCII。先拆分查询串，再解码，避免转义的分隔符改变参数边界。
std::string decode(std::wstring_view value)
{
    std::string result;
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] > 127) return {};
        if (value[i] != '%') {
            result += static_cast<char>(value[i]);
            continue;
        }
        if (i + 2 >= value.size() || value[i + 1] > 127 || value[i + 2] > 127) return {};
        const char hex[] = {static_cast<char>(value[i + 1]), static_cast<char>(value[i + 2])};
        unsigned byte = 0;
        if (std::from_chars(hex, hex + 2, byte, 16).ptr != hex + 2 || byte > 127) return {};
        result += static_cast<char>(byte);
        i += 2;
    }
    return result;
}

std::string makeRequest(const wchar_t* argument)
{
    Microsoft::WRL::ComPtr<IUri> uri;
    if (!argument || FAILED(CreateUri(argument, Uri_CREATE_NO_DECODE_EXTRA_INFO, 0, &uri))) {
        std::fputs("用法：IslandCaller.UrlHandler <URI>（查询参数需包含 count 和 gender）\n", stderr);
        return {};
    }

    BSTR raw = nullptr;
    uri->GetQuery(&raw);
    const std::wstring storage = raw ? raw : L"";
    SysFreeString(raw);
    std::wstring_view query(storage);
    while (!query.empty() && query.front() == '?') query.remove_prefix(1);

    std::optional<std::string> countText, gender;
    while (!query.empty()) {
        const auto end = query.find('&');
        const auto part = query.substr(0, end);
        const auto separator = part.find('=');
        if (separator != part.npos) {
            auto key = decode(part.substr(0, separator));
            for (auto& c : key) {
                if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            }
            const auto value = part.substr(separator + 1);
            if (key == "count" && !countText) countText = decode(value);
            if (key == "gender" && !gender) gender = decode(value);
        }
        if (end == query.npos) break;
        query.remove_prefix(end + 1);
    }

    std::string_view number = countText ? std::string_view(*countText) : "";
    constexpr auto spaces = " \t\r\n\v\f";
    number.remove_suffix(number.size() - (number.find_last_not_of(spaces) + 1));
    if (!number.empty()) number.remove_prefix(number.find_first_not_of(spaces));
    if (!number.empty() && number.front() == '+') number.remove_prefix(1);
    int count = 0;
    const auto last = number.data() + number.size();
    const auto parsed = std::from_chars(number.data(), last, count);
    if (parsed.ec != std::errc{} || parsed.ptr != last || count <= 0) {
        std::fputs("count 必须为正整数。\n", stderr);
        return {};
    }
    if (gender != "all" && gender != "male" && gender != "female") {
        std::fputs("gender 必须为 all、male 或 female。\n", stderr);
        return {};
    }

    return R"({"jsonrpc":"2.0","version":"1.0","method":"getRandomStudent",)"
           R"("params":{"clientName":"IslandCaller.UrlHandler","count":)" + std::to_string(count)
        + R"(,"gender":")" + *gender + R"(","notify":true},"id":1})";
}

int pipeError(DWORD error)
{
    std::fprintf(stderr, "请求 IslandCaller 失败（Win32 错误 %lu）。\n", error);
    return 3;
}

int exchangeRequest(HANDLE pipe, const std::string& request)
{
    DWORD bytes = 0;
    if (!WriteFile(pipe, request.data(), static_cast<DWORD>(request.size()), &bytes, nullptr))
        return pipeError(GetLastError());
    if (bytes != request.size()) return pipeError(ERROR_WRITE_FAULT);

    char buffer[4096];
    while (ReadFile(pipe, buffer, sizeof(buffer), &bytes, nullptr)) {
        if (!bytes) return 0;
        std::fwrite(buffer, 1, bytes, stdout);
    }
    const DWORD error = GetLastError();
    if (error != ERROR_BROKEN_PIPE && error != ERROR_PIPE_NOT_CONNECTED) return pipeError(error);
    std::putchar('\n');
    return 0;
}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
#ifdef _DEBUG
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* stream;
        freopen_s(&stream, "CONOUT$", "w", stdout);
        freopen_s(&stream, "CONOUT$", "w", stderr);
    }
#endif
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const auto request = makeRequest(argc == 2 ? argv[1] : nullptr);
    LocalFree(argv);
    if (request.empty()) return 1;

    const auto deadline = GetTickCount64() + 5000;
    while (GetTickCount64() < deadline) {
        HANDLE pipe = CreateFileW(pipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                  OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            const int result = exchangeRequest(pipe, request);
            CloseHandle(pipe);
            return result;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) return pipeError(error);
        // 服务端还未创建管道时，WaitNamedPipe 会立即返回。
        if (error == ERROR_FILE_NOT_FOUND) Sleep(25);
        else WaitNamedPipeW(pipeName, 50);
    }
    std::fputs("连接 IslandCaller 主程序超时，请确认主程序已启动。\n", stderr);
    return 2;
}
