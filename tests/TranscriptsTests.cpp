#include "Tools/transcripts.h"

#include "TestUtilities.h"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{

// Twenty more transcripts than the default file cap holds, named so that the last name is also the newest
// write time: the name-ordered cap drops exactly that file, which is the one a session writes last about itself.
constexpr std::size_t TranscriptFileCount = TranscriptsMaxFiles + 20;

// The three transcripts that carry something a search can find, at the ranks the tests below ask about.
std::string TranscriptSessionId(std::size_t index)
{
    return std::format("{:02}", index);
}

std::string TranscriptFileName(std::size_t index)
{
    return TranscriptSessionId(index) + std::string{ TranscriptsFileSuffix };
}

std::filesystem::path CreateTranscriptDirectory()
{
    std::filesystem::path const directory = CreateTempDirectory("kern_transcripts_tests_");

    // One minute per file from a day-old start keeps every write time distinct, even on a file system whose
    // timestamps are coarser than a nanosecond.
    auto const base = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24);

    for (std::size_t index = 0; index < TranscriptFileCount; ++index)
    {
        std::string text = "nothing to see here";
        if (index == TranscriptFileCount - 1)
        {
            text = "marker-newest";
        }
        else if (index == 2)
        {
            text = "marker-third";
        }
        else if (index == 0)
        {
            text = "marker-oldest";
        }

        std::ofstream file{ directory / TranscriptFileName(index) };
        file << std::format("{{\"kind\":\"user\",\"turn\":1,\"text\":\"{}\"}}\n", text);
        file.close();

        std::error_code writeTimeError;
        std::filesystem::last_write_time(directory / TranscriptFileName(index), base + std::chrono::seconds(index * 60), writeTimeError);
        Expect(!writeTimeError, "a transcript test must be able to set a write time");
    }

    return directory;
}

json SearchIn(std::filesystem::path const& directory, json arguments, std::string_view callerSessionId = {})
{
    arguments["directory"] = directory.generic_string();

    ToolsRuntimeContext const context{};
    return SearchTranscriptsTool(arguments, context, callerSessionId);
}

// A session as the recorder writes one: the manifest records the identity and, when it has them, the session that
// created it and the session it continued, so that a scope can resolve the relations instead of inferring them.
void CreateSession(std::filesystem::path const& directory, std::string const& id, std::string const& parentId,
                   std::string const& resumedFrom, std::string const& marker)
{
    json manifest{
        { "schemaVersion", 5 },
        { "identity", { { "id", id }, { "parentId", parentId } } },
    };
    if (!resumedFrom.empty())
    {
        manifest["provenance"] = json{ { "resumedFrom", resumedFrom } };
    }

    std::ofstream manifestFile{ directory / (id + std::string{ TranscriptsManifestSuffix }) };
    manifestFile << manifest.dump() << "\n";
    manifestFile.close();

    std::ofstream turnsFile{ directory / (id + std::string{ TranscriptsFileSuffix }) };
    turnsFile << std::format("{{\"kind\":\"user\",\"turn\":1,\"text\":\"{}\"}}\n", marker);
    turnsFile.close();

    Expect(std::filesystem::exists(directory / (id + std::string{ TranscriptsFileSuffix })), "a session fixture must write its transcript");
}

// The sessions the scope cases are about: a caller, the subagent it created, the session it was resumed from, and a
// session related to none of them. Every transcript carries one distinctive marker, which is what a case searches for.
std::filesystem::path CreateSessionScopeDirectory()
{
    std::filesystem::path const directory = CreateTempDirectory("kern_transcripts_scopes_");

    CreateSession(directory, "caller-1", {}, "ancestor-1", "marker-caller");
    CreateSession(directory, "child-1", "caller-1", {}, "marker-child");
    CreateSession(directory, "ancestor-1", {}, {}, "marker-ancestor");
    CreateSession(directory, "other-1", {}, {}, "marker-other");

    return directory;
}

} // namespace

int main()
{
    std::filesystem::path const directory      = CreateTranscriptDirectory();
    std::filesystem::path const scopeDirectory = CreateSessionScopeDirectory();

    std::println("the newest transcript is searched first, not the first one by name");
    {
        json const answer = SearchIn(directory, json{ { "pattern", "marker-newest" }, { "scope", "directory" } }, TranscriptSessionId(0));

        ExpectEqual(answer["ok"].get<bool>(), true, "a search of an existing directory must succeed");
        ExpectEqual(answer["returned"].get<std::size_t>(), std::size_t{ 1 }, "the match in the newest transcript must be found");
        ExpectEqual(answer["matches"][0]["file"].get<std::string>(), TranscriptFileName(TranscriptFileCount - 1),
                    "the match must be reported in the last-named, newest transcript");
        ExpectEqual(answer["files_searched"].get<std::size_t>(), TranscriptsMaxFiles, "the default cap must search 50 files");
        ExpectEqual(answer["files_truncated"].get<bool>(), true, "the files beyond the default cap must be reported as left out");
        ExpectEqual(answer["truncated"].get<bool>(), false, "the match cap did not cut the scan short");
    }

    std::println("the files parameter lowers the number of files searched");
    {
        json const answer = SearchIn(directory, json{ { "pattern", "marker-newest" }, { "files", 1 }, { "scope", "directory" } }, TranscriptSessionId(0));

        ExpectEqual(answer["ok"].get<bool>(), true, "a search with a small file cap must succeed");
        ExpectEqual(answer["files_searched"].get<std::size_t>(), std::size_t{ 1 }, "a file cap of 1 must search one file");
        ExpectEqual(answer["returned"].get<std::size_t>(), std::size_t{ 1 }, "the single searched file is the newest one and holds the match");
        ExpectEqual(answer["files_truncated"].get<bool>(), true, "the files beyond a cap of 1 must be reported as left out");

        json const skipped = SearchIn(directory, json{ { "pattern", "marker-third" }, { "files", 1 }, { "scope", "directory" } }, TranscriptSessionId(0));

        ExpectEqual(skipped["returned"].get<std::size_t>(), std::size_t{ 0 }, "a file cap of 1 must not reach the third-newest transcript");
        ExpectEqual(skipped["truncated"].get<bool>(), false, "a search that found nothing must not claim the match cap cut it short");
    }

    std::println("the files parameter raises the cap above the default and reaches an older transcript");
    {
        json const capped = SearchIn(directory, json{ { "pattern", "marker-oldest" }, { "scope", "directory" } }, TranscriptSessionId(0));

        ExpectEqual(capped["returned"].get<std::size_t>(), std::size_t{ 0 }, "the default cap must skip the oldest transcript");
        ExpectEqual(capped["files_truncated"].get<bool>(), true, "the default cap must report the skipped files");

        json const raised = SearchIn(directory, json{ { "pattern", "marker-oldest" }, { "files", TranscriptFileCount }, { "scope", "directory" } }, TranscriptSessionId(0));

        ExpectEqual(raised["ok"].get<bool>(), true, "a file cap above the default must be accepted");
        ExpectEqual(raised["files_searched"].get<std::size_t>(), TranscriptFileCount, "a raised cap must search every file");
        ExpectEqual(raised["returned"].get<std::size_t>(), std::size_t{ 1 }, "a raised cap must reach the oldest transcript");
        ExpectEqual(raised["matches"][0]["file"].get<std::string>(), TranscriptFileName(0), "the match must be reported in the oldest transcript");
        ExpectEqual(raised["files_truncated"].get<bool>(), false, "a search of every file must report nothing left out");
    }

    std::println("an out-of-range files value is refused instead of clamped");
    {
        json const tooMany = SearchIn(directory, json{ { "pattern", "marker-newest" }, { "files", TranscriptsMaxFilesCeiling + 1 }, { "scope", "directory" } }, TranscriptSessionId(0));

        ExpectEqual(tooMany["ok"].get<bool>(), false, "a file cap over the ceiling must not report ok");
        ExpectEqual(tooMany["errorCode"].get<std::string>(), std::string("invalid_argument"), "a file cap over the ceiling must fail as invalid_argument");
        Expect(tooMany["summary"].get<std::string>().find(std::to_string(TranscriptsMaxFilesCeiling)) != std::string::npos,
               "a file cap over the ceiling must name that ceiling in its error");

        json const zero = SearchIn(directory, json{ { "pattern", "marker-newest" }, { "files", 0 }, { "scope", "directory" } }, TranscriptSessionId(0));

        ExpectEqual(zero["ok"].get<bool>(), false, "a file cap of 0 must not report ok");
        ExpectEqual(zero["errorCode"].get<std::string>(), std::string("invalid_argument"), "a file cap of 0 must fail as invalid_argument");
        ExpectEqual(zero["files_searched"].get<std::size_t>(), std::size_t{ 0 }, "a refused call must report that it searched nothing");
    }

    std::println("the default scope searches the whole logical session, the caller and the session it was resumed from");
    {
        json const answer = SearchIn(scopeDirectory, json{ { "pattern", "marker-caller" } }, "caller-1");

        ExpectEqual(answer["ok"].get<bool>(), true, "a search of the caller's own transcript must succeed");
        ExpectEqual(answer["scope"].get<std::string>(), std::string("session"), "the default scope must be resolved and reported as 'session'");
        ExpectEqual(answer["sessions_searched"].get<std::size_t>(), std::size_t{ 2 }, "the default scope must resolve to the caller and the session it was resumed from");
        ExpectEqual(answer["returned"].get<std::size_t>(), std::size_t{ 1 }, "the caller's own marker must be found");

        json const ancestor = SearchIn(scopeDirectory, json{ { "pattern", "marker-ancestor" } }, "caller-1");

        ExpectEqual(ancestor["returned"].get<std::size_t>(), std::size_t{ 1 }, "the session the caller was resumed from is part of the default scope");

        json const elsewhere = SearchIn(scopeDirectory, json{ { "pattern", "marker-other" } }, "caller-1");

        ExpectEqual(elsewhere["sessions_searched"].get<std::size_t>(), std::size_t{ 2 }, "the default scope must not widen to the directory");
        ExpectEqual(elsewhere["returned"].get<std::size_t>(), std::size_t{ 0 }, "a marker only another session holds must not be found");
    }

    std::println("an unknown caller with no session id is refused instead of widened to the directory");
    {
        json const answer = SearchIn(scopeDirectory, json{ { "pattern", "marker-caller" } });

        ExpectEqual(answer["ok"].get<bool>(), false, "an empty caller id must not report ok");
        ExpectEqual(answer["errorCode"].get<std::string>(), std::string("invalid_argument"), "an empty caller id must fail as invalid_argument");
        ExpectEqual(answer["sessions_searched"].get<std::size_t>(), std::size_t{ 0 }, "a refused call must report that it searched no session");
        ExpectEqual(answer["files_searched"].get<std::size_t>(), std::size_t{ 0 }, "a refused call must have fallen back to no file at all");
        Expect(answer["matches"].empty(), "a refused call must not have searched the directory");
    }

    std::println("the subagents scope reaches a child session but not an unrelated one");
    {
        json const child = SearchIn(scopeDirectory, json{ { "pattern", "marker-child" }, { "scope", "subagents" } }, "caller-1");

        ExpectEqual(child["ok"].get<bool>(), true, "a subagents search must succeed");
        ExpectEqual(child["scope"].get<std::string>(), std::string("subagents"), "the requested scope must be reported back");
        ExpectEqual(child["sessions_searched"].get<std::size_t>(), std::size_t{ 3 }, "the subagents scope must resolve to the caller, the session it was resumed from, and its child");
        ExpectEqual(child["returned"].get<std::size_t>(), std::size_t{ 1 }, "the child session's marker must be found");

        json const unrelated = SearchIn(scopeDirectory, json{ { "pattern", "marker-other" }, { "scope", "subagents" } }, "caller-1");

        ExpectEqual(unrelated["returned"].get<std::size_t>(), std::size_t{ 0 }, "a session outside the caller's tree must not be searched");
    }

    std::println("the lineage scope is accepted and resolves to the whole logical session");
    {
        json const answer = SearchIn(scopeDirectory, json{ { "pattern", "marker-ancestor" }, { "scope", "lineage" } }, "caller-1");

        ExpectEqual(answer["ok"].get<bool>(), true, "a lineage search must succeed");
        ExpectEqual(answer["sessions_searched"].get<std::size_t>(), std::size_t{ 2 }, "the lineage scope must resolve to the caller plus the session it was resumed from");
        ExpectEqual(answer["returned"].get<std::size_t>(), std::size_t{ 1 }, "the resumed-from ancestor's marker must be found");
    }

    std::println("the lineage scope resolves to exactly what the session scope resolves to");
    {
        // The synonym must not drift: both scopes name the same sessions and return the same matches for the same pattern.
        json const bySession  = SearchIn(scopeDirectory, json{ { "pattern", "marker-" }, { "scope", "session" } }, "caller-1");
        json const byLineage  = SearchIn(scopeDirectory, json{ { "pattern", "marker-" }, { "scope", "lineage" } }, "caller-1");

        ExpectEqual(bySession["sessions_searched"].get<std::size_t>(), byLineage["sessions_searched"].get<std::size_t>(),
                    "session and lineage must resolve to the same number of sessions");
        ExpectEqual(byLineage["sessions_searched"].get<std::size_t>(), std::size_t{ 2 }, "both must resolve to the caller and the session it was resumed from");
        ExpectEqual(bySession["returned"].get<std::size_t>(), byLineage["returned"].get<std::size_t>(),
                    "session and lineage must return the same number of matches");
        Expect(bySession["matches"] == byLineage["matches"], "session and lineage must return the same matches");
        ExpectEqual(bySession["sessions"].get<std::vector<std::string>>(),
                    std::vector<std::string>{ "ancestor-1", "caller-1" }, "both must report the same two sessions");
    }

    std::println("the directory scope searches every session, including an unrelated one");
    {
        json const answer = SearchIn(scopeDirectory, json{ { "pattern", "marker-other" }, { "scope", "directory" } }, "caller-1");

        ExpectEqual(answer["ok"].get<bool>(), true, "a directory search must succeed");
        ExpectEqual(answer["returned"].get<std::size_t>(), std::size_t{ 1 }, "the unrelated session's marker must be found");
        Expect(answer["sessions_searched"].get<std::size_t>() > 1, "the directory scope must report more than one session searched");
    }

    std::println("an explicit session id is matched exactly, so a prefix of it names nothing");
    {
        json const exact = SearchIn(scopeDirectory, json{ { "pattern", "marker-other" }, { "session_id", "other-1" } }, "caller-1");

        ExpectEqual(exact["ok"].get<bool>(), true, "an exact session id must succeed");
        ExpectEqual(exact["scope"].get<std::string>(), std::string("session_id"), "an explicit session id must be the resolved scope");
        ExpectEqual(exact["sessions_searched"].get<std::size_t>(), std::size_t{ 1 }, "a named session must resolve to that one session");
        ExpectEqual(exact["returned"].get<std::size_t>(), std::size_t{ 1 }, "the named session's marker must be found");

        json const prefix = SearchIn(scopeDirectory, json{ { "pattern", "marker-other" }, { "session_id", "oth" } }, "caller-1");

        ExpectEqual(prefix["ok"].get<bool>(), true, "a prefix that names no session is an empty search rather than an error");
        ExpectEqual(prefix["returned"].get<std::size_t>(), std::size_t{ 0 }, "a short prefix of a real id must not match that session");
        ExpectEqual(prefix["sessions_searched"].get<std::size_t>(), std::size_t{ 1 }, "a named prefix is still one session id, found or not");
    }

    std::println("an unknown scope is refused and names the accepted values");
    {
        json const answer = SearchIn(scopeDirectory, json{ { "pattern", "marker-caller" }, { "scope", "everywhere" } }, "caller-1");

        ExpectEqual(answer["ok"].get<bool>(), false, "an unknown scope must not report ok");
        ExpectEqual(answer["errorCode"].get<std::string>(), std::string("invalid_argument"), "an unknown scope must fail as invalid_argument");
        ExpectEqual(answer["sessions_searched"].get<std::size_t>(), std::size_t{ 0 }, "a refused call must report that it searched nothing");

        std::string const summary = answer["summary"].get<std::string>();
        for (std::string_view const accepted : { std::string_view{ "session" }, std::string_view{ "subagents" },
                                                 std::string_view{ "lineage" }, std::string_view{ "directory" } })
        {
            Expect(summary.find(accepted) != std::string::npos, "an unknown scope must name every accepted scope in its error");
        }
    }

    std::error_code removeError;
    std::filesystem::remove_all(directory, removeError);

    return 0;
}
