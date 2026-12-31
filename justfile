app := env_var("HOME") / "Applications/hemostat.app"

default:
    @just --list

# Release binary at .build/hemostat
build:
    mkdir -p .build
    blood build hemostat.main -o .build/hemostat

test:
    blood test

# Everything that must pass before a commit
verify:
    blood check
    blood lint
    blood test

# Point git at the repo's .githooks directory (gitleaks pre-commit and pre-push)
hooks:
    git config core.hooksPath .githooks

# Run a build from the tree in the foreground, without installing
run: build
    .build/hemostat

# Build ~/Applications/hemostat.app, replacing and restarting a running copy. Takes no focus.
install: build
    #!/bin/sh
    set -eu
    next="$(mktemp -d)/hemostat.app"
    mkdir -p "$next/Contents/MacOS"
    cp app/Info.plist "$next/Contents/Info.plist"
    cp .build/hemostat "$next/Contents/MacOS/hemostat"
    codesign --force --sign - "$next"
    running="{{app}}/Contents/MacOS/hemostat"
    pkill -f "^$running" || true
    for _ in 1 2 3 4 5 6 7 8 9 10; do pgrep -f "^$running" >/dev/null || break; sleep 0.2; done
    mkdir -p "$(dirname "{{app}}")"
    rm -rf "{{app}}"
    mv "$next" "{{app}}"
    open -g "{{app}}"
    echo "installed and started {{app}}"
