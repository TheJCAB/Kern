#pragma once

#include "Endpoint.h"
#include "Conversation.h"
#include "ChatTransport.h"
#include "SessionRecorder.h"
#include "TokenUsage.h"
#include "ToolUtilities.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The window to assume only when the service declares none: the conversation size is reported against a window the
// harness otherwise cannot know, and a conservative window is better than none.
inline constexpr std::int64_t DefaultContextWindowTokens = 128 * 1024;

// Sends one request payload to the service and returns its normalised answer. The caller supplies it so that the
// session never names a transport: the harness passes the real one and a test passes a canned exchange.
using StreamedRequest = std::function<Exchange(Endpoint const&, nlohmann::json const&, LogFile&)>;

// Where the prose a turn shows its user goes: the terminal in the harness, a buffer in a test.
using OutputSink = std::function<void(std::string_view)>;

namespace SessionDetail
{
    // What one answer contributes to a turn after normalisation: the calls to dispatch, the reason to act on, the text to append.
    struct NormalisedResponse
    {
        std::vector<ToolCall> toolCalls;   // the calls the turn must dispatch
        ResponseFinishReason  reason = ResponseFinishReason::notFinished; // the reason the turn must act on
        std::string           assistantContent; // the assistant text this answer contributes, as the service sent it
        std::string           proseToolResult;  // non-empty when the model wrote one call and its result as prose
    };

    // The extracted normalisation/merge step: it builds no payload, writes no log and executes nothing.
    [[nodiscard]] NormalisedResponse NormaliseResponse(ModelResponse const& response,
                                                      ToolsRuntimeContext const& toolContext,
                                                      std::string_view sessionId,
                                                      std::span<ToolDefinition const> tools);
}

class Session
{
public:
    struct PromptResult
    {
        bool        ok = false;
        std::string errorCode;
        std::string content;
        unsigned    turnsUsed = 0;
        // True when the answer came from the extra report turn granted after the turn budget was spent,
        // i.e. the task was not finished.
        // The usage the service reported for the final turn of this prompt, and empty when it reported none.
        TokenUsage  usage{};
        // The size of the conversation as this prompt left it: the prompt tokens of the last request plus the answer
        // tokens that stayed in the history, so reasoning is already excluded. Empty when the service reported no usage.
        std::optional<std::int64_t> conversationTokens;
        // Everything this prompt spent, summed over all of its turns: the session's running total, so that a figure in
        // the same units is available for the whole session rather than only for its last turn. A turn that reported
        // nothing leaves the sums short, so the counts make it a lower bound.
        AccumulatedUsage accumulatedUsage{};
        // What this session's subagents spent, recursively: their own turns plus their own subagents'. Kept apart from
        // `accumulatedUsage` so that the two figures can be reported separately and never double-count.
        AccumulatedUsage descendantsUsage{};
        // The window `conversationTokens` is measured against, and 0 when no window is known.
        std::int64_t contextWindowTokens = 0;
        bool        stoppedAtTurnLimit = false;

        operator nlohmann::json() const;
    };
    struct Config
    {
        Endpoint                        endpointDescriptor;
        ToolsRuntimeContext             toolContext;
        std::string                     systemPrompt;
        std::string                     modelName;
        std::span<ToolDefinition const> tools;
        unsigned                        maxTokens = 0; // 0 = don't send a limit
        unsigned                        maxTurns = 0; // 0 = no limit
        std::int64_t                    contextWindowTokens = 0; // The window the conversation is measured against; 0 = unknown, so the size is reported without a capacity.
        // Which session this is: an empty `id` means "derive it from the log id", an empty `role`
        // means "main", and `tag` is a free-form label such as `tool-schema-v3`.
        SessionIdentity                 identity{};
        // Where the transcript manifest and turn file are written; empty means the `logs/`
        // directory beside the executable.
        std::filesystem::path sessionDirectory{};
        // Whether to write a session transcript for this session.
        bool record = true;
        // Messages to start the conversation with, after the system message and before any new prompt: the
        // history a resumed session was reconstructed from. Empty for a fresh session.
        std::vector<ConversationMessage> initialHistory{};
        // The id of the recorded session this one continues, or empty when it continues nothing. Recorded in the
        // manifest's provenance so that a resumed run is never mistaken for a fresh one.
        std::string                      resumedFrom{};
    };
    Session(Config);
    ~Session();

    Session(Session const&)            = delete;
    Session& operator=(Session const&) = delete;
    Session(Session&&);
    Session& operator=(Session&&);

    // `streamedRequest` performs the request and `output` receives the prose the turn shows its user.
    PromptResult Prompt(std::string_view prompt, std::span<PromptFile const> promptFiles, StreamedRequest const& streamedRequest, OutputSink const& output);

    // The id the session recorder assigned to this session: what a subagent is resumed and released by, and
    // what names its transcript manifest. The returned reference is owned by the session and dangles once the
    // session is destroyed, so a caller that outlives the session must copy it.
    [[nodiscard]] std::string const& Id() const;

    // Everything this session has spent so far, summed over every turn of every prompt: what the per-turn figure
    // cannot say, and a lower bound whenever a turn reported nothing.
    [[nodiscard]] AccumulatedUsage const& GetAccumulatedUsage() const noexcept;

    // Adds `extraTurns` on top of the configured turn budget, which is how a REPL user resumes a
    // session that ran out of turns. A session configured with no turn limit (maxTurns == 0) is
    // unaffected, and `extraTurns` of 0 does nothing.
    void GrantTurns(unsigned extraTurns);

private:
    struct Pimpl;
    std::unique_ptr<Pimpl> m_pimpl;
};
