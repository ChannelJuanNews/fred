#!/bin/sh
# Installs Fred, or brings an installed one up to date:
#   curl -fsSL https://raw.githubusercontent.com/ChannelJuanNews/fred/main/install.sh | sh
# Everything goes in ~/.fred, plus a link in ~/.local/bin and the window in ~/Applications. Nothing needs root.
set -eu

fail() { echo "$1" >&2; exit 1; }

main() {
  from=${FRED_RELEASES:-https://raw.githubusercontent.com/ChannelJuanNews/fred/release}
  home="$HOME/.fred"
  [ "$(uname -s)" = Darwin ] || fail "Fred only runs on a Mac"
  [ "$(id -u)" != 0 ] || fail "Run this as yourself, without sudo"
  if [ -x "$home/bin/fred" ] && [ -e "$home/config.json" ]; then
    "$home/bin/fred" update
    "$home/bin/fred" install
    exit
  fi

  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  curl -fsSL "$from/latest" -o "$tmp/latest" || fail "Could not reach GitHub. Check the internet connection"
  value() { awk -v name="$1" '$1 == name { print $2 }' "$tmp/latest"; }
  version=$(value version) file=$(value file) oldest=$(value macos)
  [ "$(printf '%s\n%s\n' "$oldest" "$(sw_vers -productVersion)" | sort -V | head -1)" = "$oldest" ] || fail "Fred needs macOS $oldest or later"
  echo "Downloading Fred $version"
  curl -fsSL "$from/$file" -o "$tmp/$file" || fail "The download failed. Try again in a few minutes"
  [ "$(shasum -a 256 "$tmp/$file" | cut -d' ' -f1)" = "$(value sha256)" ] || fail "The download was damaged. Try again in a few minutes"
  tar -xzf "$tmp/$file" -C "$tmp"
  mkdir -p "$home"
  chmod 700 "$home"
  ditto "$tmp/fred" "$home"
  "$home/bin/fred" install
  echo
  echo "The AIs he can use (he needs at least one):"
  "$home/bin/fred" engines
  "$home/bin/fred" open || true
}

main
