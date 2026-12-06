#pragma once

#include "JsonUtilities.h"

#include <cstdint>
#include <optional>
#include <string>

// What one prompt cost, as far as the chat service made it known. Every figure is optional because services disagree
// about which of them they report, and an empty struct means that nothing at all is known.
struct TokenUsage
{
    std::optional<std::int64_t> promptTokens;     // The tokens the request carried, i.e. the size of the conversation.
    std::optional<std::int64_t> completionTokens; // The tokens the model generated for the answer.
    std::optional<std::int64_t> reasoningTokens;  // The part of the completion the model spent on reasoning, which never enters the conversation.
    std::optional<std::int64_t> totalTokens;      // Both of the above together, as the service counted them.
    std::optional<std::int64_t> cachedTokens;     // The prompt tokens the service answered from its own cache.

    // True when at least one figure is known, which is what decides whether there is anything to report.
    bool HasAny() const;

    // The known figures only, under the names the chat services use. Empty when nothing is known, so the result is
    // always an object.
    json ToJson() const;

    // One line such as `prompt 111,546 (110,592 cached) + completion 1,841 (1,200 reasoning) = 113,387 total tokens`,
    // dropping every figure that is unknown without leaving a dangling separator, or an empty string when nothing is
    // known. The reasoning figure is reported only to explain the completion, since it is still part of what the model
    // spent.
    std::string Describe() const;
};

// What a whole session cost: every turn's usage summed, because one turn's figure says nothing about the session it
// belongs to. A sum over a session that left turns unreported is a lower bound, which is what the two counters are for.
// `reasoningTokens` is a subset of `completionTokens`, so it is summed only to explain the completion and must never be
// added to it.
struct AccumulatedUsage
{
    std::optional<std::int64_t> promptTokens;     // Every request's prompt tokens together.
    std::optional<std::int64_t> completionTokens; // Every request's generated tokens together.
    std::optional<std::int64_t> reasoningTokens;  // The reasoning inside `completionTokens`, never added to it.
    std::optional<std::int64_t> totalTokens;      // Every request's own total together, never recomputed from the sums above.
    std::optional<std::int64_t> cachedTokens;     // Every request's cached prompt tokens together.
    std::uint64_t requestsWithUsage = 0;          // How many turns actually reported any figure.
    std::uint64_t requestsMissingUsage = 0;       // How many turns reported nothing, so the sums under-count.

    // Sums the figures of one more turn: a figure it did not report adds nothing, so a sum stays unknown exactly when
    // no turn ever reported it.
    void Add(TokenUsage const& usage);

    // Folds another accumulator into this one, which is how a session adds what its subagents spent to what it spent
    // itself. The counters add too, so the count keeps describing every request the sums rest on.
    void Merge(AccumulatedUsage const& other);

    // The known sums only, under the same names TokenUsage::ToJson uses, plus the two counters that say how many
    // requests the sums actually rest on. Always an object, and an empty one only when nothing is known.
    json ToJson() const;

    // True when at least one turn reported at least one figure, which is what decides whether there is anything to say.
    bool HasAny() const;

    // One line such as `prompt 111,546 (110,592 cached) + completion 1,841 (1,200 reasoning) = 113,387 total over 2 of
    // 3 requests`, dropping every figure that is unknown without leaving a dangling separator, or an empty string when
    // nothing is known. The total is the two sums added because reasoning is already inside the completion, and the
    // trailing count says how many turns the sums come from, so that a lower bound reads as one.
    std::string Describe() const;
};
// Characters and tokens are different things, so a token figure derived from a character count is only ever an
// estimate. This is the documented fallback ratio used when no measurement is available.
inline constexpr double DefaultCharsPerToken = 4.0;

// The ratio a session has actually observed, as characters per token, or nothing when neither figure is known or the
// characters are zero. Pass the result to EstimateTokensFromChars so that an estimate rests on measurement where one
// exists instead of on the fallback.
std::optional<double> CharsPerToken(std::optional<std::int64_t> tokens, std::size_t chars);

// A character count turned into an estimated token count. Rounds to nearest, never negative. The ratio is clamped to a
// sane floor so that a nonsense measurement cannot divide the estimate into absurdity.
std::int64_t EstimateTokensFromChars(std::size_t chars, std::optional<double> charsPerToken);


// The size of the conversation after the request this usage describes: the prompt tokens plus the answer tokens, which
// is the completion with its reasoning subtracted, because the reasoning never enters the conversation and counting it
// would inflate the estimate. A service that reports no reasoning breakdown can only over-estimate, which is the safe
// direction for a capacity figure. Unknown when the prompt figure is unknown.
std::optional<std::int64_t> EstimateConversationTokens(TokenUsage const& usage);

// One phrase such as `113,387 of 131,072 tokens (86%)`, or just `113,387 tokens` when no window is known. The
// percentage is whole and never exceeds 100, because a conversation that overflows its window is still 100% full.
std::string DescribeContextSize(std::int64_t tokens, std::int64_t windowTokens);

// Reads the `usage` object of a chat response. Parsing is total: every absent, null, non-numeric, negative or
// otherwise unexpected field is simply omitted, and a `usage` that is not an object yields an empty TokenUsage.
// Never throws and never logs.
TokenUsage ParseTokenUsage(json const& usage);

// Formats a count with thousands separators, so that 113387 reads as 113,387.
std::string DescribeTokenCount(std::int64_t count);
