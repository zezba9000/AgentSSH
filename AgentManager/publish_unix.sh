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
    *) echo "Unsupported AgentManager desktop CPU." >&2; exit 1 ;;
esac
bash "./publish_${os}_${cpu}.sh"
dotnet publish AgentManager/AgentManager/AgentManager.csproj -c Release --self-contained false -o dist/AgentManager
cp dist/assh dist/AgentManager/assh
chmod +x dist/AgentManager/assh
echo "Published dist/AgentManager/AgentManager"
