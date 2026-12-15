#pragma once

#include <windows.h>
#include <string>
#include <string_view>

namespace offscreen_launcher
{
inline bool BuildCommand(std::string_view config, const std::string &target,
    std::string_view arguments, std::wstring &command)
{
    // Accept exactly one generated RUN line. The interactive reader tolerates
    // duplicate keys and truncated lines, which could silently change the run.
    constexpr std::string_view defaults = " -simulationMode parallel -workerPolicy auto";
    constexpr std::string_view prefix = "RUN = . ";
    const auto expected = std::string(prefix) + target + std::string(defaults);
    if ((config != expected + "\n" && config != expected + "\r\n") ||
        target.empty() || target.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != std::string::npos ||
        defaults.size() + 1 + arguments.size() >= 256)
        return false;

    // Keep the legacy 19-token limit but never edit or truncate the raw tail.
    int tokens = 0;
    for (size_t i = 0; i < arguments.size(); ++i)
    {
        if (arguments[i] < ' ' || arguments[i] > '~') return false;
        if (arguments[i] != ' ' && (!i || arguments[i - 1] == ' '))
        {
            if (++tokens > 19 || arguments.substr(i, arguments.find(' ', i) - i) == "GrabPatches")
                return false;
        }
    }
    if (!tokens) return false;

    // The generated basename, defaults and benchmark options are ASCII.
    const auto run = config.substr(prefix.size(), target.size() + defaults.size());
    command.assign(run.begin(), run.end());
    command += L' ';
    command.append(arguments.begin(), arguments.end());
    return true;
}

inline int StartAndWait(const std::wstring &game, const std::wstring &directory, std::wstring &command)
{
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW | STARTF_FORCEOFFFEEDBACK;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION child = {};
    // Never allow command-line probing or a search of the caller's PATH.
    if (!CreateProcessW(game.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, directory.c_str(), &startup, &child))
        return 3;
    CloseHandle(child.hThread);
    DWORD status = 0;
    const bool finished = WaitForSingleObject(child.hProcess, INFINITE) == WAIT_OBJECT_0 &&
        GetExitCodeProcess(child.hProcess, &status);
    CloseHandle(child.hProcess);
    return finished ? static_cast<int>(status) : 3;
}

namespace detail
{
inline bool GamePathRoundTrips(const std::wstring &game, UINT codePage)
{
    if (game.size() >= MAX_PATH) return false;

    // WinMain resets the working directory from its narrow module path.
    // Match the default conversion (including UTF-8 ACP) and reject any
    // substitution or best-fit mapping that changes a UTF-16 code unit.
    char encoded[MAX_PATH];
    const int bytes = WideCharToMultiByte(codePage, 0, game.c_str(), -1, encoded, MAX_PATH, nullptr, nullptr);
    if (!bytes) return false;
    wchar_t decoded[MAX_PATH];
    const int units = MultiByteToWideChar(codePage, 0, encoded, bytes, decoded, MAX_PATH);
    return units == static_cast<int>(game.size()) + 1 &&
        std::char_traits<wchar_t>::compare(decoded, game.c_str(), game.size() + 1) == 0;
}
} // namespace detail

inline bool ResolvePaths(std::wstring &configPath, const std::string &target,
    std::wstring &directory, std::wstring &game)
{
    if (configPath.size() >= MAX_PATH) return false;
    const auto slash = configPath.rfind(L'\\');
    const auto dot = configPath.rfind(L'.');
    if (slash == std::wstring::npos || dot == std::wstring::npos || dot <= slash) return false;
    directory = configPath.substr(0, slash + 1);
    configPath.replace(dot, std::wstring::npos, L".lcf");
    if (configPath.size() >= MAX_PATH || target.size() >= MAX_PATH - directory.size()) return false;
    game = directory + std::wstring(target.begin(), target.end());
    return detail::GamePathRoundTrips(game, CP_ACP);
}

inline int Run(const std::string &target, const char *arguments)
{
    // Inherit the quiet error mode across CreateProcess, including loader failures.
    const UINT flags = SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX;
    const UINT previous = SetErrorMode(flags);
    SetErrorMode(previous | flags);

    wchar_t module[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, module, MAX_PATH);
    if (!length || length >= MAX_PATH) return 2;
    std::wstring configPath(module, length), directory, game;
    if (!ResolvePaths(configPath, target, directory, game)) return 2;

    HANDLE file = CreateFileW(configPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 2;
    char config[256];
    DWORD count = 0;
    const bool read = ReadFile(file, config, sizeof(config), &count, nullptr) != FALSE;
    CloseHandle(file);
    std::wstring command;
    if (!read || count == sizeof(config) || !BuildCommand({config, count}, target, arguments, command))
        return 2;
    return StartAndWait(game, directory, command);
}
} // namespace offscreen_launcher
