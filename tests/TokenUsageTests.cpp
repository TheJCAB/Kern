#include "TokenUsage.h"

#include "TestUtilities.h"

#include <exception>
#include <print>
#include <string>

int main()
try
{
    std::println("Test the Runware usage object this report showed is parsed in full");
    {
        json const usage = json::parse(R"({
            "prompt_tokens": 111546,
            "completion_tokens": 1841,
            "total_tokens": 113387,
            "prompt_tokens_details": { "cached_tokens": 110592 }
        })");

        TokenUsage const parsed = ParseTokenUsage(usage);
        Expect(parsed.HasAny(), "the report's usage is not empty");
        ExpectEqual(parsed.promptTokens.value_or(-1), std::int64_t{ 111546 }, "the prompt tokens are read");
        ExpectEqual(parsed.completionTokens.value_or(-1), std::int64_t{ 1841 }, "the completion tokens are read");
        ExpectEqual(parsed.totalTokens.value_or(-1), std::int64_t{ 113387 }, "the total tokens are read");
        ExpectEqual(parsed.cachedTokens.value_or(-1), std::int64_t{ 110592 }, "the cached tokens are read");
        ExpectEqual(parsed.Describe(), std::string("prompt 111,546 (110,592 cached) + completion 1,841 = 113,387 total tokens"),
            "the summary reads as the report describes it");
        ExpectEqual(parsed.ToJson().size(), std::size_t{ 4 }, "every known figure is in the JSON");
        ExpectEqual(parsed.ToJson().value("totalTokens", -1), std::int64_t{ 113387 }, "the JSON keeps the service's names");
    }

    std::println("Test an empty usage is empty and describes nothing");
    {
        TokenUsage const parsed = ParseTokenUsage(json::object());
        Expect(!parsed.HasAny(), "an empty usage knows nothing");
        ExpectEqual(parsed.Describe(), std::string{}, "an empty usage describes nothing");
        ExpectEqual(parsed.ToJson(), json::object(), "an empty usage serialises as an empty object");
    }

    std::println("Test a missing and a null usage are empty");
    {
        json const response = json::parse(R"({ "model": "x", "choices": [] })");
        Expect(!ParseTokenUsage(response.contains("usage") ? response["usage"] : json::object()).HasAny(),
            "a response without a usage key knows nothing");
        Expect(!ParseTokenUsage(json{ nullptr }).HasAny(), "a null usage knows nothing");
        Expect(!ParseTokenUsage(json::array()).HasAny(), "a usage that is not an object knows nothing");
    }

    std::println("Test a string where a number is expected is omitted");
    {
        TokenUsage const parsed = ParseTokenUsage(json{ { "prompt_tokens", "113387" }, { "completion_tokens", true } });
        Expect(!parsed.HasAny(), "neither a string nor a boolean is a token count");
        ExpectEqual(parsed.Describe(), std::string{}, "an omitted figure describes nothing");
    }

    std::println("Test a negative number is omitted, and so is its derived total");
    {
        TokenUsage const parsed = ParseTokenUsage(json{ { "prompt_tokens", -5 }, { "completion_tokens", 10 } });
        Expect(!parsed.promptTokens.has_value(), "a negative prompt count is omitted");
        ExpectEqual(parsed.completionTokens.value_or(-1), std::int64_t{ 10 }, "the completion count is still read");
        Expect(!parsed.totalTokens.has_value(), "a total is not derived from one figure alone");
    }

    std::println("Test cached tokens come from the nested details object");
    {
        TokenUsage const parsed = ParseTokenUsage(json{ { "prompt_tokens", 100 },
            { "prompt_tokens_details", { { "cached_tokens", 0 } } } });
        ExpectEqual(parsed.promptTokens.value_or(-1), std::int64_t{ 100 }, "the prompt tokens are read");
        Expect(parsed.cachedTokens.has_value(), "zero cached tokens is a known value of zero, not an absent one");
        ExpectEqual(parsed.cachedTokens.value_or(-1), std::int64_t{ 0 }, "the cached count is zero");
        ExpectEqual(parsed.Describe(), std::string("prompt 100 (0 cached)"), "a known zero is reported");
    }

    std::println("Test cached tokens come from cache_read_input_tokens when the details object is absent");
    {
        TokenUsage const parsed = ParseTokenUsage(json{ { "prompt_tokens", 2048 }, { "cache_read_input_tokens", 1024 } });
        ExpectEqual(parsed.cachedTokens.value_or(-1), std::int64_t{ 1024 }, "the cached count comes from the flat key");
        ExpectEqual(parsed.Describe(), std::string("prompt 2,048 (1,024 cached)"), "the flat key is described too");
    }

    std::println("Test cached tokens come from the nested cache_read object");
    {
        TokenUsage const parsed = ParseTokenUsage(json{ { "prompt_tokens", 300 },
            { "prompt_tokens_details", { { "cache_read", 120 } } } });
        ExpectEqual(parsed.cachedTokens.value_or(-1), std::int64_t{ 120 }, "the cached count comes from the nested key");
    }

    std::println("Test the ollama-style keys are read and the total is derived");
    {
        TokenUsage const parsed = ParseTokenUsage(json{ { "prompt_eval_count", 26 }, { "eval_count", 298 } });
        ExpectEqual(parsed.promptTokens.value_or(-1), std::int64_t{ 26 }, "the prompt eval count is the prompt tokens");
        ExpectEqual(parsed.completionTokens.value_or(-1), std::int64_t{ 298 }, "the eval count is the completion tokens");
        ExpectEqual(parsed.totalTokens.value_or(-1), std::int64_t{ 324 }, "the total is the sum of the two known figures");
        ExpectEqual(parsed.Describe(), std::string("prompt 26 + completion 298 = 324 total tokens"),
            "the derived total is described");
    }

    std::println("Test the input/output aliases are read");
    {
        TokenUsage const parsed = ParseTokenUsage(json{ { "input_tokens", 7 }, { "output_tokens", 3 } });
        ExpectEqual(parsed.promptTokens.value_or(-1), std::int64_t{ 7 }, "the input tokens are the prompt tokens");
        ExpectEqual(parsed.completionTokens.value_or(-1), std::int64_t{ 3 }, "the output tokens are the completion tokens");
    }

    std::println("Test an explicit total is used as reported and never recomputed");
    {
        TokenUsage const parsed = ParseTokenUsage(json{ { "prompt_tokens", 10 }, { "completion_tokens", 20 }, { "total_tokens", 99 } });
        ExpectEqual(parsed.totalTokens.value_or(-1), std::int64_t{ 99 }, "the service's own total wins over the sum");
    }

    std::println("Test a total is not derived without both halves");
    {
        Expect(!ParseTokenUsage(json{ { "prompt_tokens", 10 } }).totalTokens.has_value(),
            "a total is not derived from the prompt tokens alone");
        Expect(!ParseTokenUsage(json{ { "completion_tokens", 10 } }).totalTokens.has_value(),
            "a total is not derived from the completion tokens alone");
    }

    std::println("Test the description has no dangling separators for partial usage");
    {
        ExpectEqual(ParseTokenUsage(json{ { "prompt_tokens", 1000 } }).Describe(), std::string("prompt 1,000"),
            "a lone prompt figure is described without a separator");
        ExpectEqual(ParseTokenUsage(json{ { "completion_tokens", 1000 } }).Describe(), std::string("completion 1,000"),
            "a lone completion figure is described without a separator");
        ExpectEqual(ParseTokenUsage(json{ { "total_tokens", 1000 } }).Describe(), std::string("1,000 total tokens"),
            "a lone total is described without a separator");
    }

    std::println("Test reasoning tokens are read, reported and subtracted from the conversation size");
    {
        json const usage = json::parse(R"({
            "prompt_tokens": 200000,
            "completion_tokens": 5000,
            "total_tokens": 205000,
            "completion_tokens_details": { "reasoning_tokens": 4200 }
        })");

        TokenUsage const parsed = ParseTokenUsage(usage);
        ExpectEqual(parsed.reasoningTokens.value_or(-1), std::int64_t{ 4200 }, "the reasoning tokens are read");
        ExpectEqual(parsed.ToJson().size(), std::size_t{ 4 }, "the reasoning figure is in the JSON too");
        ExpectEqual(parsed.ToJson().value("reasoningTokens", -1), std::int64_t{ 4200 }, "the JSON keeps the service's names");
        ExpectEqual(parsed.Describe(), std::string("prompt 200,000 + completion 5,000 (4,200 reasoning) = 205,000 total tokens"),
            "the reasoning is reported as part of the completion");
        ExpectEqual(EstimateConversationTokens(parsed).value_or(-1), std::int64_t{ 200800 },
            "the conversation is the prompt plus the answer without the reasoning");
        ExpectEqual(DescribeContextSize(200800, 131072), std::string("200,800 of 131,072 tokens (100%)"),
            "a conversation beyond its window is a full 100%");
        ExpectEqual(DescribeContextSize(1000, 0), std::string("1,000 tokens"), "no window is described as a bare count");
    }

    std::println("Test the conversation size needs a prompt figure and counts a whole completion with no breakdown");
    {
        Expect(!EstimateConversationTokens(ParseTokenUsage(json{ { "completion_tokens", 20 } })).has_value(),
            "a usage without a prompt figure cannot size the conversation");
        ExpectEqual(EstimateConversationTokens(ParseTokenUsage(json{ { "prompt_tokens", 100 }, { "completion_tokens", 20 } })).value_or(-1),
            std::int64_t{ 120 }, "a service reporting no breakdown counts the whole completion");
    }
}
catch (std::exception const& error)
{
    std::println("Test failed with an exception: {}", error.what());
    return 1;
}
