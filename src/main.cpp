#include "CommandLine.h"
#include "Credentials.h"
#include "FileUtilities.h"
#include "JsonUtilities.h"
#include "Logging.h"
#include "Orchestrator.h"
#include "RuntimePaths.h"
#include "Services.h"
#include "StringUtilities.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{

int ListServices()
{
    auto const sources = DefaultCredentialSources();
    for (ServiceDefinition const& service : LoadServices())
    {
        std::string keyStatus = "no API key";
        if (!service.apiKeyEnv.empty())
        {
            // Only report whether a key is available; never its value.
            keyStatus = std::format("{} ({})", service.apiKeyEnv, FindApiKey(service, sources) ? "set" : "NOT SET");
        }
        std::println("{:<16} {}  [{}]", service.name, service.endpoint, keyStatus);
    }
    return 0;
}

// The number of turn lines in a recorded session's turn file. The count is made the tolerant way, streaming the file
// and parsing each line on its own, so the torn last line of an interrupted write is simply not counted and a missing
// or unreadable file is no turns at all rather than an error.
std::size_t CountRecordedTurns(std::filesystem::path const& turnFile)
{
    std::ifstream file{ turnFile };
    if (!file.is_open())
    {
        return 0;
    }

    std::size_t turns = 0;
    std::string line;
    while (std::getline(file, line))
    {
        json const parsed = json::parse(line, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_object())
        {
            continue;
        }
        if (auto const kind = parsed.find("kind"); kind != parsed.end() && kind->is_string() && kind->get_ref<std::string const&>() == "turn")
        {
            ++turns;
        }
    }
    return turns;
}

// A one-line excerpt of the prompt that started a recorded session: line breaks become spaces so the excerpt can never
// break the row it is printed in, and the cut is moved back onto a UTF-8 character boundary so the column never holds
// half a character. The ellipsis is the only sign that the prompt was longer.
std::string PromptExcerpt(std::string_view prompt)
{
    constexpr std::size_t MaxExcerptBytes = 60;

    std::string excerpt;
    excerpt.reserve(prompt.size());
    for (char const character : prompt)
    {
        excerpt += character == '\r' || character == '\n' ? ' ' : character;
    }
    if (excerpt.size() <= MaxExcerptBytes)
    {
        return excerpt;
    }

    excerpt.resize(MaxExcerptBytes);
    // A trailing byte with the high bit set is either a continuation byte or the first byte of a sequence whose
    // continuation bytes were cut, so dropping every one of them leaves the last kept byte a complete leading one.
    while (!excerpt.empty() && (static_cast<unsigned char>(excerpt.back()) & 0x80) != 0)
    {
        excerpt.pop_back();
    }
    excerpt += "...";
    return excerpt;
}

// Prints one line per recorded main session, oldest first, newest last, then a count. Reads only
// the manifests written by SessionRecorder, and leaves out the sessions a tool started,
// because those belong to the run that started them rather than to the resume list.
int ShowSessions(CommandLineOptions const& options)
{
    std::filesystem::path const directory = options.sessionDirectory.empty() ? GetDefaultSessionsDirectory() : options.sessionDirectory;

    if (!std::filesystem::exists(directory) || !std::filesystem::is_directory(directory))
    {
        std::print("no recorded sessions in {}\n", directory.string());
        return 0;
    }

    struct RecordedSession
    {
        std::string                    id;
        std::string                    role;
        std::string                    tag;
        std::string                    model;
        std::string                    status;
        std::string                    resumedFrom;
        std::size_t                    turns = 0;
        std::string                    prompt;
        std::filesystem::file_time_type writtenAt{};
    };

    std::vector<RecordedSession> sessions;

    try
    {
        constexpr std::string_view suffix = "_session.json";

        for (std::filesystem::directory_entry const& entry : std::filesystem::directory_iterator(directory))
        {
            if (!entry.is_regular_file())
            {
                continue;
            }

            std::string const fileName = entry.path().filename().string();
            if (!std::string_view(fileName).ends_with(suffix))
            {
                continue;
            }

            // The defaults describe a manifest that could not be read; the parse below overwrites them.
            RecordedSession session{ .id = fileName.substr(0, fileName.size() - suffix.size()), .role = "-", .tag = "-", .model = "-", .status = "unreadable", .prompt = "-" };
            bool subagent = false;
            try
            {
                json const manifest   = json::parse(RawReadTextFile(entry.path()));
                json const identity   = manifest.value("identity", json::object());
                session.id            = identity.value("id", session.id);
                session.role          = identity.value("role", std::string{ "-" });
                session.tag           = identity.value("tag", std::string{ "-" });
                // Only a session a tool started names the session that started it, so this tells the two apart even
                // though a manifest that failed to parse leaves the flag alone and is still reported.
                subagent              = !identity.value("parentId", std::string{}).empty();
                json const provenance = manifest.value("provenance", json::object());
                session.model         = provenance.value("model", std::string{ "-" });
                session.resumedFrom   = provenance.value("resumedFrom", std::string{});
                session.status        = manifest.value("complete", false) ? "complete" : "incomplete";
                json const inputs     = manifest.value("inputs", json::object());
                std::string const recordedPrompt = inputs.value("userPrompt", std::string{});
                session.prompt        = recordedPrompt.empty() ? std::string{ "-" } : PromptExcerpt(recordedPrompt);
            }
            catch (std::exception const& e)
            {
                Log(LogLevel::warning, "Failed to parse session manifest {}: {}", entry.path().filename().string(), e.what());
            }
            if (subagent)
            {
                continue;
            }
            // A finished run writes its manifest last, so this is when the session was last worked on. Nothing
            // dated is recorded inside the manifest or the turns, so the file itself is the only evidence of when.
            std::error_code timeError;
            session.writtenAt = std::filesystem::last_write_time(entry.path(), timeError);
            // Counted from the turn file rather than the manifest, because the manifest is written once and the
            // turn file grows with the run: a session interrupted mid-turn still reports the turns it completed.
            session.turns = CountRecordedTurns(directory / std::format("{}_turns.jsonl", session.id));
            sessions.push_back(std::move(session));
        }
    }
    catch (std::filesystem::filesystem_error const& error)
    {
        Log(LogLevel::warning, "could not list {}: {}", directory.string(), error.what());
    }

    if (sessions.empty())
    {
        std::print("no recorded sessions in {}\n", directory.string());
        return 0;
    }

    // Oldest first, because a session list is read at the bottom: the most recent sessions are the most relevant, and
    // printing them last keeps them on screen when there are more entries than the window holds. The id breaks a tie,
    // so that two sessions written in the same clock tick still print in a stable order.
    std::ranges::sort(sessions, [](RecordedSession const& left, RecordedSession const& right)
    {
        if (left.writtenAt != right.writtenAt)
        {
            return left.writtenAt < right.writtenAt;
        }
        return left.id < right.id;
    });

    std::println("{:<10}  {:<7}  {:<16}  {:<20}  {:<10}  {:<12}  {:>5}  {}", "id", "role", "tag", "model", "status", "resumed-from", "turns", "prompt");
    for (RecordedSession const& session : sessions)
    {
        std::string const resumedFrom = session.resumedFrom.empty() ? std::string{ "-" } : session.resumedFrom;
        std::println("{:<10}  {:<7}  {:<16}  {:<20}  {:<10}  {:<12}  {:>5}  {}", session.id, session.role, session.tag, session.model, session.status, resumedFrom, session.turns, session.prompt);
    }
    std::print("{} session(s) in {}\n", sessions.size(), directory.string());
    std::println("Continue one with --resume <id>, then type the prompt that carries on.");

    return 0;
}

}

int main(int argc, char** argv)
{
    ConfigureConsoleForUtf8();

    std::vector<std::string_view> arguments;
    arguments.reserve(argc > 0 ? static_cast<std::size_t>(argc - 1) : 0);
    for (int i = 1; i < argc; ++i)
    {
        arguments.emplace_back(argv[i]);
    }

    try
    {
        CommandLineOptions const options = ParseCommandLine(arguments);

        switch (options.action)
        {
            case CommandLineAction::printHelp:
            {
                PrintUsage();
                return 0;
            }
            case CommandLineAction::listServices:
            {
                return ListServices();
            }
            case CommandLineAction::showSessions:
            {
                return ShowSessions(options);
            }
            case CommandLineAction::run:
            {
                break;
            }
        }

        return RunOrchestrator(options);
    }
    catch (UsageError const& e)
    {
        std::print(stderr, "{}\n\n", e.what());
        PrintUsage(stderr);
        return 2;
    }
    catch (std::exception const& e)
    {
        std::print(stderr, "Fatal error: {}\n", e.what());
        return 1;
    }
}
