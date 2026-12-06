#pragma once

#include "CommandLine.h"

// Runs the orchestrator agent, which is the main session of this process: it resolves the endpoint, the model and the
// system prompt, owns the registry of live subagent sessions, and reads prompts from the terminal until the person at
// the prompt ends the session. It returns the exit status of the process, exactly as `main` reports it.
int RunOrchestrator(CommandLineOptions const& options);
