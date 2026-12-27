# fly Configuration & Storage

All persistent user data lives under `~/.fly/`:

- `~/.fly/config.toml` — default provider/model, named `[providers.<name>]` profiles, `aux_*`, `theme`, `style`, `syntax_theme`, `daily_budget_usd`, `tool_mode`/`tool_allow`/`tool_deny`, `[mcp]`, `[web.search]`, `[web.fetch]`, and optional `[stdio_tools]`
- `~/.fly/fly.db` — SQLite database (WAL + FTS5) storing `sessions` (with pinned per-session `cwd`, `model_provider`, `model_id`, and `thinking_level`), `entries`, `entries_fts`, `blobs`, `project_trust`, `auth`, and `favorites`
- `~/.fly/last_export_dir` — remembered folder for `/export` (defaults to launch directory, then `$HOME`)
- `~/.fly/last_cwd` — remembered workspace folder when `fly.app` is launched from Finder (`cwd = "/"`)

## Example `~/.fly/config.toml`

```toml
default_provider = "anthropic"          # anthropic | openai-completions | openai-responses
default_model    = "claude-sonnet-4-5"
base_url         = ""                   # e.g. http://127.0.0.1:1235/v1 for LM Studio
thinking_level   = "medium"             # off | minimal | low | medium | high | xhigh | max
theme            = "system"             # system | dark | light
style            = "crisp"              # crisp (Linear/Raycast) | warm (Claude/Craft editorial)
syntax_theme     = "auto"               # auto | tokyo-night | github-dark | dracula | gruvbox-dark | catppuccin-mocha | github-light | solarized-light | catppuccin-latte | gruvbox-light
reduced_motion   = false                # disable pulsing animations
daily_budget_usd = 0.0                  # optional soft warning threshold in /stats (>0 enables)
tool_mode        = "auto"               # auto | ask | readonly
tool_allow       = ""                   # optional CSV globs (e.g. "bash:git status,web_*")
tool_deny        = ""                   # optional CSV globs always blocked (e.g. "bash:rm -rf")
# Optional fast/cheap auxiliary model for auto session titling & /compact
# aux_provider   = "openai-completions"
# aux_model      = "gpt-4o-mini"
# aux_base_url   = ""

# Optional named provider profiles (add/switch/delete in /config or /provider <name>; keys live in SQLite auth)
# active_profile = "openrouter"
# [providers.openrouter]
# api       = "openai-completions"
# base_url  = "https://openrouter.ai/api/v1"
# model     = "openai/gpt-4o-mini"
# aux_model = "openai/gpt-4o-mini"   # optional per-profile fast model for auto-title & /compact
#
# [providers.ollama]
# api      = "openai-completions"
# base_url = "http://127.0.0.1:11434/v1"
# model    = "llama3.2"

# Optional MCP servers (JSON-RPC 2.0 over stdio; prefix optional "alias=command", editable in /config)
# [mcp]
# commands = ["demo=python3 my_mcp_server.py"]

# Optional web search backend (used by built-in web_search tool)
[web.search]
provider      = "brave"                 # brave | tavily | exa | searxng | duckduckgo | custom
url           = ""                      # required for searxng or custom
method        = "GET"                   # GET | POST (for custom)
auth_header   = "Authorization"
auth_prefix   = "Bearer "
api_key_env   = "MY_SEARCH_KEY"
body_template = "{\"q\":\"{{query}}\",\"limit\":{{max_results}}}"

# Optional web fetch backend (used by built-in web_fetch tool)
[web.fetch]
provider    = "direct"                  # direct | jina | firecrawl | custom
url         = ""                        # required for custom (supports {{url}})
auth_header = "Authorization"
auth_prefix = "Bearer "
api_key_env = "MY_FETCH_KEY"

# Optional runtime escape-hatch subprocess tools (JSONL over stdio)
[stdio_tools]
commands = []
```

## Built-in Tools

- `read`, `bash`, `edit`, `write` — core local coding tools
- `web_search` — pluggable search (`brave`, `tavily`, `exa`, `searxng`, `custom`, or zero-key `duckduckgo` fallback)
- `web_fetch` — direct Mbed TLS fetch with HTML-to-text stripping, or `jina` / `firecrawl` / `custom`
- `fly_docs` — searches and reads the documentation embedded directly inside the `fly` binary (`list` | `search` | `read`)
- `render_widget` (GUI only) — renders safe declarative `fly-ui` interactive widgets inline
- `render_chart` (GUI only) — renders native GPU charts (`bar`, `line`, `scatter`, `sparkline`, `flamegraph`) inline with HarfBuzz/Indic labels and hover tooltips (also parsed from ```` ```fly-chart ```` fences and exported as vector SVG in `/export html`)

## API Key Resolution

For LLM providers, keys resolve in order:
1. `--api-key` CLI override
2. SQLite `auth` table keyed by active profile name (editable from `/config` in the GUI)
3. Provider environment variable (`ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, etc.)

For `web_search` / `web_fetch`, keys resolve in order:
1. Inline TOML `api_key`
2. Configured `api_key_env` or provider default (`BRAVE_API_KEY`, `TAVILY_API_KEY`, `EXA_API_KEY`, `JINA_API_KEY`, `FIRECRAWL_API_KEY`)
3. SQLite `auth` table (`brave`, `tavily`, `exa`, `jina`, `firecrawl`, `web_search`, `web_fetch`)
