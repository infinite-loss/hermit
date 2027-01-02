# hermit

A private coding agent for the terminal, in the spirit of opencode, written in C++20.

- Talks **only** to the OpenAI-compatible endpoints you configure (`http://` or `https://`, API key optional).
- No telemetry, no update checks, no model catalogue downloads, no sharing, no web tools.
- MCP servers, local (stdio) and remote (Streamable HTTP), for the tools you choose to add.
- opencode-style TUI: streaming markdown, tool calls with diffs, agents (build / plan), command palette,
  model / session / theme pickers, `@file` mentions, inline permission prompts.
- Rule-based permissions (`allow` / `ask` / `deny`) globally, per agent and **per model**. Permissive by default.
- Optional **sandbox**: model-run commands execute in a container with only the project mounted and no network.
- **Remote control**: `hermit remote` serves the same agent as a web page on your network, with artifacts and
  images the model can show you.
- **orchestrate** agent: plan → implement → verify → review per step, enforced by hermit rather than the model,
  for getting reliable results out of smaller local models.
- One third-party dependency: system OpenSSL (for `https://`). JSON, HTTP, SSE and the TUI are implemented here.

## Build

Requires Linux (on Windows, use WSL2), a C++20 compiler (GCC 11+ / Clang 14+), CMake 3.16+ and OpenSSL headers (`libssl-dev`).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure     # unit tests (HERMIT_TEST_DOCKER=1 adds container tests)
./build/hermit
```

`-DHERMIT_SANITIZE=ON` builds with AddressSanitizer + UBSan.

## Quick start

Start `hermit` in a project directory and type `/connect`: enter the base URL
(e.g. `http://localhost:11434/v1` for Ollama, `http://localhost:8080/v1` for llama.cpp),
an optional API key and a name. Then pick a model with `/models`.

No model at hand? `python3 scripts/mock_openai_server.py` starts a scripted fake endpoint on
`http://127.0.0.1:8089/v1` (prompts containing "bash", "write", "edit", "outside", "slow", "long" or "artifact" trigger
tool calls).

```sh
hermit                        # terminal UI
hermit -c                     # continue the latest session of this directory
hermit --incognito            # a session that is not saved (also for run and remote; in the UIs: /incognito)
hermit run "explain main.cpp" # one prompt, no UI; answer on stdout, tool log on stderr
hermit run --yes "..."        # ...and approve anything that would ask
hermit remote                 # web UI on port 9500 instead of the terminal UI (see "Remote control")
hermit models                 # list models of all endpoints
hermit mcp                    # connect the MCP servers and list their tools
hermit sandbox build          # build the default sandbox image
hermit run --sandbox --agent orchestrate "add X with tests"
```

## Configuration

JSON with comments. Layers, later wins:

1. built-in defaults
2. endpoints added with `/connect` (`~/.local/share/hermit/providers.json`, mode 0600)
3. `~/.config/hermit/hermit.json` (or the file named by `$HERMIT_CONFIG`)
4. `./hermit.json` in the project

A project file may change models, agents, permissions and theme, but its `provider`, `mcp` and `remote` sections
are **ignored** (with a warning): a cloned repository must not be able to redirect your prompts or keys, start
programs, make hermit contact other servers, or open the web interface to everyone.

```jsonc
{
  "model": "local/qwen2.5-coder:14b",          // provider/model
  "theme": "hermit",                            // hermit, tokyonight, gruvbox, catppuccin, nord, paper
  "mouse": true,                                // wheel scrolling (hold shift to select text)
  "remote": { "port": 9500 },                   // web UI, see "Remote control" (user config only)
  "maxSteps": 500,                              // tool round-trips per prompt
  "compaction": { "auto": true, "threshold": 0.8 }, // summarise old history at 80% of contextWindow (see "Long runs")
  "instructions": ["docs/CONVENTIONS.md"],      // extra rule files, in addition to AGENTS.md

  "provider": {
    "local": {
      "name": "Ollama",
      "baseUrl": "http://localhost:11434/v1",
      "models": {
        "qwen2.5-coder:14b": {
          "name": "Qwen Coder 14b",
          "contextWindow": 32768,               // context % in the header, and when to compact
          "vision": true,                       // the model accepts images (default false)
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
      "reasoningField": "reasoning_content",    // field that sends earlier reasoning back ("" = don't)
      "maxImages": 8,                           // images per request; older ones become a note (0 = no limit)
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
| `read`               | file path (relative and absolute)       | read, artifact (files it shows) |
| `edit`               | file path                               | write, edit             |
| `bash`               | each command of the command line        | bash (bash_output and bash_stop are offered with it) |
| `glob` `grep` `list` | search directory                        | glob, grep, list        |
| `todo`               | —                                       | todowrite, todoread     |
| `task`               | —                                       | task (sub-agents)       |
| `artifact`           | —                                       | artifact (web interface only) |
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

### Sandbox

```jsonc
"sandbox": {
  "enabled": true,                     // or just  "sandbox": true
  "runtime": "docker",                 // or "podman"
  "image": "hermit-sandbox:latest",    // default; built by `hermit sandbox build`
  "network": false,                    // default: --network none
  "env": { "PYTHONDONTWRITEBYTECODE": "1" },
  "extraArgs": ["--memory", "16g"]     // appended to `docker run`
}
```

hermit keeps running on the host (so it can always reach the model endpoint); only the commands the model runs
move into the container. On the first `bash` call hermit starts one long-lived container for the process and
`docker exec`s each command in it:

- the project directory is mounted at the **same absolute path**, read-write; nothing else of the host is visible;
- it runs as **your uid/gid** (files it creates are yours), with `--cap-drop ALL`, `no-new-privileges`,
  `--pids-limit 4096` and, unless `network` is true, `--network none`;
- timeouts and interrupts kill the command's processes **inside** the container (including background children);
- the container is removed when hermit exits (`docker rm -f $(docker ps -q --filter label=org.hermit.sandbox=1)`
  cleans up after a crash);
- the model is told in its system prompt that commands run in a container without network, so it does not
  waste steps on downloads;
- the file tools (read / write / edit / ...) run in hermit and are limited to the project: in sandbox mode
  `external_directory` defaults to `deny` (your `permission` config can still override it).

`--sandbox` / `--no-sandbox` and `--network` / `--no-network` override the config for one invocation; the TUI
header shows `⬡ sandbox` while it is active. A project `hermit.json` may turn the sandbox **on** and choose its
image, but cannot turn it off, enable the network or add runtime arguments.

**The default image** (`sandbox/Dockerfile`, embedded in the binary; `hermit sandbox dockerfile` prints it) is
Debian trixie with gcc/g++, make, cmake, ninja, git, gdb, valgrind and curl; C++ libraries from vcpkg in classic
mode (eigen3, spdlog, cxxopts, libuv, curl, openssl, cpp-httplib, yaml-cpp, nlohmann-json; use
`-DCMAKE_TOOLCHAIN_FILE=$CMAKE_TOOLCHAIN_FILE`); and numpy, scipy and pillow in a venv at `/opt/venv`, first on
`PATH`. Build it once with `hermit sandbox build` (network is used for the build only). `hermit sandbox shell`
opens an interactive shell in a container configured exactly like the agent's.

### Long runs

**Background commands.** `bash` waits for its command and gives up after ten minutes at most, which does not
suit a dev server, a file watcher or a long build. For those the model sets `"background": true`: the call
returns at once with an id (`bg1`), the command keeps running, and the model reads what it printed with
`bash_output` (optionally waiting for it to end) and ends it with `bash_stop`.

- A command the model is waiting for in the foreground moves to the background when you *send a message now*
  (see "Keys"): the call returns with the output so far and the id, the command keeps running, and the model
  reads your message next. A `bash_output` that is waiting returns early the same way. Tool calls of the same
  response that had not started are not run (they were written as if the command had finished); the model is
  told and can make them again.
- A command that fails right away (a typo, a port in use) is reported as an ordinary failed command.
- If one ends while the model is not looking, or you stop it, the model is told with its next request.
- `/jobs` (`ctrl+x j`, or the `◌ 1 in background` chip in the web interface) lists them; `enter` stops one,
  with everything it started.
- They go through the same `bash` permission rules, run in the sandbox when it is on, and belong to the
  session: they are stopped when you open another session, and when hermit exits (so after `hermit run`).
  At most 8 run at a time; the last megabyte of output of each is kept.

**Automatic compaction.** When a response brings the conversation to 80% of the model's `contextWindow`, hermit
has the model summarise the older part of the history and the run goes on from the summary plus its most
recent steps, which stay as they are. Without a `contextWindow` in the config there is nothing to measure
against; hermit then compacts once when the endpoint refuses a request as too long, and asks again.
`"compaction": { "auto": false }` turns it off, `"threshold"` moves the point. `/compact` still does it by
hand between runs. The sub-agents of the `task` tool compact their own history the same way; the roles of the
orchestrate agent do not.

### Remote control

```sh
hermit remote                           # serve the web UI on 0.0.0.0:9500 for the current project
hermit remote -c --sandbox              # the usual options work: -c, -s, -m, --agent, -C, --sandbox, --network
hermit remote --bind 127.0.0.1 --port 9600
```

Instead of the terminal UI, hermit starts a small web server and prints the addresses to open:

```
hermit 0.1.0 · remote control for ~/src/project
  http://192.168.0.20:9500/?token=3f6c…
  http://127.0.0.1:9500/?token=3f6c…
```

Open one in a browser, on this machine or another one on your network (a phone works). The page is the
terminal UI rebuilt for the web: streaming markdown with highlighted code, activity folded into one line per turn,
diffs, the todo list, inline permission prompts (`y` / `a` / `n`), sessions in a sidebar, the same slash commands,
`@file` mentions, `tab` to switch agents, `esc esc` to interrupt, messages to the agent while it works, and the
six themes. `ctrl+k` opens the command palette. Every browser that is connected sees and drives the same
session, so you can start something at your desk and approve its commands from the sofa. hermit keeps running
when the page is closed; `ctrl+c` in the terminal stops it.

**Artifacts.** In this mode the model gets one more tool, `artifact`, to show you things instead of describing
them: an image, a web page, a markdown document, an SVG or a source file, either from a file in the project
(`path`) or written on the spot (`content` + `type`). Artifacts open in a panel next to the conversation, keep
their **versions** (the model replaces one by passing its `id`), and can be copied, downloaded or opened in a tab
of their own. They are snapshots stored with the session (`~/.local/share/hermit/artifacts/<session>/`, mode
0600) and removed when you delete the session. `"permission": { "artifact": "deny" }` takes the tool away.

**Images.** Ask for a picture and you get one: a plot or render the model wrote to a file arrives as an image
artifact, markdown images that point to project files (`![plot](out/plot.png)`) are shown inline, and images the
model looked at with `read` appear as thumbnails. In the other direction, paste, drop or attach images to your
prompt (for models marked `"vision": true`).

**With the sandbox** nothing changes for you: hermit and its web server run on the host, the model's commands in
the container. Because the project directory is the one place both sides share, a file can only be shown if it
lies in the project; the model is told so when it tries `/tmp`.

```jsonc
"remote": {
  "bind": "0.0.0.0",                   // "127.0.0.1" to stay on this machine
  "port": 9500,
  "auth": true,                        // false (or --no-auth): no token at all
  "token": "{env:HERMIT_TOKEN}",       // default: generated once, kept in ~/.local/share/hermit/remote-token
  "allowedHosts": ["box.lan"]          // only with auth off: DNS names the page may be opened under
}
```

What you should know before opening it to a network:

- Whoever can use the page can make the agent read and write files and run commands **as you**. That is why
  every request needs the **access token**. The address hermit prints carries it once; the browser then keeps it
  in an `HttpOnly`, `SameSite=Strict` cookie and the token disappears from the address bar. `/logout` forgets it.
- It is **plain HTTP**. On a network you do not control, bind to `127.0.0.1` and reach it through an SSH tunnel
  (`ssh -L 9500:127.0.0.1:9500 host`) or put a TLS reverse proxy in front.
- `--no-auth` is for a trusted network or a tunnel. hermit then only answers requests addressed to an IP
  address, `localhost`, this machine's host name or a name in `allowedHosts`, so that a web site cannot reach it
  through a DNS name of its own (DNS rebinding). Requests from pages of other sites are refused either way.
- Artifact pages are whatever the model wrote, so they are displayed in a sandboxed frame with an origin of their
  own and **no network access**: scripts run, but they cannot call hermit, read the token or load anything from
  the internet (images of the project that a page references are embedded when it is published). The page
  itself loads nothing from other servers either: no fonts, no CDNs, and images on the web that a reply
  mentions are shown as links.

**Notifications.** `/notify` in the page turns them on for that browser: when a run ends or waits for your
approval while the page is in the background, you get a system notification. Browsers only allow those on
`https://` and on `localhost`, so with the plain `http://` address of another machine you get a short sound
instead; through an SSH tunnel (`ssh -L 9500:127.0.0.1:9500 host`, then `http://localhost:9500`) the real ones
work. Either way the browser has to be running with the page open: a phone that has put the tab to sleep is
not reached, since that would take a push service, and hermit talks to no server but yours.

### The orchestrate agent

Small models do noticeably better with narrow jobs, short contexts and an external check of their work, but
asking them to delegate or self-review is unreliable. The `orchestrate` agent (`tab` to select it, or
`--agent orchestrate`) moves that structure into hermit:

1. **Plan** — a planner with read-only tools explores the repository and calls `submit_plan` with 1–6 steps
   (goal, files, acceptance criteria) and a build/test command. hermit validates the plan and sends errors back.
   Questions that need no change get an `answer` instead of steps.
2. **Implement** — each step goes to a fresh implementer that sees only the request, the plan outline (with
   summaries of finished steps) and its own step.
3. **Verify** — hermit runs the verification command itself (through the `bash` permission rules and the
   sandbox). A baseline run before any change decides whether it is a hard gate: if the project already fails,
   the result is information for the reviewer, not a reason to reject.
4. **Review** — a fresh reviewer with read-only tools gets the step's diff, the acceptance criteria and the
   verification result and calls `submit_review`. It may only reject for a *blocking* defect with concrete
   evidence (location + failing input/scenario); style, extra tests and hypotheticals are *nits*, which are
   reported but never cause a retry. An inconsistent verdict (reject without evidence) is sent back to it. A
   reviewer that never decides does not block the step.
5. **Revise / roll back** — failures go back to the same implementer with the evidence (`maxRevisions`); after
   that hermit restores the step's snapshot and starts a fresh implementer, told what went wrong
   (`maxAttempts`). A step that still fails is rolled back, its last attempt saved as a patch under
   `.git/hermit/`, and the run stops with the finished steps kept.

Snapshots are git tree objects written through a private index file: nothing is committed and your index,
branch and stash are untouched. Ignored files (and `__pycache__`/`*.pyc`) are not part of snapshots and are never
touched by a rollback. The agent therefore needs a git repository.

```jsonc
"orchestrate": {
  "verify": "cmake --build build && ctest --test-dir build",   // default: the planner proposes one
  "review": true,
  "maxAttempts": 2,
  "maxRevisions": 2,
  "verifyTimeoutSeconds": 900,
  "maxPlanSteps": 6
}
```

### Measuring it: the eval

`scripts/eval/` holds coding tasks (Python and C++: bug fixes, new features, multi-file API changes, CMake
wiring, and procedural 3D meshes the model has to render and look at: `mesh_bicycle`, `mesh_tree`), each a starting repository, a prompt, **hidden** checks the agent never sees and a reference solution.

```sh
python3 scripts/eval/run_eval.py --validate          # every check fails before and passes with the solution
python3 scripts/eval/run_eval.py --modes build,orchestrate,orchestrate-noreview --reps 3 --jobs 8
```

A run that exceeds `--timeout` (default 600 s) is interrupted and whatever it wrote so far is checked.
Every run gets a fresh git repository, isolated config and data directories, and runs with the sandbox on;
the hidden checks run offline in the sandbox image too. Results go to `results.jsonl` with the orchestrator's
per-step outcomes (approved / rejected / verify_failed / ...), and a pass-rate table is printed at the end. Add a
task by creating `scripts/eval/tasks/<id>/{task.json,repo/,hidden/,solution/}`.

### Images

Mark a model with `"vision": true` (under `provider.<id>.models.<model>`) and hermit sends it images:

- `@screenshot.png` in a prompt attaches the image (PNG, JPEG, GIF, WebP; up to 20 MB), in the TUI, the web
  interface and with `hermit run`; the web interface also takes pasted and dropped images;
- the `read` tool returns image files as images, so the model can look at screenshots, plots and diagrams in
  the project on its own;
- images returned by MCP tools are passed on.

Images are sent as `image_url` data URLs. Because the OpenAI API only allows text in tool results, images from
tools are sent in a user message right after the tool results. Models without `"vision": true` never receive
images: mentions of image files are skipped and `read` explains that the model is not configured for them.
Images stay in the session history and are re-sent with every request, but only the newest `maxImages` of them
(provider setting, default 8, the usual endpoint limit): older ones are replaced by a note that tells the model
to read the file again if it still needs it.

### Sub-agents

The `task` tool lets the model hand a self-contained job (a search through the codebase, an investigation, an
independent change) to a sub-agent. The sub-agent starts with an empty conversation, gets only the prompt the
model wrote for it, works with the same model, tools and permissions, and returns its final message as the tool
result, so its file reads and command output stay out of the main context. Its tool calls are shown as they
happen; its conversation is not saved.

Sub-agents run one at a time and cannot launch sub-agents themselves. The roles of the orchestrate agent do not
get the tool. Turn it off with `"permission": { "task": "deny" }`, or make it ask with `"task": "ask"`.

### Rules for the model

`AGENTS.md` in the project root and `~/.config/hermit/AGENTS.md` are appended to the system prompt, as are the
files listed in `instructions`. `/init` asks the model to write one.

## Keys

| key                         | action                                         |
|-----------------------------|------------------------------------------------|
| `enter`                     | send (while the agent works: it reads the message after its current step) |
| `enter` on the empty prompt | send what is queued now: a command the model waits for moves to the background |
| `ctrl+j`, `alt+enter`       | newline (`shift+enter` where the terminal reports it) |
| `tab` / `shift+tab`         | next / previous agent                          |
| `esc` `esc`, `ctrl+c`       | interrupt the agent                            |
| `ctrl+c`                    | clear input; quit when empty and idle          |
| `ctrl+p`                    | command palette                                |
| `ctrl+x` then `n l m a t c d i e j h q` | new, sessions, models, agents, themes, compact, details, incognito, export, jobs, help, quit |
| `pgup` / `pgdn`, wheel      | scroll the conversation                        |
| `↑` / `↓`                   | prompt history (at first / last line)          |
| `@`                         | fuzzy file mention; the file is attached       |
| `/`                         | slash commands: `/new` (`/clear`) `/sessions /models /agents /connect /permissions /mcp /jobs /themes /compact /details /thinking /incognito /export /init /reload /help /exit` (`/quit`, `/q`) |
| `ctrl+a e k u w`, `alt+b f d` | line editing                                 |

A message you send while the agent is working does not wait for the run to end and does not interrupt it: it
is queued, and the model gets it with its next request, i.e. as soon as the tool call or response it is busy
with is done. (During a sub-agent's work that is when the `task` call returns; the orchestrate agent takes it
after its run.) Interrupting drops what is still queued.

A queued message waits for a running command, which is right for a follow-up ("then commit it") and wrong
when the command is what you want to talk about ("stop, wrong directory"). For that, press `enter` again on the
empty prompt (web interface: `send now` next to the queued message, or `ctrl+enter` to send a message that way
directly): the command moves to the background as `bg1` and keeps running, and the model reads your message
with its next request. It is told that the command has not finished; whether it waits for it, stops it or
leaves it is up to what you wrote. See "Long runs".

By default the model's thinking and tool calls between two messages are folded into one summary line
(`▸ Thought, read 3 files, edited app.cpp, ran 2 commands`), so the conversation reads as what the model
tells you. `/details` (`ctrl+x d`) cycles: summaries → thinking and tool calls → full tool output.
`/thinking` hides the reasoning in the expanded views. The choice is remembered.

## Privacy and safety

- The only code that opens outgoing connections is `src/net/transport.cpp`. It is used for the model endpoint
  you selected and for the remote MCP servers you configured, nothing else. Redirects are never followed.
  `HTTP(S)_PROXY` variables are ignored.
- hermit listens on a port only while `hermit remote` runs (`src/net/server.cpp`), and then only for its own web
  interface, behind an access token. See "Remote control".
- TLS: certificates and host names are verified against the system store (TLS 1.2+); use `tls.caFile` for a
  private CA. `tls.verify: false` exists for lab setups and is off unless you set it.
- The `User-Agent` is the fixed string `hermit`. Requests contain your messages, the system prompt
  (working directory path, OS name, date, your AGENTS.md) and the tool schemas; nothing else.
- Saved endpoints and UI state stay on disk locally.
- Sessions are stored as plaintext JSON (not encrypted) in `~/.local/share/hermit/sessions/` or
  `$XDG_DATA_HOME/hermit/sessions/`. The directory and files use modes `0700`/`0600`, but they can contain
  prompts, responses, tool output, and images; protect sensitive conversations accordingly, including backups.
  The same goes for the artifacts of the web interface in `artifacts/` next to it.
- **Incognito.** `/incognito` (`ctrl+x i`, `--incognito` on the command line) keeps the session off the disk:
  no session file, no artifacts, and the prompts you type do not enter the saved prompt history. It is a
  property of the session, and the disk always matches it: switching it on in the middle of a session *removes*
  what was saved of that session so far (it stays open in memory), switching it off saves all of it. The mode
  stays on for new sessions and ends when you open a saved one; an incognito session is gone when you leave it.
  What it does not cover: the files the model writes in your project and the commands it runs, `/export`, the
  patch of a failed orchestrate step in `.git/hermit/`, and whatever the model endpoint logs on its side.
- Text from models, files and commands is stripped of terminal escape sequences before it is drawn. The web
  interface inserts it as text, never as HTML, under a content security policy without inline scripts.
- Files are written atomically (temp file + rename), commands run in their own process group with a timeout
  and bounded output, and are killed when you interrupt.

## Design

```
src/core         json, utf8 / glob / fs helpers, diff, process runner
src/net          Url, Transport (Strategy) + TransportFactory (Abstract Factory), HttpResponseParser
                 (state machine), HttpClient, SseParser; HttpServer + HttpRequestParser for remote control
src/llm          LlmClient interface, OpenAiClient, StreamAccumulator
src/config       layered config loader
src/permission   Ruleset, PermissionService, PermissionPrompter (interface implemented by the UI)
src/tools        Tool (Command) + ToolRegistry; read, write, edit, bash, glob, grep, list, todo*, task;
                 BackgroundJobs (commands the model leaves running)
src/mcp          McpTransport (Strategy: stdio subprocess / Streamable HTTP), McpClient (dual-era protocol),
                 McpManager + McpTool (Adapter into the ToolRegistry)
src/session      Session, SessionStore (Repository)
src/sandbox      CommandRunner (Strategy): HostRunner, ContainerSandbox (docker/podman exec into one container)
src/orchestrate  GitSnapshots (invisible tree checkpoints), Orchestrator (plan / implement / verify / review)
src/agent        Agent loop, AgentListener (Observer); compaction of the history
src/app          Engine (Facade used by the TUI, the web interface and `hermit run`)
src/remote       RemoteApp (the web interface's server side: state, event stream, JSON API), ArtifactStore and
                 the artifact tool; src/remote/web is the page (plain HTML/CSS/JS, embedded in the binary)
src/tui          Terminal (RAII), InputDecoder, Screen (double buffer, diffed output), PromptEditor,
                 Transcript, Dialog hierarchy, ThemeRegistry, App (Mediator; Command objects for actions)
tests            dependency-free test framework + unit tests with fake transports / LLM clients
```

The agent runs on a worker thread and reports through `AgentListener`; the UI thread owns all UI state and
receives events as closures through a queue plus a self-pipe. Network and tool code depend on interfaces, so
tests replace sockets and the model with scripted fakes. The web interface is another `AgentListener`: it keeps
the conversation as a list of items, sends every browser a snapshot when it connects and changes as server-sent
events afterwards, and takes commands as small JSON requests.

## Not included (compared to opencode)

LSP, web fetch / search, nested or parallel sub-agents, undo/redo snapshots, session sharing, plugins, custom slash
commands, and providers that are not OpenAI-compatible. Pasting images from the clipboard and syntax highlighting
inside code blocks exist in the web interface only. Inline `<think>` tags are shown as text; `reasoning_content` / `reasoning` deltas are shown
as thinking.
