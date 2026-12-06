#include "ToolUtilities.h"

#include "TestUtilities.h"

#include "Tools/delete_file.h"
#include "Tools/historian.h"
#include "Tools/implement.h"
#include "Tools/note.h"
#include "Tools/orchestrator.h"
#include "Tools/read_file_chunk.h"
#include "Tools/research.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>

namespace
{

// The root session's tool list lives in src/Tools/orchestrator.h, so this walks the real array instead of naming its
// members: a tool added to or removed from the root session changes the count here instead of quietly escaping the test.
consteval auto MainToolNames() -> std::array<std::string_view, std::size(Tools::orchestrator::RootTools)>
{
    constexpr std::size_t Count = std::size(Tools::orchestrator::RootTools);

    std::array<std::string_view, Count> names{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        names[index] = Tools::orchestrator::RootTools[index].name;
    }

    return names;
}

consteval auto MainToolDescriptions() -> std::array<std::string_view, std::size(Tools::orchestrator::RootTools)>
{
    constexpr std::size_t Count = std::size(Tools::orchestrator::RootTools);

    std::array<std::string_view, Count> descriptions{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        descriptions[index] = Tools::orchestrator::RootTools[index].description;
    }

    return descriptions;
}

// Every inspection below happens during constant evaluation (`consteval`), and each one names the real tool lists
// directly inside its own body: no array is passed in and no mirror array exists at namespace scope. odr-using a
// tool object at runtime would take the address of its callTool and drag Glob, ValidatedFileSystem, RunProcess and
// the line helpers into the link. What escapes constant evaluation is only string_views pointing at literals and bools.
consteval auto ResearchToolNames() -> std::array<std::string_view, std::size(Tools::research::Tools)>
{
    constexpr std::size_t Count = std::size(Tools::research::Tools);

    std::array<std::string_view, Count> names{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        names[index] = Tools::research::Tools[index].name;
    }

    return names;
}

consteval auto ResearchToolDescriptions() -> std::array<std::string_view, std::size(Tools::research::Tools)>
{
    constexpr std::size_t Count = std::size(Tools::research::Tools);

    std::array<std::string_view, Count> descriptions{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        descriptions[index] = Tools::research::Tools[index].description;
    }

    return descriptions;
}

consteval auto ImplementToolNames() -> std::array<std::string_view, std::size(Tools::implement::Tools)>
{
    constexpr std::size_t Count = std::size(Tools::implement::Tools);

    std::array<std::string_view, Count> names{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        names[index] = Tools::implement::Tools[index].name;
    }

    return names;
}

consteval auto ImplementToolDescriptions() -> std::array<std::string_view, std::size(Tools::implement::Tools)>
{
    constexpr std::size_t Count = std::size(Tools::implement::Tools);

    std::array<std::string_view, Count> descriptions{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        descriptions[index] = Tools::implement::Tools[index].description;
    }

    return descriptions;
}

// A tool with an empty prompt fragment is fine, because an empty string is a substring of everything.
// A non-empty fragment is a violation when it and the tool's own description contain each other verbatim.
constexpr bool RepeatsDescription(std::string_view const fragment, std::string_view const description)
{
    return !fragment.empty() &&
           (description.find(fragment) != std::string_view::npos || fragment.find(description) != std::string_view::npos);
}

consteval auto MainToolFragmentDuplication() -> std::array<bool, std::size(Tools::orchestrator::RootTools)>
{
    constexpr std::size_t Count = std::size(Tools::orchestrator::RootTools);

    std::array<bool, Count> repeats{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        repeats[index] = RepeatsDescription(Tools::orchestrator::RootTools[index].promptFragment, Tools::orchestrator::RootTools[index].description);
    }

    return repeats;
}

consteval auto ResearchToolFragmentDuplication() -> std::array<bool, std::size(Tools::research::Tools)>
{
    constexpr std::size_t Count = std::size(Tools::research::Tools);

    std::array<bool, Count> repeats{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        repeats[index] = RepeatsDescription(Tools::research::Tools[index].promptFragment, Tools::research::Tools[index].description);
    }

    return repeats;
}

consteval auto ImplementToolFragmentDuplication() -> std::array<bool, std::size(Tools::implement::Tools)>
{
    constexpr std::size_t Count = std::size(Tools::implement::Tools);

    std::array<bool, Count> repeats{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        repeats[index] = RepeatsDescription(Tools::implement::Tools[index].promptFragment, Tools::implement::Tools[index].description);
    }

    return repeats;
}

consteval auto HistorianToolNames() -> std::array<std::string_view, std::size(Tools::historian::Tools)>
{
    constexpr std::size_t Count = std::size(Tools::historian::Tools);

    std::array<std::string_view, Count> names{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        names[index] = Tools::historian::Tools[index].name;
    }

    return names;
}

consteval auto HistorianToolDescriptions() -> std::array<std::string_view, std::size(Tools::historian::Tools)>
{
    constexpr std::size_t Count = std::size(Tools::historian::Tools);

    std::array<std::string_view, Count> descriptions{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        descriptions[index] = Tools::historian::Tools[index].description;
    }

    return descriptions;
}

consteval auto HistorianToolFragmentDuplication() -> std::array<bool, std::size(Tools::historian::Tools)>
{
    constexpr std::size_t Count = std::size(Tools::historian::Tools);

    std::array<bool, Count> repeats{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        repeats[index] = RepeatsDescription(Tools::historian::Tools[index].promptFragment, Tools::historian::Tools[index].description);
    }

    return repeats;
}

// The `build` entry of a role's tool list must carry the check that hides it where no build is declared.
consteval auto OffersCheckedBuildTool(std::span<ToolDefinition const> const tools) -> bool
{
    for (ToolDefinition const& tool : tools)
    {
        if (tool.name == "build")
        {
            return tool.isAvailable != nullptr;
        }
    }

    return false;
}

consteval auto OffersLuaTool(std::span<ToolDefinition const> const tools) -> bool
{
    for (ToolDefinition const& tool : tools)
    {
        if (tool.name == "lua")
        {
            return true;
        }
    }

    return false;
}

consteval auto OffersOrchestratorTool(std::span<ToolDefinition const> const tools) -> bool
{
    for (ToolDefinition const& tool : tools)
    {
        if (tool.name == "orchestrator")
        {
            return true;
        }
    }

    return false;
}

// The turn budget a subagent tool documents in its `turns` description ("Defaults to N") must be the budget the
// runtime actually grants when a call names none, so the number is read out of the prose and compared with it.
constexpr auto DocumentedDefaultTurnBudget(std::string_view const description) -> std::int64_t
{
    constexpr std::string_view Marker = "Defaults to ";

    std::size_t const marker = description.find(Marker);
    if (marker == std::string_view::npos)
    {
        return -1;
    }

    std::int64_t budget = 0;
    std::size_t  digits = 0;

    for (std::size_t index = marker + Marker.size(); index < description.size(); ++index)
    {
        char const digit = description[index];
        if (digit < '0' || digit > '9')
        {
            break;
        }

        budget = budget * 10 + (digit - '0');
        ++digits;
    }

    return digits == 0 ? -1 : budget;
}

// The parameter surface of the two subagent tools. `research` and `historian` declare the same optional parameters,
// so the index each name is read at is written out instead of looped over: the std::get type at that index pins the
// declared type as well, and a parameter inserted, removed or retyped anywhere fails to compile instead of silently
// changing what the model is told these tools take.
consteval auto ResearchToolName() -> std::string_view
{
    return Tools::research::Definition.name;
}

consteval auto ResearchPromptFragment() -> std::string_view
{
    return Tools::research::Definition.promptFragment;
}

consteval auto ResearchRequiredParameterNames() -> std::array<std::string_view, std::size(Tools::research::RequiredParameters)>
{
    constexpr std::size_t Count = std::size(Tools::research::RequiredParameters);

    std::array<std::string_view, Count> names{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        names[index] = std::get<StringToolParameter>(Tools::research::RequiredParameters[index]).name;
    }

    return names;
}

consteval auto ResearchOptionalParameterNames() -> std::array<std::string_view, std::size(Tools::research::OptionalParameters)>
{
    return { std::get<StringToolParameter>(Tools::research::OptionalParameters[0]).name,
             std::get<IntegerToolParameter>(Tools::research::OptionalParameters[1]).name,
             std::get<BoolToolParameter>(Tools::research::OptionalParameters[2]).name };
}

consteval auto ResearchTurnsBounds() -> std::array<std::int64_t, 2>
{
    IntegerToolParameter const& turns = std::get<IntegerToolParameter>(Tools::research::OptionalParameters[1]);

    return { turns.minimum.value_or(0), turns.maximum.value_or(0) };
}

consteval auto ResearchTurnsDocumentedDefault() -> std::int64_t
{
    return DocumentedDefaultTurnBudget(std::get<IntegerToolParameter>(Tools::research::OptionalParameters[1]).description);
}

consteval auto HistorianToolName() -> std::string_view
{
    return Tools::historian::Definition.name;
}

consteval auto HistorianPromptFragment() -> std::string_view
{
    return Tools::historian::Definition.promptFragment;
}

consteval auto HistorianRequiredParameterNames() -> std::array<std::string_view, std::size(Tools::historian::RequiredParameters)>
{
    constexpr std::size_t Count = std::size(Tools::historian::RequiredParameters);

    std::array<std::string_view, Count> names{};

    for (std::size_t index = 0; index < Count; ++index)
    {
        names[index] = std::get<StringToolParameter>(Tools::historian::RequiredParameters[index]).name;
    }

    return names;
}

consteval auto HistorianOptionalParameterNames() -> std::array<std::string_view, std::size(Tools::historian::OptionalParameters)>
{
    return { std::get<StringToolParameter>(Tools::historian::OptionalParameters[0]).name,
             std::get<IntegerToolParameter>(Tools::historian::OptionalParameters[1]).name,
             std::get<BoolToolParameter>(Tools::historian::OptionalParameters[2]).name };
}

consteval auto HistorianTurnsBounds() -> std::array<std::int64_t, 2>
{
    IntegerToolParameter const& turns = std::get<IntegerToolParameter>(Tools::historian::OptionalParameters[1]);

    return { turns.minimum.value_or(0), turns.maximum.value_or(0) };
}

consteval auto HistorianTurnsDocumentedDefault() -> std::int64_t
{
    return DocumentedDefaultTurnBudget(std::get<IntegerToolParameter>(Tools::historian::OptionalParameters[1]).description);
}

constexpr auto researchToolName = ResearchToolName();
constexpr auto researchPromptFragment = ResearchPromptFragment();
constexpr auto researchRequiredParameterNames = ResearchRequiredParameterNames();
constexpr auto researchOptionalParameterNames = ResearchOptionalParameterNames();
constexpr auto researchTurnsBounds = ResearchTurnsBounds();
constexpr auto researchTurnsDocumentedDefault = ResearchTurnsDocumentedDefault();
constexpr auto historianToolName = HistorianToolName();
constexpr auto historianPromptFragment = HistorianPromptFragment();
constexpr auto historianRequiredParameterNames = HistorianRequiredParameterNames();
constexpr auto historianOptionalParameterNames = HistorianOptionalParameterNames();
constexpr auto historianTurnsBounds = HistorianTurnsBounds();
constexpr auto historianTurnsDocumentedDefault = HistorianTurnsDocumentedDefault();

constexpr auto mainToolNames = MainToolNames();
constexpr auto mainToolDescriptions = MainToolDescriptions();
constexpr auto researchToolNames = ResearchToolNames();
constexpr auto researchToolDescriptions = ResearchToolDescriptions();
constexpr auto implementToolNames = ImplementToolNames();
constexpr auto implementToolDescriptions = ImplementToolDescriptions();
constexpr auto mainToolFragmentDuplication = MainToolFragmentDuplication();
constexpr auto researchToolFragmentDuplication = ResearchToolFragmentDuplication();
constexpr auto implementToolFragmentDuplication = ImplementToolFragmentDuplication();
constexpr auto historianToolNames = HistorianToolNames();
constexpr auto historianToolDescriptions = HistorianToolDescriptions();
constexpr auto historianToolFragmentDuplication = HistorianToolFragmentDuplication();

consteval auto AllNonEmpty(std::ranges::range auto const& values) -> bool
{
    return std::ranges::all_of(values, [](std::string_view const value) { return !value.empty(); });
}

consteval auto NoneTrue(std::ranges::range auto const& values) -> bool
{
    return std::ranges::all_of(values, [](bool const value) { return !value; });
}

// Whether a mirror names exactly the expected values, in the same order and with the same count, so a parameter
// that is added, removed, renamed or reordered anywhere fails instead of quietly widening what the test accepts.
consteval auto MatchesExactly(std::ranges::range auto const& values, std::ranges::range auto const& expected) -> bool
{
    return std::ranges::equal(values, expected);
}

json NoOpArguments(json const&, ToolsRuntimeContext const&, std::string_view const)
{
    return json::object();
}

constexpr ToolDefinition FragmentATool
{
    .name           = "fragment_a",
    .description    = "The first of two tools used to pin the paragraph layout of prompt fragments.",
    .callTool       = NoOpArguments,
    .promptFragment = "A",
};

constexpr ToolDefinition FragmentBTool
{
    .name           = "fragment_b",
    .description    = "The second of two tools used to pin the paragraph layout of prompt fragments.",
    .callTool       = NoOpArguments,
    .promptFragment = "B",
};

constexpr ToolDefinition NoFragmentFirstTool
{
    .name        = "no_fragment_first",
    .description = "A tool without standing policy of its own.",
    .callTool    = NoOpArguments,
};

constexpr ToolDefinition NoFragmentSecondTool
{
    .name        = "no_fragment_second",
    .description = "Another tool without standing policy of its own.",
    .callTool    = NoOpArguments,
};

constexpr ToolDefinition NoFragmentTools[]{ NoFragmentFirstTool, NoFragmentSecondTool };

constexpr std::array<ToolDefinition, 0> NoTools{};

constexpr ToolDefinition TwoFragmentTools[]{ FragmentATool, FragmentBTool };

constexpr ToolDefinition OneFragmentTool[]{ FragmentATool };

} // namespace

int main()
{
    // The checks below run during constant evaluation and keep their section markers as printed progress notes. Reading
    // a real tool object at runtime would odr-use it and pull Glob, ValidatedFileSystem, RunProcess and the line helpers
    // into the link, so the same rules are asserted on the `consteval` mirror predicates instead.
    std::println("every main tool has a name and a description");
    {
        static_assert(AllNonEmpty(mainToolNames), "every main tool must have a name");
        static_assert(AllNonEmpty(mainToolDescriptions), "every main tool must have a description");
    }

    std::println("every subagent tool has a name and a description");
    {
        static_assert(AllNonEmpty(researchToolNames), "every research tool must have a name");
        static_assert(AllNonEmpty(researchToolDescriptions), "every research tool must have a description");
        static_assert(AllNonEmpty(implementToolNames), "every implement tool must have a name");
        static_assert(AllNonEmpty(implementToolDescriptions), "every implement tool must have a description");
        static_assert(AllNonEmpty(historianToolNames), "every historian tool must have a name");
        static_assert(AllNonEmpty(historianToolDescriptions), "every historian tool must have a description");
    }

    std::println("the build tool a role offers is hidden where the workspace declares no build");
    {
        static_assert(OffersCheckedBuildTool(std::span<ToolDefinition const>{ Tools::implement::Tools }),
                      "implement must offer build only where the workspace declares one");
        static_assert(OffersCheckedBuildTool(std::span<ToolDefinition const>{ Tools::research::Tools }),
                      "research must offer build only where the workspace declares one");
        static_assert(!OffersCheckedBuildTool(std::span<ToolDefinition const>{ Tools::historian::Tools }),
                      "historian must never be offered a build tool");
    }
    std::println("the lua tool belongs to the research and implement roles only");
    {
        static_assert(OffersLuaTool(std::span<ToolDefinition const>{ Tools::research::Tools }),
                      "the research role must offer the lua tool");
        static_assert(OffersLuaTool(std::span<ToolDefinition const>{ Tools::implement::Tools }),
                      "the implement role must offer the lua tool");
        static_assert(!OffersLuaTool(std::span<ToolDefinition const>{ Tools::historian::Tools }),
                      "the historian role must not be offered the lua tool");
    }

    std::println("the orchestrator tool is the root session's own and no sub-orchestrator can divide again");
    {
        static_assert(OffersOrchestratorTool(std::span<ToolDefinition const>{ Tools::orchestrator::RootTools }),
                      "the root session must offer the orchestrator tool");
        static_assert(OffersOrchestratorTool(std::span<ToolDefinition const>{ Tools::orchestrator::Tools }) == false,
                      "a sub-orchestrator must never be offered the orchestrator tool, or the division of a task has no bound");
    }

    std::println("no tool repeats its prompt fragment in its own description");
    {
        static_assert(NoneTrue(mainToolFragmentDuplication), "a tool's prompt fragment must not repeat text from its own description");
        static_assert(NoneTrue(researchToolFragmentDuplication), "a tool's prompt fragment must not repeat text from its own description");
        static_assert(NoneTrue(historianToolFragmentDuplication), "a tool's prompt fragment must not repeat text from its own description");
        static_assert(NoneTrue(implementToolFragmentDuplication), "a tool's prompt fragment must not repeat text from its own description");
    }

    std::println("fragments of tools without one are not emitted");
    {
        std::string const fromToolsWithoutFragment = BuildToolPromptFragments(NoFragmentTools);
        std::string const fromEmptySpan            = BuildToolPromptFragments(std::span<ToolDefinition const>{});
        std::string const fromEmptyArray           = BuildToolPromptFragments(std::span<ToolDefinition const>{ NoTools });

        ExpectEqual(fromToolsWithoutFragment, std::string{}, "a list whose tools have no fragment must contribute no text");
        ExpectEqual(fromEmptySpan, std::string{}, "an empty span of tools must contribute no text");
        ExpectEqual(fromEmptyArray, std::string{}, "an empty array of tools must contribute no text");
    }

    std::println("each prompt fragment is emitted as its own paragraph");
    {
        std::string const twoFragments = BuildToolPromptFragments(TwoFragmentTools);
        std::string const oneFragment  = BuildToolPromptFragments(OneFragmentTool);

        ExpectEqual(twoFragments, std::string{ "\nA\n\nB\n" }, "two prompt fragments must be emitted as two paragraphs");
        ExpectEqual(oneFragment, std::string{ "\nA\n" }, "one prompt fragment must be emitted as one paragraph");
    }

    std::println("the subagent tools declare the parameter surface their prompts promise");
    {
        static_assert(researchToolName == "research", "the research tool must be called 'research'");
        static_assert(historianToolName == "historian", "the historian tool must be called 'historian'");

        static_assert(std::size(researchRequiredParameterNames) == 1, "research must declare exactly one required parameter");
        static_assert(std::size(historianRequiredParameterNames) == 1, "historian must declare exactly one required parameter");
        static_assert(MatchesExactly(researchRequiredParameterNames, std::array{ std::string_view{ "prompt" } }),
                      "research must require exactly 'prompt'");
        static_assert(MatchesExactly(historianRequiredParameterNames, std::array{ std::string_view{ "prompt" } }),
                      "historian must require exactly 'prompt'");

        static_assert(std::size(researchOptionalParameterNames) == 3, "research must declare exactly three optional parameters");
        static_assert(std::size(historianOptionalParameterNames) == 3, "historian must declare exactly three optional parameters");
        static_assert(MatchesExactly(researchOptionalParameterNames,
                                     std::array{ std::string_view{ "sessionId" }, std::string_view{ "turns" }, std::string_view{ "release" } }),
                      "research must offer 'sessionId', 'turns' and 'release', in that order");
        static_assert(MatchesExactly(historianOptionalParameterNames,
                                     std::array{ std::string_view{ "sessionId" }, std::string_view{ "turns" }, std::string_view{ "release" } }),
                      "historian must offer 'sessionId', 'turns' and 'release', in that order");

        // One session may never be granted more than 60 turns over its lifetime, so the declared bounds of `turns`
        // are the lifetime cap the runtime enforces and the floor of one turn a call needs to make progress.
        static_assert(MatchesExactly(researchTurnsBounds, std::array<std::int64_t, 2>{ 1, 60 }), "`turns` must be bounded to 1-60");
        static_assert(MatchesExactly(historianTurnsBounds, std::array<std::int64_t, 2>{ 1, 60 }), "`turns` must be bounded to 1-60");

        static_assert(researchTurnsDocumentedDefault == static_cast<std::int64_t>(SubagentMaxTurns),
                      "the `turns` default research documents must be the budget the runtime grants");
        static_assert(historianTurnsDocumentedDefault == static_cast<std::int64_t>(SubagentMaxTurns),
                      "the `turns` default historian documents must be the budget the runtime grants");

        static_assert(AllNonEmpty(std::array{ researchPromptFragment, historianPromptFragment }),
                      "each subagent tool must carry a prompt fragment");
    }

    return 0;
}
