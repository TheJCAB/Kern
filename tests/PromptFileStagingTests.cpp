#include "PromptFileStaging.h"

#include "FileUtilities.h"

#include "TestUtilities.h"

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <print>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

int main() try
{
    std::println("Test a single file is staged and taken");

    {
        auto const tempDir = CreateTempDirectory("kern_staging_test_");
        auto const filePath = tempDir / "notes.txt";

        std::string const expectedContent = "first line\nsecond line\n";
        RawWriteTextFile(filePath, expectedContent);

        PromptFileStaging staging;
        PromptFileAddResult const result = staging.Add({ &filePath, 1 }, /*force=*/false);

        Expect(result.ok, "staging one small file should succeed");
        Expect(!result.refused, "a staging request inside the caps is never refused");
        ExpectEqual(staging.Count(), std::size_t{ 1 }, "one file should be staged");
        ExpectEqual(staging.TotalBytes(), expectedContent.size(), "the staged bytes should be the file's size");

        std::vector<PromptFile> const taken = staging.Take();
        ExpectEqual(taken.size(), std::size_t{ 1 }, "taking should return the staged file");
        ExpectEqual(taken.front().filename, filePath.string(), "the taken file should keep its path as its name");
        ExpectEqual(taken.front().content, expectedContent, "the taken file should carry the file's text");

        std::filesystem::remove_all(tempDir);
    }

    std::println("Test taking empties the staging area");

    {
        auto const tempDir = CreateTempDirectory("kern_staging_test_");
        auto const filePath = tempDir / "notes.txt";
        RawWriteTextFile(filePath, "text");

        PromptFileStaging staging;
        Expect(staging.Add({ &filePath, 1 }, /*force=*/false).ok, "staging the file should succeed");

        std::vector<PromptFile> const first = staging.Take();
        ExpectEqual(first.size(), std::size_t{ 1 }, "the first take should return the staged file");
        ExpectEqual(staging.Count(), std::size_t{ 0 }, "an emptied area holds no files");
        ExpectEqual(staging.TotalBytes(), std::size_t{ 0 }, "an emptied area holds no bytes");

        std::vector<PromptFile> const second = staging.Take();
        Expect(second.empty(), "a second take should return nothing");
        ExpectEqual(staging.Count(), std::size_t{ 0 }, "the second take leaves the area empty");

        std::filesystem::remove_all(tempDir);
    }

    std::println("Test separate adds accumulate until the area is taken");

    {
        auto const tempDir = CreateTempDirectory("kern_staging_test_");
        auto const firstPath = tempDir / "first.txt";
        auto const secondPath = tempDir / "second.txt";
        RawWriteTextFile(firstPath, "first");
        RawWriteTextFile(secondPath, "second");

        PromptFileStaging staging;
        Expect(staging.Add({ &firstPath, 1 }, /*force=*/false).ok, "staging the first file should succeed");
        Expect(staging.Add({ &secondPath, 1 }, /*force=*/false).ok, "staging the second file should succeed");
        ExpectEqual(staging.Count(), std::size_t{ 2 }, "two separate adds should stage two files");

        std::filesystem::remove_all(tempDir);
    }

    std::println("Test duplicate file names are skipped");

    {
        auto const tempDir = CreateTempDirectory("kern_staging_test_");
        auto const filePath = tempDir / "notes.txt";
        RawWriteTextFile(filePath, "notes");

        PromptFileStaging staging;

        std::vector<std::filesystem::path> const twice{ filePath, filePath };
        PromptFileAddResult const once = staging.Add(twice, /*force=*/false);
        Expect(once.ok, "a request naming one file twice should succeed");
        ExpectEqual(staging.Count(), std::size_t{ 1 }, "a file named twice in one request is staged once");

        PromptFileAddResult const later = staging.Add({ &filePath, 1 }, /*force=*/false);
        Expect(later.ok, "repeating an already staged file is not a failure");
        ExpectEqual(staging.Count(), std::size_t{ 1 }, "an already staged file is not staged again");

        std::filesystem::remove_all(tempDir);
    }

    std::println("Test a read error stages nothing");

    {
        auto const tempDir = CreateTempDirectory("kern_staging_test_");
        auto const goodPath = tempDir / "good.txt";
        RawWriteTextFile(goodPath, "good");

        PromptFileStaging staging;
        Expect(staging.Add({ &goodPath, 1 }, /*force=*/false).ok, "staging the readable file should succeed");
        std::size_t const countBefore = staging.Count();
        std::size_t const bytesBefore = staging.TotalBytes();

        std::filesystem::path const missingPath = tempDir / "missing.txt";
        std::vector<std::filesystem::path> const request{ goodPath, missingPath };
        PromptFileAddResult const result = staging.Add(request, /*force=*/false);

        Expect(!result.ok, "a request with an unreadable file should fail");
        Expect(!result.refused, "a read error is not a refusal for exceeding the caps");
        ExpectEqual(staging.Count(), countBefore, "a failed request should leave the staged count untouched");
        ExpectEqual(staging.TotalBytes(), bytesBefore, "a failed request should leave the staged bytes untouched");

        std::filesystem::remove_all(tempDir);
    }

    std::println("Test the file cap refuses and force overrides it");

    {
        auto const tempDir = CreateTempDirectory("kern_staging_test_");

        std::vector<std::filesystem::path> ninePaths;
        for (std::size_t index = 0; index < 9; ++index)
        {
            std::filesystem::path const path = tempDir / (std::to_string(index) + ".txt");
            RawWriteTextFile(path, "text");
            ninePaths.push_back(path);
        }

        std::vector<std::filesystem::path> twoMore;
        for (std::size_t index = 9; index < 11; ++index)
        {
            std::filesystem::path const path = tempDir / (std::to_string(index) + ".txt");
            RawWriteTextFile(path, "text");
            twoMore.push_back(path);
        }

        PromptFileStaging staging;
        Expect(staging.Add(ninePaths, /*force=*/false).ok, "nine files are inside the file cap");
        ExpectEqual(staging.Count(), std::size_t{ 9 }, "nine files should be staged");

        PromptFileAddResult const refusedRequest = staging.Add(twoMore, /*force=*/false);
        Expect(!refusedRequest.ok, "a request over the file cap should not succeed");
        Expect(refusedRequest.refused, "a request over the file cap should be refused");
        ExpectEqual(staging.Count(), std::size_t{ 9 }, "a refused request adds no file");

        PromptFileAddResult const forcedRequest = staging.Add(twoMore, /*force=*/true);
        Expect(forcedRequest.ok, "forcing the same request should succeed");
        Expect(!forcedRequest.refused, "a forced request is never refused");
        ExpectEqual(staging.Count(), std::size_t{ 11 }, "forcing the request should exceed the file cap");

        std::filesystem::remove_all(tempDir);
    }

    std::println("Test the byte cap refuses and force overrides it");

    {
        auto const tempDir = CreateTempDirectory("kern_staging_test_");
        auto const largePath = tempDir / "large.txt";
        auto const smallPath = tempDir / "small.txt";

        // A file that fills the cap exactly, so that one more small file is the request that goes over it.
        std::string const largeContent(PromptFileMaxTotalBytes, 'x');
        RawWriteTextFile(largePath, largeContent);
        RawWriteTextFile(smallPath, "x");

        PromptFileStaging staging;
        Expect(staging.Add({ &largePath, 1 }, /*force=*/false).ok, "a file just under the byte cap is staged");
        std::size_t const bytesBefore = staging.TotalBytes();

        PromptFileAddResult const refusedRequest = staging.Add({ &smallPath, 1 }, /*force=*/false);
        Expect(!refusedRequest.ok, "a request over the byte cap should not succeed");
        Expect(refusedRequest.refused, "a request over the byte cap should be refused");
        ExpectEqual(staging.TotalBytes(), bytesBefore, "a refused request adds no byte");
        ExpectEqual(staging.Count(), std::size_t{ 1 }, "a refused request adds no file");

        // The message states the resulting total and both limits, so a reader can see what was hit.
        std::size_t const resultingBytes = bytesBefore + 1;
        Expect(refusedRequest.message.contains(std::to_string(resultingBytes)),
            "the refusal message should name the resulting byte total");
        Expect(refusedRequest.message.contains(std::to_string(PromptFileMaxTotalBytes)),
            "the refusal message should name the byte limit");
        Expect(refusedRequest.message.contains("Send the exact same command again"),
            "the refusal message should say how to add the files anyway");
        Expect(refusedRequest.message.contains("limited context window"), "the refusal message should say why the limit exists");

        PromptFileAddResult const forcedRequest = staging.Add({ &smallPath, 1 }, /*force=*/true);
        Expect(forcedRequest.ok, "forcing the same request should succeed");
        ExpectEqual(staging.Count(), std::size_t{ 2 }, "forcing the request should exceed the byte cap");

        std::filesystem::remove_all(tempDir);
    }

    std::println("Test ReadPromptFile strips a byte order mark and keeps several lines");

    {
        auto const tempDir = CreateTempDirectory("kern_staging_test_");
        auto const bomPath = tempDir / "bom.txt";
        auto const multiLinePath = tempDir / "multi.txt";

        RawWriteTextFile(bomPath, "\xEF\xBB\xBF" "body");
        RawWriteTextFile(multiLinePath, "first\nsecond\nthird\n");

        ExpectEqual(ReadPromptFile(bomPath), std::string{ "body" }, "a leading byte order mark should be dropped");
        ExpectEqual(ReadPromptFile(multiLinePath), std::string{ "first\nsecond\nthird\n" },
            "every line of a prompt file should be kept");

        std::filesystem::path const missingPath = tempDir / "absent.txt";
        bool threw = false;
        try
        {
            ReadPromptFile(missingPath);
        }
        catch (std::runtime_error const& error)
        {
            threw = true;
            Expect(std::string_view{ error.what() }.contains(missingPath.string()),
                "the error should name the prompt file it could not read");
        }
        Expect(threw, "reading a missing prompt file should throw std::runtime_error");

        std::filesystem::remove_all(tempDir);
    }

    std::println("All PromptFileStaging tests passed!");
    return 0;
}
catch (std::exception const& ex)
{
    std::println(stderr, "PromptFileStaging test failed: {}", ex.what());
    return 1;
}
