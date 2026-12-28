#!/bin/sh
set -eu

FLY_BIN="${1:-build/fly}"
GEN_BIN="${2:-build/gen_manifest}"
BUILD_DIR="${3:-build}"
MOD_COUNT="$(grep -c '^[a-z]' fly.modules)"

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "[M0] 1. --version"
"$FLY_BIN" --version | grep -q "^fly 0.1.0$"

echo "[M0] 2. --list-modules (text & json)"
MODS_TXT="$("$FLY_BIN" --list-modules)"
printf '%s\n' "$MODS_TXT" | grep -q "read"
printf '%s\n' "$MODS_TXT" | grep -q "bash"
printf '%s\n' "$MODS_TXT" | grep -q "edit"
printf '%s\n' "$MODS_TXT" | grep -q "write"
printf '%s\n' "$MODS_TXT" | grep -q "anthropic-messages"
printf '%s\n' "$MODS_TXT" | grep -q "openai-completions"
printf '%s\n' "$MODS_TXT" | grep -q "openai-responses"
printf '%s\n' "$MODS_TXT" | grep -q "stdio-tools"

MODS_JSON="$("$FLY_BIN" --list-modules --json)"
printf '%s\n' "$MODS_JSON" | grep -q '"abi_version":1'
printf '%s\n' "$MODS_JSON" | grep -q '"manifest_sha256":"[0-9a-f]\{64\}"'

echo "[M0] 3. --build-info (text & json)"
INFO_TXT="$("$FLY_BIN" --build-info)"
printf '%s\n' "$INFO_TXT" | grep -q "compiler:"
printf '%s\n' "$INFO_TXT" | grep -q "module_count:    $MOD_COUNT\$"

INFO_JSON="$("$FLY_BIN" --build-info --json)"
printf '%s\n' "$INFO_JSON" | grep -q "\"module_count\":$MOD_COUNT,"

echo "[M0] 4. gen_manifest rejects duplicate symbols & missing files"
cat > "$TMP_DIR/dup.modules" <<'EOF'
tool_read src/modules/tools/read.c
tool_read src/modules/tools/bash.c
EOF
if "$GEN_BIN" --source-root "$PWD" --manifest "$TMP_DIR/dup.modules" --out-dir "$TMP_DIR/out1" --compiler clang --flags -std=c23 --target test >/dev/null 2>&1; then
    echo "FAIL: duplicate symbol should have failed" >&2
    exit 1
fi

cat > "$TMP_DIR/missing.modules" <<'EOF'
tool_missing src/modules/tools/does_not_exist.c
EOF
if "$GEN_BIN" --source-root "$PWD" --manifest "$TMP_DIR/missing.modules" --out-dir "$TMP_DIR/out2" --compiler clang --flags -std=c23 --target test >/dev/null 2>&1; then
    echo "FAIL: missing source file should have failed" >&2
    exit 1
fi

echo "[M0] 5. rebuild --dry-run & missing --source-dir handling"
"$FLY_BIN" rebuild --dry-run | grep -q "build-only"
if "$FLY_BIN" rebuild --source-dir "$TMP_DIR/nope" >/dev/null 2>&1; then
    echo "FAIL: rebuild with missing source dir should have failed" >&2
    exit 1
fi

echo "[M0] 6. real atomic rebuild adding ext/guard_rm.c"
cp fly.modules "$TMP_DIR/custom.modules"
printf '\nguard_rm ext/guard_rm.c\n' >> "$TMP_DIR/custom.modules"
OUT_BIN="$TMP_DIR/fly_custom"
"$FLY_BIN" rebuild --manifest "$TMP_DIR/custom.modules" --out "$OUT_BIN"
"$OUT_BIN" --list-modules | grep -q "guard-rm"
"$OUT_BIN" --build-info | grep -q "module_count:    $((MOD_COUNT + 1))\$"

# Restore default generated manifest files in BUILD_DIR after custom rebuild test.
"$GEN_BIN" \
    --source-root "$PWD" \
    --manifest "$PWD/fly.modules" \
    --out-dir "$BUILD_DIR" \
    --compiler "${FLY_CC:-clang}" \
    --flags "-std=c23 -O2 -Wall -Wextra -Wpedantic -Werror" \
    --target "$(uname -s | tr '[:upper:]' '[:lower:]')-$(uname -m)"

echo "[M0] ALL CHECKS PASSED"
