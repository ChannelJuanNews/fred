# Fred

The main agent on this Mac. Fred takes jobs, runs them with whichever AI you choose, remembers things between them, and starts some himself on a schedule.

![C++20](https://img.shields.io/badge/C%2B%2B-20-blue) ![macOS](https://img.shields.io/badge/platform-macOS-lightgrey)

- **Any AI:** Claude Code, Codex, Gemini CLI, OpenCode, or any command-line program. Choose per job, and switch partway through without losing the history.
- **Memory and routines:** he saves facts that later jobs need, and runs jobs on a schedule.
- **Looks after the Mac:** he checks disk, memory and updates, and fixes what he can. Anything that needs root shows you the command in a macOS password box first.
- **One on every Mac:** your Freds find each other on your network, hand each other work and send files. Use any of them from one window.
- **Reachable:** his own window, by voice or typing, plus iMessage, the command line, and MCP for other Claude Code sessions.

## Set up

You need macOS, Apple's command line tools (`xcode-select --install`), and at least one AI from the table below.

```sh
cp config.example.json config.json
make install
bin/fred install     # starts him at login and puts `fred` on your PATH
fred open            # opens his window, also in ~/Applications
```

If macOS asks whether `fred` may use a folder, click **Allow**. He waits until you do, and it can ask again after each update.

## Use

```sh
fred ask "Tidy up the build scripts" ~/code/app         # hand him a job
fred ask "Review the tests" ~/code/app codex            # with a particular AI
fred routine add "0 9 * * mon-fri" "Summarise new logs" # every weekday at 9:00
fred status                                             # recent jobs
fred memory                                             # what he remembers
fred phone +15555550100                                 # text with him over iMessage
fred connect                                            # let Claude Code sessions give him jobs
```

Or use the window: chats and jobs are on the left, and the open one fills the middle. **Run as a job** lets you pick the folder Fred works in. Right-click a chat or job, or use its ⋯ button, to delete it.

`fred help` lists every command.

## More than one Mac

Set Fred up on each Mac, then join them once. In the window, open the menu at the top left and choose **Add another Mac**, or:

```sh
fred network add                    # on one Mac: shows a code
fred network join K7QF-2M9X-WD4T    # on the other
fred network send "MacBook Air" notes.pdf
```

Both Macs need to be on the same local network, or the same Tailscale network. Across Tailscale, add the first Mac's address after the code. A third Mac can join through either one, and they introduce each other.

After that, just ask: "have the MacBook Air check its backups". Files arrive in `data/inbox/` on the other Mac. If macOS asks whether `fred` may find devices on your network, click **Allow**.

## AIs

| Name | Runs | Sign in |
| --- | --- | --- |
| `claude` (default) | Claude Code | run `claude` once |
| `codex` | OpenAI Codex | `codex login` |
| `gemini` | Gemini CLI | `fred key GEMINI_API_KEY` |
| `opencode` | OpenCode, for most other models | `opencode auth login` |

`fred engines` shows which are installed and how to get the rest. `fred use NAME` changes the default.

Any other program that reads a prompt on its input and prints an answer can be added in `config.json`:

```json
"engines": { "local": { "command": ["/path/to/program"], "args": [] } }
```

## Configure

Settings live in `config.json`. Restart Fred after changing it. The main ones:

| Setting | Meaning |
| --- | --- |
| `owner_email` | the only address Fred may email; empty means he cannot send email |
| `allowed_roots`, `blocked_roots` | folders jobs may and may not start in |
| `max_parallel`, `timeout_minutes` | how many jobs run at once, and for how long |
| `max_budget_usd` | the most one Claude run may cost |
| `routine_budget_usd`, `routine_daily_budget_usd` | the same for routines, per run and per day |

`PERSONA.md` holds his standing instructions and is read afresh for every job.

## Safety

- The window and command line only work on this Mac. Nothing listens to the network until you add or join another Mac.
- Freds talk on port 4749, encrypted and authenticated with a key each keeps to itself. Codes work once and expire after ten minutes.
- Every Mac on your network of Freds can give the others jobs, so only join your own. `fred network remove NAME` shuts one out everywhere.
- Root commands run only after you type your password, one command at a time. Fred never sees the password.
- Every AI except Claude runs in a macOS sandbox. It can write in the job's folder, but not change Fred or start programs outside the sandbox.
- Claude runs in Claude Code's `auto` permission mode, without that sandbox.
- Email and calendar invitations go to the owner only. Gmail, Calendar and Drive work only with Claude.
- Deleting a chat or job erases its messages, Fred's temporary files and the AI tool's own record of it on this Mac. Files in your folders are never touched, and a temporary folder with pictures, documents, videos or a repository in it goes to the Trash instead. What the AI company keeps on its servers follows its own policy.
- Texting uses a separate helper, so Full Disk Access is never given to Fred's jobs.

## Develop

```sh
make test       # uses throwaway copies and a fake AI, so it costs nothing
make install && bin/fred install
```

| Path | What it is |
| --- | --- |
| `src/fred.cpp` | jobs, routines and conversation |
| `src/forget.cpp` | deleting what the AI tools keep about a job |
| `src/engine.cpp` | one adapter per AI, and the sandbox |
| `src/server.cpp`, `src/mcp.cpp` | the local API and the tools offered to AIs |
| `src/net.cpp` | the network of Freds: finding, joining, encryption, files |
| `src/texts.cpp` | the iMessage helper |
| `src/mac.cpp` | the health check for this Mac |
| `app/` | the Mac app: a window with speech recognition |
| `public/index.html` | what the window shows |
| `public/fred.js` | Fred himself, drawn live on the graphics chip |
| `data/` | jobs, memories and routines (not in Git) |

Uses [nlohmann/json](https://github.com/nlohmann/json), [cpp-httplib](https://github.com/yhirose/cpp-httplib) and [Monocypher](https://monocypher.org), all included in `third_party/`.
