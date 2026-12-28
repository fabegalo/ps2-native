#!/bin/bash
# Launched only on a preparation request, preserving the original ps2n arguments.
set -eu
root=$(cd -- "$(dirname -- "$1")" && pwd -P)
export PATH="$root/tools/python/bin:$root/tools/cmake/bin:$root/tools:/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin"
export PYTHONDONTWRITEBYTECODE=1
unset PYTHONHOME PYTHONPATH
if ! /usr/bin/xcode-select -p >/dev/null 2>&1; then
  /usr/bin/xcode-select --install
  for ((i=0; i<900; ++i)); do
    /usr/bin/xcode-select -p >/dev/null 2>&1 && break
    sleep 2
  done
fi
/usr/bin/xcrun --find clang++ >/dev/null
media=(libavcodec libavformat libavutil libswscale libswresample)
if ! command -v pkg-config >/dev/null || ! pkg-config --exists "${media[@]}"; then
  /usr/bin/osascript -e 'display dialog "PS2 Native needs FFmpeg and pkgconf. Install them with Homebrew? If Homebrew is missing, its verified installer will open first." buttons {"Cancel","Install"} default button "Install" cancel button "Cancel" with title "PS2 Native"'
  if [[ $(uname -m) == arm64 ]]; then
    brew=/opt/homebrew/bin/brew
    source=7.0.22/Homebrew.pkg
    sha=0c3529197e5e62c636ccb5522251a81488adbeaedf533726a2ef6f8f982c7d00
  else
    brew=/usr/local/bin/brew
    source=5.0.0/Homebrew-5.0.0.pkg
    sha=da2321280c8d5f3b42ddc86a36af2a5a5bd0ae70e6654dcaa0f250c889ab4075
  fi
  if [[ ! -x $brew ]]; then
    temp=$(/usr/bin/mktemp -d)
    cleanup() { /bin/rm -f -- "$temp/Homebrew.pkg"; /bin/rmdir "$temp"; }
    trap cleanup EXIT
    cd "$temp"
    /usr/bin/curl -fLsS --proto '=https' --proto-redir '=https' --max-time 900 \
      "https://github.com/Homebrew/brew/releases/download/$source" -o Homebrew.pkg
    echo "$sha  Homebrew.pkg" | /usr/bin/shasum -a 256 -c -
    /usr/sbin/pkgutil --check-signature Homebrew.pkg
    /usr/bin/open -W "$temp/Homebrew.pkg"
    cd - >/dev/null
    cleanup
    trap - EXIT
  fi
  "$brew" install pkgconf ffmpeg
  pkg-config --exists "${media[@]}"
fi
exec "$@"
