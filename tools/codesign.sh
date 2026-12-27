#!/bin/sh
# Signs a program: codesign.sh IDENTIFIER PATH
# With the owner's certificate, macOS sees every version as the same program and keeps the permissions it was given.
# Anyone else building Fred gets an unnamed signature, which works but makes macOS ask again after each change.
set -eu
keys="$HOME/.config/fred-release"
if [ -e "$keys/signing.keychain-db" ]; then
  security unlock-keychain -p "$(cat "$keys/signing.password")" "$keys/signing.keychain-db"
  codesign --force --sign "Fred Releases" --keychain "$keys/signing.keychain-db" --identifier "$1" "$2" 2>/dev/null
else
  codesign --force --sign - --identifier "$1" "$2" 2>/dev/null
fi
