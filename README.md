# hermit

A private coding agent for the terminal, in the spirit of opencode, written in C++20.

- Talks **only** to the OpenAI-compatible endpoints you configure (`http://` or `https://`, API key optional).
- No telemetry, no update checks, no model catalogue downloads, no sharing, no web tools.
- MCP servers, local (stdio) and remote (Streamable HTTP), for the tools you choose to add.
- opencode-style TUI: streaming markdown, tool calls with diffs, agents (build / plan), command palette,
  model / session / theme pickers, `@file` mentions, inline permission prompts.
- Rule-based permissions (`allow` / `ask` / `deny`) globally, per agent and **per model**. Permissive by default.
- One third-party dependency: system OpenSSL (for `https://`). JSON, HTTP, SSE and the TUI are implemented here.

## Build

Requires Linux, a C++20 compiler (GCC 11+ / Clang 14+), CMake 3.16+ and OpenSSL headers (`libssl-dev`).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure     # 131 unit tests
./build/hermit
```

`-DHERMIT_SANITIZE=ON` builds with AddressSanitizer + UBSan.

## Quick start

Start `hermit` in a project directory and type `/connect`: enter the base URL
(e.g. `http://localhost:11434/v1` for Ollama, `http://localhost:8080/v1` for llama.cpp),
an optional API key and a name. Then pick a model with `/models`.

No model at hand? `python3 scripts/mock_openai_server.py` starts a scripted fake endpoint on
`http://127.0.0.1:8089/v1` (prompts containing "bash", "write", "edit", "outside" or "slow" trigger tool calls).

```sh
hermit                        # terminal UI
hermit -c                     # continue the latest session of this directory
hermit run "explain main.cpp" # one prompt, no UI; answer on stdout, tool log on stderr
hermit run --yes "..."        # ...and approve anything that would ask
hermit models                 # list models of all endpoints
hermit mcp                    # connect the MCP servers and list their tools
```

## Configuration

JSON with comments. Layers, later wins:

1. built-in defaults
2. endpoints added with `/connect` (`~/.local/share/hermit/providers.json`, mode 0600)
3. `~/.config/hermit/hermit.json` (or the file named by `$HERMIT_CONFIG`)
4. `./hermit.json` in the project

A project file may change models, agents, permissions and theme, but its `provider` and `mcp` sections are
**ignored** (with a warning): a cloned repository must not be able to redirect your prompts or keys, start
programs, or make hermit contact other servers.

```jsonc
{
  "model": "local/qwen2.5-coder:14b",          // provider/model
  "theme": "hermit",                            // hermit, tokyonight, gruvbox, catppuccin, nord, paper
  "mouse": true,                                // wheel scrolling (hold shift to select text)
  "maxSteps": 100,                              // tool round-trips per prompt
  "instructions": ["docs/CONVENTIONS.md"],      // extra rule files, in addition to AGENTS.md

  "provider": {
    "local": {
      "name": "Ollama",
      "baseUrl": "http://localhost:11434/v1",
      "models": {
        "qwen2.5-coder:14b": {
          "name": "Qwen Coder 14b",
          "contextWindow": 32768,               // enables the context % in the header
          "permission": { "bash": "ask" }       // this model must ask before running commands
        }
      }
    },
    "work": {
      "baseUrl": "https://llm.internal.example/v1",
      "apiKey": "{env:WORK_LLM_KEY}",           // or "{file:~/.secrets/key}", or the literal key
      "headers": { "X-Team": "platform" },
      "tls": { "verify": true, "caFile": "~/certs/internal-ca.pem" },
      "timeoutSeconds": 600,                    // max silence while waiting for the model
      "includeUsage": true,                     // send stream_options.include_usage
      "options": { "temperature": 0.2 }         // merged into every request body
    }
  },

  "permission": {
    "edit": "allow",
    "bash": { "*": "allow", "git push *": "ask", "rm -rf *": "deny" },
    "read": { "*": "allow", "*.env": "deny" },
    "external_directory": "ask"
  },

  "agent": {
    "review": {
      "description": "Read-only reviewer",
      "prompt": "Review the code. Never modify anything.",
      "permission": { "edit": "deny", "bash": { "*": "deny", "git diff*": "allow", "git log*": "allow" } },
      "model": "work/big-model"                 // optional per-agent model
    }
  }
}
```

Models reported by the endpoint's `/models` route show up in `/models` automatically; listing them in the
config is only needed for display names, context sizes and per-model permissions.

### Permissions

A rule is `permission → pattern → action`. Patterns use `*` and `?`. Rules are collected in the order
defaults → `permission` → agent → model → "always" approvals of the session, and the **last matching rule wins**.

| permission           | checked against                         | used by                 |
|----------------------|-----------------------------------------|-------------------------|
| `read`               | file path (relative and absolute)       | read                    |
| `edit`               | file path                               | write, edit             |
| `bash`               | each command of the command line        | bash                    |
| `glob` `grep` `list` | search directory                        | glob, grep, list        |
| `todo`               | —                                       | todowrite, todoread     |
| `external_directory` | absolute path outside the project root  | all file tools, bash    |
| `doom_loop`          | tool name                               | 3rd identical tool call |
| `<server>_<tool>`    | —                                       | that MCP tool           |

Defaults: everything `allow`, except `external_directory` and `doom_loop`, which `ask`.
`"permission": "allow"` lifts those too; `"permission": "ask"` makes everything ask.

- A tool whose permission is denied outright (e.g. `"edit": "deny"`) is not offered to the model at all.
- Command lines are split on `;`, `&&`, `||`, `|` and newlines (quote-aware); every part must be allowed,
  and one denied part denies the whole line. This is a pattern check, not a sandbox: it does not look inside
  `$(...)`, backticks or scripts. Use `"bash": "ask"` or `"deny"` when you need a hard guarantee.
- Paths are resolved through symlinks before the project-root check.
- "Allow always" lasts for the session and is shown under `/permissions`.

The built-in **plan** agent is `edit: deny`, `bash: ask`. Press `tab` to switch agents.

### MCP servers

Defined under `mcp` in the user-level config (same shape as opencode):

```jsonc
"mcp": {
  "files": {                                    // local: a subprocess speaking MCP on stdin/stdout
    "type": "local",
    "command": ["npx", "-y", "@modelcontextprotocol/server-filesystem", "."],
    "environment": { "TOKEN": "{env:MY_TOKEN}" },
    "timeoutSeconds": 60
  },
  "docs": {                                     // remote: Streamable HTTP
    "type": "remote",
    "url": "https://mcp.example.com/mcp",
    "headers": { "Authorization": "Bearer {env:DOCS_MCP_TOKEN}" },
    "tls": { "caFile": "~/certs/internal-ca.pem" },
    "enabled": true
  }
}
```

Servers are connected in the background at startup; `/mcp` (or `hermit mcp`) shows their state, errors and
tools, and `/reload` reconnects. A tool `search` of server `docs` is offered to the model as `docs_search`.

- **Protocol**: both the stateless 2026-07-28 revision (per-request `_meta`, `MCP-Protocol-Version` /
  `Mcp-Method` / `Mcp-Name` / `Mcp-Param-*` headers) and the older `initialize`-based revisions
  (2025-11-25 … 2024-11-05, with `Mcp-Session-Id` over HTTP). The era is detected with `server/discover`.
- **Permissions**: the permission name is the exposed tool name, so wildcards work per server:
  `"permission": { "docs_*": "ask", "files_write_file": "deny" }`. Like everything else they default to
  `allow`; a remote MCP server receives whatever arguments the model passes, so consider `ask` for those.
- Local servers run in the project directory with your environment plus `environment`; they are restarted
  once if they die, and stopped when hermit exits.
- Only tools are used. Not supported: resources, prompts, sampling / elicitation (a tool that asks for
  interactive input returns an error), OAuth sign-in flows (use a token in `headers`), and servers that only
  speak the deprecated HTTP+SSE transport.

`python3 scripts/mock_mcp_server.py --stdio` (or `--port 8090`, `--era legacy|modern`) is a tiny server for
trying this out.

### Rules for the model

`AGENTS.md` in the project root and `~/.config/hermit/AGENTS.md` are appended to the system prompt, as are the
files listed in `instructions`. `/init` asks the model to write one.

## Keys

| key                         | action                                         |
|-----------------------------|------------------------------------------------|
| `enter`                     | send (queues while the agent is working)       |
| `ctrl+j`, `alt+enter`       | newline (`shift+enter` where the terminal reports it) |
| `tab` / `shift+tab`         | next / previous agent                          |
| `esc` `esc`, `ctrl+c`       | interrupt the agent                            |
| `ctrl+c`                    | clear input; quit when empty and idle          |
| `ctrl+p`                    | command palette                                |
| `ctrl+x` then `n l m a t c d e h q` | new, sessions, models, agents, themes, compact, details, export, help, quit |
| `pgup` / `pgdn`, wheel      | scroll the conversation                        |
| `↑` / `↓`                   | prompt history (at first / last line)          |
| `@`                         | fuzzy file mention; the file is attached       |
| `/`                         | slash commands: `/new /sessions /models /agents /connect /permissions /mcp /themes /compact /details /thinking /export /init /reload /help /exit` |
| `ctrl+a e k u w`, `alt+b f d` | line editing                                 |

## Privacy and safety

- The only code that opens sockets is `src/net/transport.cpp`. It is used for the model endpoint you selected
  and for the remote MCP servers you configured, nothing else. Redirects are never followed.
  `HTTP(S)_PROXY` variables are ignored.
- TLS: certificates and host names are verified against the system store (TLS 1.2+); use `tls.caFile` for a
  private CA. `tls.verify: false` exists for lab setups and is off unless you set it.
- The `User-Agent` is the fixed string `hermit`. Requests contain your messages, the system prompt
  (working directory path, OS name, date, your AGENTS.md) and the tool schemas; nothing else.
- Sessions (`~/.local/share/hermit/sessions`, 0700/0600), saved endpoints and UI state stay on disk locally.
- Text from models, files and commands is stripped of terminal escape sequences before it is drawn.
- Files are written atomically (temp file + rename), commands run in their own process group with a timeout
  and bounded output, and are killed when you interrupt.

## Design

```
src/core         json, utf8 / glob / fs helpers, diff, process runner
src/net          Url, Transport (Strategy) + TransportFactory (Abstract Factory), HttpResponseParser
                 (state machine), HttpClient, SseParser
src/llm          LlmClient interface, OpenAiClient, StreamAccumulator
src/config       layered config loader
src/permission   Ruleset, PermissionService, PermissionPrompter (interface implemented by the UI)
src/tools        Tool (Command) + ToolRegistry; read, write, edit, bash, glob, grep, list, todo*
src/mcp          McpTransport (Strategy: stdio subprocess / Streamable HTTP), McpClient (dual-era protocol),
                 McpManager + McpTool (Adapter into the ToolRegistry)
src/session      Session, SessionStore (Repository)
src/agent        Agent loop, AgentListener (Observer)
src/app          Engine (Facade used by both the TUI and `hermit run`)
src/tui          Terminal (RAII), InputDecoder, Screen (double buffer, diffed output), PromptEditor,
                 Transcript, Dialog hierarchy, ThemeRegistry, App (Mediator; Command objects for actions)
tests            dependency-free test framework + unit tests with fake transports / LLM clients
```

The agent runs on a worker thread and reports through `AgentListener`; the UI thread owns all UI state and
receives events as closures through a queue plus a self-pipe. Network and tool code depend on interfaces, so
tests replace sockets and the model with scripted fakes.

## Not included (compared to opencode)

LSP, web fetch / search, sub-agents, undo/redo snapshots, session sharing, plugins, custom slash
commands, image attachments, syntax highlighting inside code blocks, and providers that are not
OpenAI-compatible. Inline `<think>` tags are shown as text; `reasoning_content` / `reasoning` deltas are shown
as thinking.
