# "Kern" local agent harness

This workspace contains a minimal C++20 agent harness that can call a local llama.cpp server over REST and execute some simple tools:

- glob(pattern, root_dir)
- grep(pattern, file_path)
- git(command, count)
- read_file_chunk(path, start_line, end_line)
- edit_file_lines(path, operation, start_line, ...)
- write_file(path, content)
- build()

It also includes four specialized subagent tools: researcher, implementer, historian and orchestrator. Each agent (the main orchestrator and the subagents) receives a subset of the tools as required by their mandate, and the orchestrator tool is the one that lets a task be divided into portions that each orchestrator subagent conducts.

## Build

Kern needs OpenSSL 3.0 or later (development files) so it can talk to HTTPS services.

- Debian/Ubuntu: `sudo apt install libssl-dev`
- Windows: install OpenSSL (for example `vcpkg install openssl`, or `winget install ShiningLight.OpenSSL.Dev`) and, if CMake can't find it, set `OPENSSL_ROOT_DIR`.

On Windows with VS 2026:

```cmd
cmake --preset MSVC-Release
cmake --build build/Release
```

On WSL Linux with clang and Ninja installed:

```bash
cmake --preset Clang-Release
cmake --build build/Release
```

## Run

Start a llama.cpp server that exposes an OpenAI-compatible endpoint, for example:

```bash
llama-server -m /path/to/model.gguf --host 127.0.0.1 --port 8080
```

Note: on Windows you can use `winget llama.cpp` to install it.

Then run the harness:

```bash
./build/Release/kern --service llama.cpp --max-turns 10 "Analyze and review the src/main.cpp file. Be tough but fair"
```

When `--model` is omitted, Kern queries the service's OpenAI-compatible `/v1/models` endpoint. If one model is available, it uses that model. If several are available, Kern lists them and exits. If the models API is not supported, Kern leaves the model unspecified so compatible local servers can select or accept their configured default.

The harness will send the request to the model, interpret tool calls, invoke the model with the tool results and then continue the loop until the number of turns is exhausted or the model declares the task complete.

Add `--session-tag TEXT` to label the run in its transcript, so that the run can be selected later:

```bash
./build/Release/kern --session-tag tool-schema-v3 "add a test"
```

## Interactive prompts

Running Kern without a prompt argument, or after a prompt has been answered, drops straight into the next prompt and keeps the conversation going:

```cmd
Enter prompt: analyze src/main.cpp
...
Enter prompt: /help
Available commands:
  /help        list the available commands
  /bye         end the session
Anything else is sent to the model as a prompt.
Enter prompt: /bye
```

A line is a command only when it starts with `/` followed directly by a command word: `/ hello`, `//comment` and `/?` are sent to the model as prompt text, and a prompt given on the command line is never a command. The same holds for a prompt read from a file with `--prompt-file`: the file's contents are prompt text, never a command. An unknown command is reported instead of being sent to the model. End of input (Ctrl+D, or Ctrl+Z on Windows) ends the session without an error; `/bye` does the same explicitly.

After each prompt Kern prints a `[usage]` line with the token counts the service reported for that request and an estimate of how much of the model's context window the conversation now occupies, for example `[usage] prompt 111,546 + completion 5,000 = 116,546 total tokens; the next request starts at about 116,546 of 131,072 tokens (88%) plus whatever is added next`. The estimate leaves out reasoning tokens, which are shown while a response streams but never enter the conversation, and it describes the conversation as the last request left it, so the next request is larger by whatever is added to it. The window itself comes from the service's model list; when the service declares none, Kern assumes 131,072 tokens and says so on the `Context window:` line it prints at startup.

## Prompt files

A long or multi-line prompt, including one that contains non-ASCII text, is easier to keep in a file than to quote on the command line:

```bash
./build/Release/kern --prompt-file notes.md
```

Kern reads the file verbatim as the first prompt, newlines included, so the model sees a multi-line prompt, and then continues in the REPL as usual. A leading UTF-8 byte order mark is dropped so that files saved by Windows editors work. The option may be repeated: if no prompt argument is given, the first file supplies the prompt and the remaining files are supplied to the model in the same standard user conversation message as named JSON prompt files; if a prompt argument is given, the prompt and every prompt file are combined into one user conversation message. An unreadable file aborts the run with an error.

A file can also be added to the next prompt from the REPL: `/prompt-file PATH` stages one file by path instead of supplying the whole prompt, and `/prompt-files GLOB` stages every file the pattern matches in the working directory. Both are one-shot, both may be repeated to add more files to the same prompt, and both report what they staged. A staged file is permanent context, because once it is sent it stays in the conversation for every turn that follows, so one command may add at most 10 files totalling 32 KB: a command that would go over either cap adds nothing and says how many files and how many bytes it matched, and sending the exact same command again adds them anyway.

## Install

Build once, then install. The default location is per-user, so the install needs no elevation, and the project embeds no machine-specific path, so the installed tree can be moved or copied afterwards.

```bash
cmake --install build/Release
```

On Windows that is `%LOCALAPPDATA%\Kern`: the program in `%LOCALAPPDATA%\Kern\bin\kern.exe`, the runtime data (the system prompts) in `%LOCALAPPDATA%\Kern\share\kern\data` and this file in `%LOCALAPPDATA%\Kern\share\doc\kern`. Add `%LOCALAPPDATA%\Kern\bin` to `PATH` to run `kern` from any directory; the install prints that directory, so it can be copied from the install output, and it is the prefix chosen with `--prefix`. Nothing is written to `%LOCALAPPDATA%\Microsoft\WindowsApps`, which holds the app execution aliases the Windows package deployment stack creates, not programs an ordinary install puts there.

Elsewhere that is `~/.local`: the program in `~/.local/bin/kern`, the runtime data in `~/.local/share/kern/data` and this file in `~/.local/share/doc/kern`. Add `~/.local/bin` to `PATH` to run `kern` from any directory.

`--prefix DIR` overrides the location for a single install, and `-DCMAKE_INSTALL_PREFIX=DIR` at configure time makes the override permanent.

```bash
cmake --install build/Release --prefix /opt/kern
```

The per-user default applies when a build directory is configured for the first time, and it also replaces CMake's own Windows default of `Program Files`, because nobody chooses that by accident. Any other prefix already sitting in a build directory's cache is kept, because a prefix in a cache may have been chosen deliberately.

To move an existing build directory to the per-user location, discard its cache and configure again; `--fresh` does both and is the quickest route when the cached prefix is a leftover from an experiment:

```bash
cmake --preset MSVC-Release --fresh
```

The program tells an installed tree from a build tree by looking for the installed data directory beside its `bin` directory, so a build tree and an installed copy keep working side by side.

Three things change once the program is installed:

- Log files and session transcripts go to the per-user state directory instead of the install prefix, which is usually not writable by the user running the program: the raw request and response dumps go to `%LOCALAPPDATA%\Kern\logs` on Windows and to `$XDG_STATE_HOME/Kern/logs` or `~/.local/state/Kern/logs` elsewhere, and the session transcripts go to a `sessions` directory beside it. `--session-dir PATH` and `--show-sessions` still read and write wherever they are pointed.
- The services file does not move: it stays at `%APPDATA%\Kern\services.json` on Windows and at `~/.config/Kern/services.json` elsewhere.
- Run from the directory whose project Kern should work on, as before: the workspace is the current directory, not the install prefix.

- The install step copies only the program and its data, not the libraries it was linked against. The OpenSSL runtime that the build already requires must therefore be present on the machine that runs it, exactly as it must be for the build tree.

## Letting Kern build your project

Kern has no shell and can never run an arbitrary command. The only way it can execute anything is an optional `build` tool, and that tool only exists if the owners of the workspace declare it in a `Kern.build.json` file at the root of the workspace:

```json
{
    "build": {
        "command": "cmake",
        "arguments": ["--build", "--preset", "Clang-Release"],
        "workingDirectory": ".",
        "timeoutSeconds": 600
    }
}
```

Playing safe with the tool surface is still not a sandbox: a `build` command runs the project's own tooling, and project files such as `CMakeLists.txt` are themselves writable, so a build can do whatever the project's build system can do.

A declaration may instead list several commands under `commands` when the build needs more than one step, for example configuring before building so that newly added source files or targets are picked up:

```json
{
    "build": {
        "commands": [
            { "command": "cmake", "arguments": ["--preset", "Clang-Release"] },
            { "command": "cmake", "arguments": ["--build", "--preset", "Clang-Release"] }
        ],
        "workingDirectory": ".",
        "timeoutSeconds": 600
    }
}
```

| Field | Required | Meaning |
|---|---|---|
| `command` | yes | Executable to run, looked up in `PATH`. It is started directly, never through a shell, so pipes, redirection and `&&` are not possible. |
| `commands` | no | Alternative to `command`: an array of command objects that run one after the other. Each object accepts the same `command` (required), `arguments`, `workingDirectory` and `timeoutSeconds` keys, and each has its own default timeout. |
| `arguments` | no | Array of strings passed to `command` verbatim. |
| `workingDirectory` | no | Directory to run in: relative to the workspace root, or absolute inside it. Defaults to the workspace root. |
| `timeoutSeconds` | no | Kills the build after this many seconds (1 to 3600, default 600). |

A declaration uses either a single `command` or a `commands` array, never both. `arguments`, `workingDirectory` and `timeoutSeconds` at the top level of `build` still apply to a single `command` declaration; inside a `commands` array each command object carries its own.

The tool is offered to both the `implement` and the `research` subagents when the workspace declares a build, but never to the orchestrating agent, and it takes no arguments at all: the model chooses *when* to build but never *what* to run, so nothing it writes can reach a command line. The commands of the declaration run in order, the build stops at the first command that fails, and the output of every command is combined into one report. The researcher can only use it to report pre-existing build errors, because it cannot edit files. The model gets back the combined stdout and stderr, the exit code and whether the build timed out; when a declaration lists several commands it also reports the exit code of the failing command and which step failed. Very long output is truncated to its first 8 KiB and its last 24 KiB.

`Kern.build.json` is read-only to Kern: every editing tool refuses to write to that path, because only the owners of a workspace may describe how to build it. Without the file there is no `build` tool at all; with an invalid one Kern refuses to start instead of quietly falling back to something else.

## What Kern may touch

Every path a tool receives is resolved before it is used, so a symbolic link is resolved to its target and a link that points outside the workspace is rejected. An agent therefore cannot read or write outside the workspace through a link, and a linked directory is never descended into by `glob` or `grep`, so a recursive search cannot silently leave the workspace. A symlinked file inside the workspace that points outside is still reported as a `glob` match, but reading it is refused.

`.git` is read-only to Kern, exactly like `Kern.build.json`, and the refusal covers everything below it, so a hook cannot be installed that runs the next time a human runs `git`. `Kern.build.json` is also covered by a prefix test, so no sub-path can be used to reach it, and on file systems that ignore case the comparison ignores case too.

The `build` directory and `.git` are hidden from `glob` and `grep` results because they are typically not relevant to a search. That list is navigation-only: it has no say in whether a write is allowed. `.git` is protected independently by the guarded file system, and `build` is not protected at all, because a workspace's generated output is ordinary content that Kern may write to.

The workspace instruction files, `Kern.txt` and `Kern.md`, are ordinary files that Kern may change. These guards are a safety net for mistakes rather than a security boundary against a build that the workspace owners themselves declared.

## Services and API keys

Every model server Kern talks to is a *service*: a name, an endpoint and, optionally, the place where its API key lives. Choose one each time you run Kern with `--service NAME`:

```bash
./build/Release/kern --service openai --model gpt-4.1 "Review src/main.cpp"
```

Some services are built in and need no configuration or key:
- `llama.cpp`: `http://127.0.0.1:8080/v1/chat/completions`, the default.
- `ollama`: `http://127.0.0.1:11434/v1/chat/completions`.
- `strata`: `http://127.0.0.1:47831/v1/chat/completions`.

Use `--list-services` to see all services and whether their keys are set (key values are never shown). Use `--show-sessions` instead to see the recorded sessions: it prints a table of their `id`, `role`, `tag`, `model`, `status`, `resumed-from`, `turns` and `prompt`, then a count, then a line saying how to continue one with `--resume <id>`. The listing covers main sessions only, since the sessions a tool started belong to the run that started them, and it is ordered oldest first so that the most recent sessions stay on screen; the `resumed-from` column names the session a resumed run continued, and is `-` for a session that continued nothing. The `turns` column is counted from the turn file rather than the manifest, so a session interrupted mid-turn still reports the turns it completed, the `prompt` column is a one-line, UTF-8-safe excerpt of the recorded first prompt, and a manifest it cannot parse is listed as `unreadable` rather than skipped.

Other options: `--model NAME` overrides the service's default model, `--port N` overrides the endpoint's port, `--endpoint URL` uses an ad-hoc endpoint that needs no key, and `--prompt-file PATH` reads the first prompt from a file instead of the command line (see [Prompt files](#prompt-files)). `--record <on|off>` controls session recording (`on` is the default, and `off` disables it entirely), `--keep-awake <on|off>` asks the operating system not to suspend the computer while a prompt is interacting with the model (`on` is the default, and `off` leaves the system's own power policy untouched; on Windows this is done with `SetThreadExecutionState`, on Linux Kern holds an automatic-suspend (idle) inhibitor lock through `systemd-inhibit` when that tool is installed and on macOS through `caffeinate`, which is why a manual suspend such as closing a laptop lid still works, and where no inhibitor can be obtained Kern simply does nothing). The inhibitor is released before Kern returns to the REPL and waits for the next prompt. `--session-dir PATH` writes the transcripts somewhere other than the workspace's own `.Kern/private/sessions` directory, and `--session-tag TEXT` labels a run, for example `tool-schema-v3`.

`--resume SESSION-ID` continues a recorded session instead of starting an empty conversation: Kern rebuilds the history from the transcript (see [`Session transcripts`](#session-transcripts)) and the run goes on from the messages the earlier one ended with. It is an option of the ordinary run action rather than a mode flag of its own, precisely so that it composes with a trailing prompt (`kern --resume abc123 "carry on"`) and with `--prompt-file`, and with neither of those the history is loaded and Kern asks for the prompt that continues it. A resumed run is a new session in the transcript directory, with its own id and its own transcript, and its manifest's `provenance.resumedFrom` names the session it continued, so a resumed run is never mistaken for a fresh one and its turn budget starts fresh. It keeps the current system prompt, tool set and model rather than the ones in the old manifest, since an old system prompt may name tools that no longer exist. The reconstruction is tolerant by design: a torn last line is dropped, a line that does not parse costs only that line, and a problem prints a note rather than ending the run, so a session cut off by Ctrl-C is exactly the kind of session that can be resumed.

### Declaring services

Add your own in `~/.config/Kern/services.json` (Linux; `$XDG_CONFIG_HOME/Kern/services.json` if set) or `%APPDATA%\Kern\services.json` (Windows). A service with the same name as a built-in replaces it.

```json
{
    "services": {
        "openai": {
            "endpoint": "https://api.openai.com/v1/chat/completions",
            "apiKeyEnv": "OPENAI_API_KEY",
            "model": "gpt-4.1"
        },
        "other-provider": {
            "endpoint": "https://api.example.com/v1/chat/completions",
            "apiKeyEnv": "EXAMPLE_API_KEY"
        },
        "lan-server": {
            "endpoint": "http://192.168.1.20:8080/v1/chat/completions",
            "allowInsecure": true
        }
    }
}
```

| Field | Required | Meaning |
|---|---|---|
| `endpoint` | yes | `http://` or `https://` URL of the chat completions API. |
| `apiKeyEnv` | no | Name of the environment variable holding this service's API key. |
| `model` | no | Default model for this service (the default is `gemma4`). |
| `allowInsecure` | no | Permits plain `http://` to a host that isn't this machine. |
| `maxTokens` | no | Caps the output of each response (sent as `max_tokens`). Some services reserve credits for the model's maximum output on every request, so a lower cap can avoid "insufficient balance" or rate-limit errors. Unset by default. |

### Providing the API key

Put each key in the environment variable named by its `apiKeyEnv`, in the shell you run Kern from:

```bash
export OPENAI_API_KEY='...'          # Linux (add to a private file such as ~/.profile only if you must)
```

```powershell
$env:OPENAI_API_KEY = '...'          # Windows PowerShell, current session only
setx OPENAI_API_KEY "..."            # Windows, persistent for the current user (new terminals only)
```

Kern never stores keys in `services.json` (it refuses to load a file with an `apiKey` field), and never prints or logs them. Each service has its own variable, so any number of services can be configured at once. If a service needs a key and the variable is missing or unusable, Kern stops before sending anything.

Tips: avoid typing keys directly on a command line that is saved in your shell history (for example, read it with `read -rs OPENAI_API_KEY; export OPENAI_API_KEY`), and never commit them to a repository.

### Transport security

- Keys are only sent over HTTPS (certificates are verified) or to this machine (`localhost`, `127.x.x.x`, `::1`).
- Plain `http://` to any other host is refused unless that service has `"allowInsecure": true` in `services.json`. Use this only for networks you trust, such as a server on your own LAN.

### Planned: OS credential store

Support for the Windows Credential Manager and libsecret is planned. It will be consulted before the environment variable, which will remain as a fallback, so existing setups will keep working unchanged.

## Troubleshooting and logging

Use `--log-level LEVEL` to get diagnostics on stderr (so they don't mix with the agent's output). Levels: `off`, `error`, `warning` (default), `info`, `debug`, `trace`.

```bash
./build/Release/kern --service openai --log-level debug "Review src/main.cpp"
```

- `error` / `warning`: failures, such as a connection or TLS error, or a response that ended without a finish reason.
- `debug`: each request (URL, size, model, message count), the HTTP status, timing, size of the response and the finish reason. It also saves the complete raw response of every turn as `logs/<id>_<turn>_response_raw.txt`, next to the `..._request.json` that is always written. The `logs` directory is next to the `kern` executable of a build tree, and in the per-user state directory of an installed program (see [Install](#install)).
- `trace`: additionally prints every server-sent event as it arrives.

### Session transcripts

Every run records itself, by default. Two files are written in the workspace's own `.Kern/private/sessions` directory (or under `--session-dir PATH`), both named with the run's log id: `<id>_session.json` is the manifest, written when the run starts and rewritten when it ends, and `<id>_turns.jsonl` gets one appended JSON object per line, each carrying a `kind` discriminator and one line appended for every prompt the session is given as well as one appended when the session compacts tool calls out of its conversation. `--record off` disables this entirely.

The manifest holds `schemaVersion` (currently 5), `complete`, `identity` (id, role, parent id, tag), `provenance` (build id, model, decoding parameters, endpoint host/port/path/secure, max tokens, max turns, and `resumedFrom`, which is present only when the run continued an earlier session), `inputs` (system prompt, tool definitions) and `outcome`. A line whose `kind` is `"user"` is `{"kind":"user","text":...,"promptFiles":[...]}`, so the prompt sits on its own line rather than only in the manifest. A line whose `kind` is `"turn"` holds the turn number, the token usage, the wall time of the response, the finish reason, the assistant text, the model's reasoning and the tool calls made and their results, all stored in full: assistant text, reasoning and tool results (each with its `resultLength`) are never truncated, so the file is a complete record of the conversation rather than a summary. A line whose `kind` is `"compact"` carries `removedCallIds`, the tool calls the session compacted out of its conversation, and replaying the transcript re-applies it, so a compacted conversation is resumed as compacted rather than resurrected.

The recorded transcripts are searchable with the `historian` subagent's `transcripts` tool, which matches an egrep regex and reports the session id, file, line, turn and JSON path of each match, so earlier work stays recoverable after a compaction. By default it searches the whole logical session, the caller's own session plus every session it was resumed from, because a resumption is not a boundary, and its result names the scope it searched and how many sessions that was; `scope` widens it to `subagents` (the caller plus its resumptions plus the sessions the caller started) or `directory` (every transcript in the sessions directory, which reaches unrelated sessions), `lineage` is accepted as a synonym for `session` because the session already includes every resumption, and an exact `session_id` reads one named other session and overrides `scope`. A recorded session can also be continued rather than merely read, with `--resume <id>` as described above, so a run that was interrupted can pick up its conversation where it stopped.

- Recording is best effort: a transcript that cannot be written logs a warning, disables further recording for that run and never fails the run.
- A manifest with `"complete": false` marks a run that did not finish, so such a transcript is evidence rather than a case.
- The sessions directory belongs to the workspace rather than to the user: it is `<workspace>/.Kern/private/sessions`, and `<workspace>/.Kern/private/.gitignore`, holding a single `*` line, is written the first time that directory is created, so everything Kern keeps under `.Kern` — transcripts included — is never committed to the workspace's repository. When the workspace directory cannot be created, Kern falls back to the per-user state directory and warns rather than refusing to record.
- Credential material is never written to a transcript; only the endpoint's host, port, path and secure flag are recorded.

## Planning

`planning/` holds proposals for work that is not finished: a plan may be partly implemented, but it lists only what is still pending, and nothing in it is documentation of the current behaviour of the code.

`planning/README.md` is the index: it lists the pending plans and the rules for managing that directory, so read it first. Each plan is a self-contained `NN-slug.md` file, opened by a `Status:` line and cross-referenced by relative links to the other plans.

- Source changes go in `src/`, tests in `tests/`, and pending design work that has been agreed but not built goes in `planning/` as a plan, not scattered through code comments or issues.
- Plans describe intent; the code and its tests remain the source of truth for what Kern actually does.
- A plan describes only pending work: implementing part of it rewrites it in the same change so that it matches the code as it now is, because the record of what was done belongs in the commit history rather than in the plan.
