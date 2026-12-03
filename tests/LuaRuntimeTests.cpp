#include "LuaRuntime.h"

#include "TestUtilities.h"

#include <cstdint>
#include <print>
#include <string>

int main()
{
    std::println("a chunk returns the value of its explicit return");
    {
        json const result = RunLuaScript("return 1 + 1");

        ExpectEqual(result["ok"].get<bool>(), true, "a plain arithmetic chunk must be ok");
        ExpectEqual(result["result"].get<std::int64_t>(), std::int64_t{ 2 }, "1 + 1 must come back as 2");
    }

    std::println("the arithmetic the model is expected to use gives Lua semantics");
    {
        json const power = RunLuaScript("return 2^10");

        ExpectEqual(power["ok"].get<bool>(), true, "an exponentiation chunk must be ok");
        Expect(power["result"].is_number(), "2^10 must come back as a number");
        ExpectEqual(power["result"].get<double>(), 1024.0, "^ must be power, so 2^10 is 1024");

        json const division = RunLuaScript("return (7 / 2)");

        ExpectEqual(division["ok"].get<bool>(), true, "a division chunk must be ok");
        ExpectEqual(division["result"].get<double>(), 3.5, "/ must be float division, so 7 / 2 is 3.5");

        json const floor = RunLuaScript("return math.floor(3.7)");

        ExpectEqual(floor["ok"].get<bool>(), true, "a math.floor chunk must be ok");
        ExpectEqual(floor["result"].get<std::int64_t>(), std::int64_t{ 3 }, "math.floor must round down to 3");
    }

    std::println("strings, booleans and the standard libraries reach the result");
    {
        json const concatenation = RunLuaScript("return \"a\" .. \"b\"");

        ExpectEqual(concatenation["ok"].get<bool>(), true, "a concatenation chunk must be ok");
        ExpectEqual(concatenation["result"].get<std::string>(), std::string("ab"), ".. must concatenate strings");

        json const boolean = RunLuaScript("return true");

        ExpectEqual(boolean["ok"].get<bool>(), true, "a boolean chunk must be ok");
        ExpectEqual(boolean["result"].get<bool>(), true, "a returned true must arrive as JSON true");

        json const upper = RunLuaScript("return string.upper(\"kern\")");

        ExpectEqual(upper["ok"].get<bool>(), true, "a string library chunk must be ok");
        ExpectEqual(upper["result"].get<std::string>(), std::string("KERN"), "the string library must be available");

        // The accented letter is spelled as two Lua byte escapes, so the case tests UTF-8 counting rather than
        // depending on the C++ execution character set.
        json const utf8Length = RunLuaScript("return utf8.len(\"h\\xC3\\xA9llo\")");

        ExpectEqual(utf8Length["ok"].get<bool>(), true, "a utf8 library chunk must be ok");
        ExpectEqual(utf8Length["result"].get<std::int64_t>(), std::int64_t{ 5 }, "the utf8 library must count code points");
    }

    std::println("a chunk that returns nothing reports no result");
    {
        json const result = RunLuaScript("local a = 1");

        ExpectEqual(result["ok"].get<bool>(), true, "a chunk without an explicit return must still be ok");
        Expect(!result.contains("result"), "a chunk that returns nothing must not report a result member");
        Expect(result.contains("output"), "every outcome must carry the captured output");
    }

    std::println("several return values arrive as an array");
    {
        json const result = RunLuaScript("return 1, 2");

        ExpectEqual(result["ok"].get<bool>(), true, "returning two values must be ok");
        Expect(result["result"].is_array(), "two returned values must become a JSON array");
        ExpectEqual(result["result"].size(), std::size_t{ 2 }, "two returned values must keep their count");
        ExpectEqual(result["result"][0].get<std::int64_t>(), std::int64_t{ 1 }, "the first returned value must be first in the array");
        ExpectEqual(result["result"][1].get<std::int64_t>(), std::int64_t{ 2 }, "the second returned value must be second in the array");
    }

    std::println("a table of consecutive integer keys arrives as an array");
    {
        json const result = RunLuaScript("return {1, 2, 3}");

        ExpectEqual(result["ok"].get<bool>(), true, "a sequence chunk must be ok");
        Expect(result["result"].is_array(), "keys 1..n must become a JSON array");
        ExpectEqual(result["result"].size(), std::size_t{ 3 }, "the sequence must keep all three elements");
        ExpectEqual(result["result"][2].get<std::int64_t>(), std::int64_t{ 3 }, "the sequence must keep its order");
    }

    std::println("a table of named keys arrives as an object");
    {
        json const result = RunLuaScript("return {a = 1}");

        ExpectEqual(result["ok"].get<bool>(), true, "a named-field chunk must be ok");
        Expect(result["result"].is_object(), "named keys must become a JSON object");
        ExpectEqual(result["result"]["a"].get<std::int64_t>(), std::int64_t{ 1 }, "a named field must keep its value");
    }

    std::println("mixed keys are an object, never a sequence");
    {
        json const result = RunLuaScript("return {1, 2, x = 3}");

        ExpectEqual(result["ok"].get<bool>(), true, "a mixed-key chunk must be ok");
        Expect(result["result"].is_object(), "a table with a named key is not a sequence");
        Expect(result["result"].contains("1"), "the positional entries must be kept as string keys");
        Expect(result["result"].contains("x"), "the named entry must be kept under its own key");
        ExpectEqual(result["result"]["x"].get<std::int64_t>(), std::int64_t{ 3 }, "the named entry must keep its value");
    }

    std::println("a syntax error is a returned failure, not a throw");
    {
        json const result = RunLuaScript("return +");

        ExpectEqual(result["ok"].get<bool>(), false, "an unparsable chunk must not report ok");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("syntax_error"), "an unparsable chunk must fail as syntax_error");
        Expect(!result["error"].get<std::string>().empty(), "a syntax error must carry a message");
        Expect(result.contains("output"), "a failed chunk must still carry the captured output");
    }

    std::println("a script error is a returned lua_error");
    {
        json const result = RunLuaScript("error(\"boom\")");

        ExpectEqual(result["ok"].get<bool>(), false, "a chunk that raises an error must not report ok");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("lua_error"), "a raised error must fail as lua_error");
        Expect(result["error"].get<std::string>().find("boom") != std::string::npos, "the raised message must appear in the error");

        json const nilArithmetic = RunLuaScript("return nil + 1");

        ExpectEqual(nilArithmetic["ok"].get<bool>(), false, "an arithmetic error must not report ok");
        ExpectEqual(nilArithmetic["errorCode"].get<std::string>(), std::string("lua_error"), "arithmetic on nil must fail as lua_error");
    }

    std::println("print output is captured with Lua formatting");
    {
        json const withReturn = RunLuaScript("print(\"hi\") return 1");

        ExpectEqual(withReturn["ok"].get<bool>(), true, "a chunk that prints and returns must be ok");
        ExpectEqual(withReturn["output"].get<std::string>(), std::string("hi\n"), "each print call must end its line with a newline");

        json const withArguments = RunLuaScript("print(\"a\", \"b\")");

        ExpectEqual(withArguments["ok"].get<bool>(), true, "a chunk that prints two values must be ok");
        ExpectEqual(withArguments["output"].get<std::string>(), std::string("a\tb\n"), "print must separate its arguments with a tab");

        json const withNumber = RunLuaScript("print(1 + 1)");

        ExpectEqual(withNumber["ok"].get<bool>(), true, "a chunk that prints a number must be ok");
        ExpectEqual(withNumber["output"].get<std::string>(), std::string("2\n"), "a printed integer must keep its integer form");
    }

    std::println("the dangerous standard libraries and loaders are absent");
    {
        for (std::string const name : { "io", "os", "package", "debug", "require", "dofile", "loadfile", "load" })
        {
            json const result = RunLuaScript(std::format("return type({})", name));

            ExpectEqual(result["ok"].get<bool>(), true, std::format("type({}) must be a readable chunk", name));
            ExpectEqual(result["result"].get<std::string>(), std::string("nil"), std::format("{} must not be reachable from a script", name));
        }
    }

    std::println("the allowed standard libraries are open");
    {
        for (std::string const name : { "table", "string", "math", "utf8", "coroutine" })
        {
            json const result = RunLuaScript(std::format("return type({})", name));

            ExpectEqual(result["ok"].get<bool>(), true, std::format("type({}) must be a readable chunk", name));
            ExpectEqual(result["result"].get<std::string>(), std::string("table"), std::format("{} must be available to a script", name));
        }
    }

    std::println("an endless loop is stopped by the instruction budget");
    {
        json const result = RunLuaScript("while true do end");

        ExpectEqual(result["ok"].get<bool>(), false, "a chunk that never finishes must not report ok");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("instruction_limit"), "an endless loop must fail as instruction_limit");
    }

    std::println("the instruction budget leaves room for ordinary work");
    {
        json const result = RunLuaScript("local s = 0 for i = 1, 10000 do s = s + i end return s");

        ExpectEqual(result["ok"].get<bool>(), true, "a heavy but finite loop must be ok");
        ExpectEqual(result["result"].get<std::int64_t>(), std::int64_t{ 50005000 }, "the loop must not be cut short");
    }

    std::println("runaway print output is capped and flagged");
    {
        json const result = RunLuaScript("for i = 1, 10000 do print(string.rep(\"x\", 100)) end");

        ExpectEqual(result["ok"].get<bool>(), true, "printing more than the cap must not fail the chunk");
        Expect(result.contains("outputTruncated"), "a capped output must be flagged as truncated");
        ExpectEqual(result["outputTruncated"].get<bool>(), true, "the truncation flag must be true");
        std::string const output = result["output"].get<std::string>();
        Expect(output.size() <= LuaMaxOutputChars, "the captured output must not exceed LuaMaxOutputChars");
        Expect(!output.empty(), "a capped output must still carry what was captured");
    }

    std::println("a small output is not flagged as truncated");
    {
        json const result = RunLuaScript("print(\"x\")");

        ExpectEqual(result["ok"].get<bool>(), true, "a small print must be ok");
        Expect(!result.contains("outputTruncated"), "an output under the cap must not be flagged as truncated");
    }

    std::println("a script over the size limit is refused before it runs");
    {
        std::string const code   = std::string(LuaMaxScriptChars + 1, ' ');
        json const        result = RunLuaScript(code);

        ExpectEqual(result["ok"].get<bool>(), false, "a script over LuaMaxScriptChars must not run");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("too_long"), "a script over the limit must fail as too_long");
    }

    std::println("an empty script is refused");
    {
        json const result = RunLuaScript("");

        ExpectEqual(result["ok"].get<bool>(), false, "an empty script must not report ok");
        ExpectEqual(result["errorCode"].get<std::string>(), std::string("invalid_argument"), "an empty script must fail as invalid_argument");
    }

    std::println("a value that is not JSON-safe is an unsupported_result");
    {
        json const function = RunLuaScript("return print");

        ExpectEqual(function["ok"].get<bool>(), false, "returning a function must not report ok");
        ExpectEqual(function["errorCode"].get<std::string>(), std::string("unsupported_result"), "a function result must fail as unsupported_result");
    }

    std::println("a table that refers to itself is an unsupported_result");
    {
        json const result = RunLuaScript("local t = {} t.self = t return t");

        ExpectEqual(result["ok"].get<bool>(), false, "a self-referential table must not report ok");
        ExpectEqual(result["errorCode"].get<std::string>(),
                    std::string("unsupported_result"),
                    "a cycle must fail as unsupported_result rather than returning a broken value");
    }

    std::println("runaway allocation is stopped by a budget");
    {
        json const result = RunLuaScript("local t = {} while true do t[#t + 1] = string.rep(\"x\", 10000) end");

        ExpectEqual(result["ok"].get<bool>(), false, "a chunk that allocates without bound must not report ok");

        std::string const errorCode = result["errorCode"].get<std::string>();
        Expect(errorCode == "memory_limit" || errorCode == "instruction_limit",
               "runaway allocation must trip the memory or the instruction budget");
    }

    std::println("no global survives from one call to the next");
    {
        json const assigned = RunLuaScript("x = 5 return x");

        ExpectEqual(assigned["ok"].get<bool>(), true, "assigning a global must be ok");
        ExpectEqual(assigned["result"].get<std::int64_t>(), std::int64_t{ 5 }, "the global must be visible inside its own call");

        json const observed = RunLuaScript("return x == nil");

        ExpectEqual(observed["ok"].get<bool>(), true, "reading the same name in a later call must be ok");
        ExpectEqual(observed["result"].get<bool>(), true, "a later call must start from a fresh state");
    }

    std::println("a failing call leaves no broken state behind");
    {
        json const failure = RunLuaScript("error(\"boom\")");

        ExpectEqual(failure["ok"].get<bool>(), false, "the failing chunk must not report ok");

        json const after = RunLuaScript("return 1 + 1");

        ExpectEqual(after["ok"].get<bool>(), true, "the call after a failure must still be ok");
        ExpectEqual(after["result"].get<std::int64_t>(), std::int64_t{ 2 }, "the call after a failure must still compute");
    }

    std::println("All tests passed!");
    return 0;
}
