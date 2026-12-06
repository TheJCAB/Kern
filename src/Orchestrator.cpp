#include "BuildCommand.h"
#include "ChatTransport.h"
#include "CommandLine.h"
#include "Credentials.h"
#include "FileUtilities.h"
#include "Logging.h"
#include "NetworkUtilities.h"
#include "PromptCommand.h"
#include "PromptFileStaging.h"
#include "RuntimePaths.h"
#include "Services.h"
#include "Session.h"
#include "SessionRecorder.h"
#include "SessionReplay.h"
#include "SleepInhibitor.h"
#include "StringUtilities.h"
#include "TokenUsage.h"
#include "ToolUtilities.h"
#include "TurnLimitRecovery.h"

#include "Tools/orchestrator.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{

// These defaults are intentional: Kern is meant to be used against a local server.
constexpr char DefaultServiceName[]  = "llama.cpp";
constexpr std::string_view WorkspaceInstructionFiles[] =
{
    "Kern.txt",
    "Kern.md",
};

// Everything a session needs that comes from the command line and the workspace,
// as opposed to the per-session system prompt and tool list.
struct SessionSettings
{
    Endpoint    endpoint;
    std::string model;
    // Name of the service `model` is served by; empty when the endpoint was given ad hoc.
    std::string serviceName;
    std::string commonSystemPrompt;
    std::string workspaceInstructions;
    unsigned    maxTokens = 0; // 0 = no limit
    unsigned    maxTurns = 0; // 0 = no limit
    // The context window every session of this process is measured against.
    std::int64_t contextWindowTokens = 0;
    // Whether each session writes a transcript; --record off disables it.
    bool record = true;
    // Where the session transcripts go; empty means GetDefaultSessionsDirectory(). The log directory, which holds the
    // raw request and response dumps, is not configurable and cannot be moved by this setting.
    std::filesystem::path sessionDirectory{};
    // Free-form label handed to every session identity.
    std::string sessionTag{};

    // Empty unless the owners of the workspace declared how to build it.
    std::optional<BuildCommands> buildCommands;
};

// The transport every session of this process streams through: the one place that names the real one, so that no
// session does and a test can supply a canned exchange instead.
Exchange SendStreamedRequest(Endpoint const& endpoint, json const& payload, LogFile& log)
{
    return SendStreamedChatRequest(endpoint, payload, log);
}

// Where the prose a session shows its user goes: the terminal the harness was started from.
void PrintSessionOutput(std::string_view text)
{
    std::print("{}", text);
}

// Owns the real session of one live subagent, so the registry can hold it and resume it without ever knowing
// what a Session is. The session stays inside this object for as long as the subagent is live, which is what
// keeps a stopped subagent's conversation, its record and its transcript available for the next call.
class SessionSubagent final : public LiveSubagentSession
{
public:
    explicit SessionSubagent(Session session) : m_session{ std::move(session) } {}

    [[nodiscard]] std::string const& Id() const override { return m_session.Id(); }

    SubagentTurnOutcome Run(std::string_view prompt) override
    {
        Session::PromptResult const result = m_session.Prompt(prompt, {}, SendStreamedRequest, PrintSessionOutput);
        // The child's own spend plus what its own subagents spent, so the figure travelling up is already transitive.
        AccumulatedUsage resultTotalUsage = result.accumulatedUsage;
        resultTotalUsage.Merge(result.descendantsUsage);
        return SubagentTurnOutcome{
            .ok                 = result.ok,
            .errorCode          = result.errorCode,
            .content            = result.content,
            .turnsUsed          = result.turnsUsed,
            .stoppedAtTurnLimit = result.stoppedAtTurnLimit,
            .conversationTokens = result.conversationTokens,
            .contextWindowTokens = result.contextWindowTokens,
            .accumulatedUsage   = resultTotalUsage,
        };
    }

    void GrantTurns(unsigned extraTurns) override { m_session.GrantTurns(extraTurns); }

private:
    Session m_session;
};

// Releases every live subagent session however the main session ends, because nothing else in the process owns
// them: each one holds a conversation that never shrinks until it is released.
class SubagentReleaser
{
public:
    explicit SubagentReleaser(std::function<ReleaseSubagentSessionsFunction> release) : m_release{ std::move(release) } {}

    SubagentReleaser(SubagentReleaser const&)            = delete;
    SubagentReleaser& operator=(SubagentReleaser const&) = delete;

    ~SubagentReleaser()
    {
        if (m_release)
        {
            // An empty id releases all of them.
            m_release(std::string_view{});
        }
    }

private:
    std::function<ReleaseSubagentSessionsFunction> m_release;
};

std::string LoadWorkspaceInstructions()
{
    std::string instructions;

    for (std::string_view const fileName : WorkspaceInstructionFiles)
    {
        std::error_code error;
        if (!std::filesystem::exists(fileName, error))
        {
            continue;
        }

        // These are appended to the system prompt, so a separator line is added unconditionally.
        instructions += '\n';
        instructions += RawReadTextFile(fileName);
    }

    return instructions;
}

SessionSettings ResolveSessionSettings(CommandLineOptions const& options)
{
    SessionSettings settings;

    if (!options.endpointUrl.empty())
    {
        // Ad-hoc endpoints have no API key, so there's nothing to protect.
        settings.endpoint = ParseEndpoint(options.endpointUrl);
    }
    else
    {
        std::vector<ServiceDefinition> const services = LoadServices();
        ServiceDefinition const& service = FindService(services, options.serviceName.empty() ? DefaultServiceName : options.serviceName);
        settings.endpoint = ResolveService(service, DefaultCredentialSources());
        settings.model    = service.model;
        settings.serviceName = service.name;
        settings.maxTokens = service.maxTokens;
    }

    if (options.model)
    {
        settings.model = *options.model;
    }
    if (options.port)
    {
        settings.endpoint.port = *options.port;
    }

    settings.record           = options.record;
    settings.sessionDirectory = options.sessionDirectory;
    settings.sessionTag       = options.sessionTag;
    settings.maxTurns         = options.maxTurns;

    settings.commonSystemPrompt = RawReadTextFile(GetRuntimeDataDirectory() / "CommonSystemPrompt.txt");
    settings.workspaceInstructions = LoadWorkspaceInstructions();

    // A workspace that declares no build simply has no build tool at all, while one that
    // declares an invalid build is fatal: it must never be silently ignored.
    settings.buildCommands = LoadBuildConfiguration(std::filesystem::current_path());

    return settings;
}

// Builds the context that tools use. The factory captures the settings by value, so no session ever refers
// back to this function's locals; the live subagent sessions live in a registry that the factory shares by
// value and that the main session releases when it ends.
ToolsRuntimeContext MakeToolsRuntimeContext(SessionSettings settings)
{
    // Read out before `settings` is moved into the factory lambda below.
    std::optional<BuildCommands> const buildCommands = settings.buildCommands;

    ValidatedFileSystem fs{ std::filesystem::current_path() };

    // Kern may read the build declaration but the tool list only reads it, and the guarded file
    // system must refuse any write to it: only the owners of the workspace may change it.
    fs.AddProtectedPath(std::filesystem::current_path() / BuildConfigurationFileName);

    // A file written into version control metadata is a command that runs the next time a human runs
    // git, so the guarded file system must refuse every write below it.
    fs.AddProtectedPath(std::filesystem::current_path() / VersionControlDirectoryName);
    // The build tooling the owners keep here is read-only: an agent may run it, never rewrite it.
    fs.AddProtectedPath(std::filesystem::current_path() / WorkspaceToolsDirectoryName);

    // The live subagent sessions of this main session. Both lambdas below share it through a std::shared_ptr, so
    // the factory stays a value capture and no session ever refers back to a local of this function.
    auto const subagents = std::make_shared<SubagentSessions>();

    return ToolsRuntimeContext{
        .createNewSession = [settings = std::move(settings), subagents](
            ToolsRuntimeContext const&      context,
            std::string_view                parentSessionId,
            std::string_view                role,
            std::string_view                systemPrompt,
            std::span<ToolDefinition const> tools,
            unsigned                        maxTurns,
            std::optional<std::string_view> resumeSessionId,
            std::string_view                prompt
        ) -> std::expected<SubagentRunResult, SubagentError>
        {
            // Only a call that starts a new subagent reaches this: a resume reuses the session the registry already
            // holds, so it keeps the very same history, turn counter and record instead of starting a new one.
            auto const makeSession = [&](unsigned const budget) -> std::unique_ptr<LiveSubagentSession>
            {
                return std::make_unique<SessionSubagent>(Session{Session::Config{
                    .endpointDescriptor = settings.endpoint,
                    .toolContext        = context,
                    .systemPrompt       = std::string(systemPrompt) + settings.commonSystemPrompt + BuildToolPromptFragments(tools)
                                          + settings.workspaceInstructions,
                    .modelName          = settings.model,
                    .tools              = tools,
                    .maxTokens          = settings.maxTokens,
                    .maxTurns           = budget,
                    .contextWindowTokens = settings.contextWindowTokens,
                    .identity           = SessionIdentity{ .parentId{ parentSessionId }, .role{ role }, .tag = settings.sessionTag },
                    .sessionDirectory   = settings.sessionDirectory,
                    .record             = settings.record,
                }});
            };

            return subagents->Run(makeSession, parentSessionId, maxTurns, resumeSessionId, prompt, context.turnEpoch);
        },
        .releaseSubagentSessions = [subagents](std::string_view sessionId) -> std::size_t
        {
            // A tool releases one session by id; an empty id releases all of them, which is what the end of the main
            // session asks for.
            if (sessionId.empty())
            {
                std::size_t const live = subagents->LiveCount();
                subagents->ReleaseAll();
                return live;
            }

            return subagents->Release(sessionId) ? 1u : 0u;
        },
        .liveSubagentSessionIds = [subagents](std::string_view parentSessionId) -> std::vector<std::string>
        {
            return subagents->LiveSessionIds(parentSessionId);
        },
        .fs            = std::move(fs),
        .buildCommands = buildCommands,
        // This list is navigation-only: it hides these directories from glob and grep results
        // because they are typically not relevant. It deliberately has no say in whether a write is
        // allowed: ".git" is protected by the guarded file system, and "build" is not protected at
        // all.
        .ignoredDirectories = { ".git", "build" },
        .turnEpoch          = 0,
        .sessionDirectory   = settings.sessionDirectory,
    };
}

// Describes what this binary is and what it is talking to, so the orchestrator can answer
// "which build/model/service am I?" from its own prompt instead of guessing. Only the root
// session gets this: subagents do one job and gain nothing from it. The API key is never included.
std::string DescribeRuntimeContext(SessionSettings const& settings)
{
    std::string const endpoint = std::format("{}://{}:{}{}", settings.endpoint.secure ? "https" : "http", settings.endpoint.host, settings.endpoint.port, settings.endpoint.path);
    std::string const model = settings.model.empty() ? "<unspecified>" : settings.model;

    return std::format("\n\nRuntime context: you are Kern (https://github.com/TheJCAB/Kern) agent harness build `{}`. Running model `{}` via `{}`.", KernBuildId, model, endpoint);
}

std::vector<std::string> DiscoverModels(Endpoint const& endpoint)
{
    std::string const modelsPath = GetModelsPath(endpoint.path);
    if (modelsPath.empty())
    {
        return {};
    }

    Endpoint modelsEndpoint = endpoint;
    modelsEndpoint.path = modelsPath;
    try
    {
        HttpResult const result = HttpGet(modelsEndpoint);
        if (!result.IsSuccess())
        {
            return {};
        }
        return ParseAvailableModels(result.body);
    }
    catch (std::exception const& e)
    {
        Log(LogLevel::debug, "models API unavailable: {}", e.what());
        return {};
    }
}

// Asks the models API how large a context window `modelName` declares, or 0 when the service says nothing.
// The window is optional metadata that OpenAI-compatible services mostly do not publish, so a missing
// answer is normal rather than an error.
std::int64_t DiscoverContextWindow(Endpoint const& endpoint, std::string const& modelName)
{
    std::string const modelsPath = GetModelsPath(endpoint.path);
    if (modelsPath.empty() || modelName.empty())
    {
        return 0;
    }

    Endpoint modelsEndpoint = endpoint;
    modelsEndpoint.path = modelsPath;
    try
    {
        HttpResult const result = HttpGet(modelsEndpoint);
        if (!result.IsSuccess())
        {
            return 0;
        }
        return ParseContextWindow(result.body, modelName);
    }
    catch (std::exception const& e)
    {
        Log(LogLevel::debug, "models API unavailable: {}", e.what());
        return 0;
    }
}

}

int RunOrchestrator(CommandLineOptions const& options)
{
    SessionSettings settings = ResolveSessionSettings(options);

    if (settings.model.empty())
    {
        std::vector<std::string> const models = DiscoverModels(settings.endpoint);
        if (models.size() == 1)
        {
            settings.model = models.front();
        }
        else if (models.size() > 1)
        {
            std::println("Multiple models available:");
            for (std::string const& model : models)
            {
                std::println("  {}", model);
            }
            return 0;
        }
    }

    if (!settings.model.empty())
    {
        std::println("Using model: {}", settings.model);
    }

    // Every session of this process reports its conversation size against this one window, resolved once so that the
    // figure means the same thing everywhere; an undeclared window falls back to a conservative default rather than
    // suppressing the figure, because an approximate size is more useful to the orchestrator than none at all.
    std::int64_t const declaredContextWindow = DiscoverContextWindow(settings.endpoint, settings.model);
    settings.contextWindowTokens = declaredContextWindow > 0 ? declaredContextWindow : DefaultContextWindowTokens;
    std::println("Context window: {} tokens{}", DescribeTokenCount(settings.contextWindowTokens), declaredContextWindow > 0 ? "" : " (assumed: the service declares none)");

    // The runtime context is appended last so it is the final thing the orchestrator reads.
    std::string const systemPrompt = RawReadTextFile(GetRuntimeDataDirectory() / "MainSystemPrompt.txt") + settings.commonSystemPrompt
                                     + BuildToolPromptFragments(Tools::orchestrator::RootTools) + settings.workspaceInstructions
                                     + DescribeRuntimeContext(settings);

    // A resumed session continues from the conversation its earlier run recorded. A damaged record is used to the
    // extent it can be read rather than refused: a session interrupted mid-write is exactly the one worth resuming.
    std::vector<ConversationMessage> initialHistory;
    std::string                      resumedFrom;
    if (options.resumeSessionId.has_value())
    {
        std::filesystem::path const directory = settings.sessionDirectory.empty() ? GetDefaultSessionsDirectory() : settings.sessionDirectory;

        ReplayedSession replayed = LoadRecordedSession(directory, *options.resumeSessionId);

        if (!replayed.manifestRead && !replayed.turnsFileRead)
        {
            // Nothing at all carries this id, so there is nothing to resume and saying so is better than starting
            // an empty session that looks like a resume.
            std::print(stderr, "No recorded session '{}' in {}\n", *options.resumeSessionId, directory.string());

            std::vector<std::string> const available = ListRecordedSessionIds(directory);
            if (available.empty())
            {
                std::print(stderr, "No sessions are recorded there; --show-sessions lists what is.\n");
            }
            else
            {
                std::string listed;
                for (std::string const& id : available)
                {
                    if (!listed.empty())
                    {
                        listed += ", ";
                    }
                    listed += id;
                }
                std::print(stderr, "Recorded sessions in {}: {}\n", directory.string(), listed);
            }
            return 1;
        }

        resumedFrom    = replayed.sessionId;
        initialHistory = std::move(replayed.history);

        std::println("Resuming session {}: {} turn(s) and {} user message(s) replayed", resumedFrom, replayed.turnsReplayed, replayed.userMessagesReplayed);
        if (replayed.sessionChain.size() > 1)
        {
            std::println("  assembled from {} recorded sessions, oldest first", replayed.sessionChain.size());
        }
        if (initialHistory.empty())
        {
            std::println("  the record holds no messages, so the session starts with an empty conversation");
        }
        for (std::string const& warning : replayed.warnings)
        {
            std::println("  note: {}", warning);
        }
    }

    // Built before the session so that this function keeps a handle on the subagent registry: the session takes its
    ToolsRuntimeContext toolContext = MakeToolsRuntimeContext(settings);

    SubagentReleaser const releaseSubagents{ toolContext.releaseSubagentSessions };

    Session session{Session::Config{
        .endpointDescriptor = settings.endpoint,
        .toolContext        = std::move(toolContext),
        .systemPrompt       = systemPrompt,
        .modelName          = settings.model,
        .tools              = Tools::orchestrator::RootTools,
        .maxTokens          = settings.maxTokens,
        .maxTurns           = settings.maxTurns,
        .contextWindowTokens = settings.contextWindowTokens,
        .identity           = SessionIdentity{ .role = "main", .tag = settings.sessionTag },
        .sessionDirectory   = settings.sessionDirectory,
        .record             = settings.record,
        .initialHistory     = std::move(initialHistory),
        .resumedFrom        = resumedFrom,
    }};

    std::string initialPrompt = options.prompt;
    std::span<std::filesystem::path const> promptFilePaths = options.promptFiles;
    if (initialPrompt.empty() && !promptFilePaths.empty())
    {
        initialPrompt = ReadPromptFile(promptFilePaths.front());
        promptFilePaths = promptFilePaths.subspan(1);
    }

    // The files the command line named are staged before the first prompt, with `force`, because an
    // explicit command line is never refused for exceeding the caps; an unreadable one still aborts
    // the run, as it always has.
    PromptFileStaging staging;
    if (!promptFilePaths.empty())
    {
        PromptFileAddResult const staged = staging.Add(promptFilePaths, /*force=*/true);
        if (!staged.ok)
        {
            throw std::runtime_error{staged.message};
        }
    }
    // The staging command line that was last refused for exceeding the caps, so that sending it
    // again adds the files anyway instead of refusing them twice.
    std::string lastRefusedStagingCommand;
    std::string prompt = initialPrompt;

    // A prompt given on the command line or in a prompt file is never a command, however it starts.
    PromptCommand command = ParsePromptCommand(initialPrompt, /*allowCommands=*/false);

    for (;;)
    {
        if (command.kind == PromptCommandKind::blank)
        {
            std::print("\n\nEnter prompt: ");
            if (!std::getline(std::cin, prompt))
            {
                break;
            }
            command = ParsePromptCommand(prompt);
        }

        // Commands are handled here, so that only real prompts reach the session.
        if (command.kind != PromptCommandKind::prompt)
        {
            // A staging request is retried by sending the very same command line again, so a refusal
            // records that line word for word and a success clears it.
            auto const commandLine = [](PromptCommand const& request)
            {
                return std::format("/{} {}", request.name, request.argument);
            };
            auto const recordStaging = [&lastRefusedStagingCommand](std::string const& line, PromptFileAddResult const& staged)
            {
                if (staged.refused)
                {
                    lastRefusedStagingCommand = line;
                }
                else if (staged.ok)
                {
                    lastRefusedStagingCommand.clear();
                }
            };

            switch (command.kind)
            {
                case PromptCommandKind::help:
                    PrintPromptCommands();
                    break;
                case PromptCommandKind::bye:
                    return 0;
                case PromptCommandKind::addTurns:
                {
                    // '/add-turns [N]' grants the session N more turns, defaulting to
                    // TurnLimitRecovery::DefaultGrantTurns, now that it has run out of them, and then
                    // returns to the prompt: the user types the prompt that resumes the work.
                    unsigned grantedTurns = TurnLimitRecovery::DefaultGrantTurns;
                    if (!command.argument.empty())
                    {
                        std::string_view const argument = command.argument;
                        unsigned parsedTurns = 0;
                        std::from_chars_result const parsed =
                            std::from_chars(argument.data(), argument.data() + argument.size(), parsedTurns);
                        if (parsed.ec != std::errc{} || parsed.ptr != argument.data() + argument.size() || parsedTurns == 0)
                        {
                            std::println("Invalid argument '{}': /add-turns takes a positive whole number of turns, or no argument at all.", argument);
                            break;
                        }
                        grantedTurns = parsedTurns;
                    }

                    session.GrantTurns(grantedTurns);
                    std::println("The session keeps its conversation; type the prompt that resumes the work.");
                    break;
                }
                case PromptCommandKind::promptFile:
                {
                    // '/prompt-file <PATH>' stages one file for the prompt that is sent next, then returns to the
                    // prompt so more files or the real prompt can follow. The staged list is moved out of when a
                    // prompt is sent, so this is a one-shot staging area rather than a persistent one.
                    if (command.argument.empty())
                    {
                        std::println("Usage: /prompt-file <path>. The file is attached to the next prompt only; repeat the command to attach more files.");
                        break;
                    }
                    std::string const line = commandLine(command);
                    std::filesystem::path const path{ command.argument };
                    PromptFileAddResult const staged = staging.Add({ &path, 1 }, line == lastRefusedStagingCommand);
                    std::println("{}", staged.message);
                    recordStaging(line, staged);
                    break;
                }
                case PromptCommandKind::promptFiles:
                {
                    // '/prompt-files <GLOB>' fills the same one-shot staging area as '/prompt-file', from every file
                    // the pattern matches, and returns to the prompt as well. This command is typed by the person at
                    // the prompt, so it searches with RawGlob: a tool's confinement guardrail must not decide what the
                    // person may point at, and a pattern with a drive or a leading '/' anchors itself.
                    if (command.argument.empty())
                    {
                        std::println("Usage: /prompt-files <glob>. Every file the pattern matches is attached to the next prompt only; a relative pattern is matched against the working directory, and on a path with a drive name such as X:\\TEMP\\*.md the pattern is searched from its own directory.");
                        break;
                    }
                    std::string const line = commandLine(command);
                    bool const force = line == lastRefusedStagingCommand;
                    std::filesystem::path const root = std::filesystem::current_path();

                    // The whole match set is kept even when it is oversized, because a refusal reports the aggregate
                    // size of the files it would have staged, and that needs every match.
                    GlobMatches matches;
                    try
                    {
                        matches = RawGlob(root, command.argument);
                    }
                    catch (GlobPatternError const& error)
                    {
                        std::println("{}", error.what());
                        break;
                    }
                    catch (std::exception const& error)
                    {
                        std::println("{}", error.what());
                        break;
                    }

                    if (!force && matches.totalMatches > PromptFileMaxFiles)
                    {
                        // The sizes come from the file system rather than from the contents, so an oversized set is
                        // measured without reading any of it.
                        auto addBytes = [&matches](std::size_t total, GlobResult const& match) -> std::size_t
                        {
                            if (match.type != std::filesystem::file_type::regular)
                            {
                                return total;
                            }

                            std::error_code error;
                            std::uintmax_t const size = std::filesystem::file_size(matches.rootDir / match.name, error);
                            if (error)
                            {
                                return total;
                            }

                            return total + static_cast<std::size_t>(size);
                        };
                        std::size_t const matchedBytes = std::ranges::fold_left(matches.matches, std::size_t{ 0 }, addBytes);

                        std::println("Refused: the pattern matches {} file(s) totalling {} bytes, over the limits of {} file(s) and {} bytes, so nothing was added. {}",
                            matches.totalMatches, matchedBytes, PromptFileMaxFiles, PromptFileMaxTotalBytes, PromptFileCapExplanation);
                        lastRefusedStagingCommand = line;
                        break;
                    }

                    std::vector<std::filesystem::path> paths;
                    paths.reserve(matches.matches.size());
                    for (GlobResult const& match : matches.matches)
                    {
                        // A directory or a special file has no prompt text to offer.
                        if (match.type != std::filesystem::file_type::regular)
                        {
                            continue;
                        }
                        paths.push_back(matches.rootDir / match.name);
                    }

                    PromptFileAddResult const staged = staging.Add(paths, force);
                    std::println("{}", staged.message);
                    recordStaging(line, staged);
                    break;
                }
                case PromptCommandKind::unknown:
                    std::println("Unknown command: /{}{}. Type /help for the list of commands.",
                        command.name, command.argument.empty() ? "" : " " + command.argument);
                    break;
                case PromptCommandKind::prompt:
                case PromptCommandKind::blank:
                    // Unreachable: prompt text goes to the session and blank lines ask for input first.
                    break;
            }
            command = PromptCommand{};
            continue;
        }

        // The response is streamed to the console by Session::Prompt, so there is nothing to return.
        // TODO: Make console output optional or configurable.
        Session::PromptResult result;
        try
        {
            // Hold the inhibitor only while this prompt is interacting with the model. It is deliberately
            // scoped to one Session::Prompt call: while the REPL is waiting for user input, `/help`, `/bye`,
            // or `/add-turns`, the process may let the operating system suspend normally.
            std::optional<SleepInhibitor> keepAwake;
            if (options.keepAwake)
            {
                keepAwake.emplace();
                Log(LogLevel::debug, "keep-awake: {}", keepAwake->IsActive() ? "engaged" : "unavailable");
            }
            result = session.Prompt(command.text, staging.Take(), SendStreamedRequest, PrintSessionOutput);
        }
        catch (std::exception const& error)
        {
            std::println("The session failed: {}", error.what());
            // A failure outside the agent loop must not end the session either: the user gets
            // another prompt and the conversation is kept.
            command = PromptCommand{};
            continue;
        }

        if (!result.ok)
        {
            std::fprintf(stderr, "error: %s (%s after %u turns)\n", result.content.c_str(), result.errorCode.c_str(), result.turnsUsed);
            // A spent turn budget is resumable with /add-turns, while any other failure is not.
            if (result.errorCode == std::string(TurnLimitErrorCode))
            {
                std::println("The session ran out of turns. Type /add-turns [N] to grant N more turns "
                             "(default {}) and then type the prompt that resumes the session.",
                    TurnLimitRecovery::DefaultGrantTurns);
                command = PromptCommand{};
                continue;
            }
            return 1;
        }

        // What the prompt cost, when the service reported it at all: one line, and nothing when it reported nothing.
        // The context figure is the conversation as this prompt left it, so it already includes the answer the
        // request produced; a service that reported no usage simply gets no figure.
        if (result.usage.HasAny())
        {
            std::string line = std::format("\n\n[usage] {}", result.usage.Describe());
            // `conversationTokens` is the conversation as this prompt left it, measured against the window this session
            // uses, and reasoning is already excluded from it because it never enters the conversation.
            if (result.conversationTokens.has_value())
            {
                line += std::format("; the next request starts at about {} plus whatever is added next",
                    DescribeContextSize(*result.conversationTokens, result.contextWindowTokens));
                if (declaredContextWindow <= 0)
                {
                    // The figure rests on the fallback window, so the line says so rather than letting the percentage look measured.
                    line += "; the window is assumed, because the service declares none";
                }
            }
            // The session's own running total, appended to the same line so that the two figures are read together: a
            // session figure with no per-turn figure beside it would be hard to trust.
            if (result.accumulatedUsage.HasAny())
            {
                line += std::format("; over this session: {}", result.accumulatedUsage.Describe());
            }
            // The whole tree's spend, kept apart from the session's own so the two can never be confused.
            if (result.descendantsUsage.HasAny())
            {
                line += std::format("; with its subagents: {}", result.descendantsUsage.Describe());
            }
            std::println("{}", line);
        }

        command = PromptCommand{};
    }

    // End of input: the session is over, which is not an error.
    std::println("\nNo more input.");
    return 0;
}
