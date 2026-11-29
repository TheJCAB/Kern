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
