#!/bin/sh
# PreToolUse hook: refuse Bash commands that would put Snitt windows on the
# user's screen, take focus, or touch their running Snitt. Only commands in
# command position match, so reading or grepping these scripts still works.
cmd="$(jq -r '.tool_input.command // empty')"
S='(^|[;&|(]|&&|\|\|)[[:space:]]*'
if printf '%s\n' "$cmd" | grep -Eq \
    -e "${S}(sh[[:space:]]+)?(\./)?([^[:space:]]*/)?bin/(run|restart|install|uninstall)([[:space:]]|$)" \
    -e "${S}open[[:space:]][^;&|]*Snitt\.app" \
    -e "${S}[^[:space:]]*Snitt\.app/Contents/MacOS/snitt" \
    -e "${S}(export[[:space:]]+)?SNITT_INTERACTIVE_TESTS=" \
    -e "${S}[^[:space:]]*(recording_marker|recording_startup_benchmark)([[:space:]]|$)"; then
    echo "Blocked: this would pop up Snitt windows or affect the user's running Snitt. Use bin/test [suite [testfunction...]] for tests and bin/agent (start/open/screenshot/quit) to see the app headlessly. See AGENTS.md." >&2
    exit 2
fi
exit 0
