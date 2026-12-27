#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
case $(uname -s) in
    Darwin) os=macos ;;
    Linux) os=linux ;;
    *) echo "Expected Linux or macOS." >&2; exit 1 ;;
esac
case $(uname -m) in
    x86_64|amd64) cpu=x64 ;;
    aarch64|arm64) cpu=arm64 ;;
    armv7*) cpu=arm ;;
    *) echo "Unsupported AgentHost desktop CPU." >&2; exit 1 ;;
esac
bash "./publish_${os}_${cpu}.sh"
dotnet publish AgentHost/AgentHost/AgentHost.csproj -c Release --self-contained false -o dist/AgentHost
cp dist/assh dist/AgentHost/assh
chmod +x dist/AgentHost/assh
echo "Published dist/AgentHost/AgentHost"
