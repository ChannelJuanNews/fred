#!/bin/sh
# Publishes the version in VERSION: tests it, builds it for every Mac, signs it, and puts it on the `release` branch,
# where installed Freds look for updates. Needs the owner's keys. DRY=folder writes the release there instead,
# and FLAGS adds compiler flags, for a rehearsal.
set -eu
cd "$(dirname "$0")/.."
version=$(cat VERSION) keys="$HOME/.config/fred-release" oldest=13.0 b=build-release
name="fred-$version.tar.gz"
fail() { echo "$1" >&2; exit 1; }
[ -e "$keys/update.key" ] || fail "The release key is not on this Mac"
git diff --quiet HEAD || [ -n "${DRY:-}" ] || fail "Commit your changes first"

build() { make -s -j6 B=$b EXTRA="-arch arm64 -arch x86_64 -mmacosx-version-min=$oldest ${FLAGS:-}" $b/fred $b/fred-texts $b/Fred.app/Contents/MacOS/Fred; }
if [ -z "${DRY:-}" ]; then
  git fetch -q origin main
  [ "$(git rev-parse HEAD)" = "$(git rev-parse origin/main)" ] || fail "Push main first"
  git fetch -q origin '+refs/heads/release:refs/remotes/origin/release' 2>/dev/null || true
  last=$(git show origin/release:latest 2>/dev/null | awk '$1 == "version" { print $2 }')
  [ "$(printf '%s\n%s\n' "$last" "$version" | sort -V | tail -1)" = "$version" ] && [ "$last" != "$version" ] || fail "Version $version is not newer than $last. Change VERSION"
  make -s -j6 test
fi
build
c++ -std=c++20 -O2 -isystem third_party/monocypher -o $b/sign tools/sign.cpp third_party/monocypher/monocypher.c 2>/dev/null

out=$b/out; rm -rf $out; mkdir -p $out/fred/bin
cp $b/fred $b/fred-texts $out/fred/bin/
ditto $b/Fred.app $out/fred/bin/Fred.app
cp -R public PERSONA.md config.example.json VERSION $out/fred/
cp PERSONA.md $out/fred/.persona
strip -S -x $out/fred/bin/fred $out/fred/bin/fred-texts $out/fred/bin/Fred.app/Contents/MacOS/Fred 2>/dev/null
tools/codesign.sh com.fred.agent $out/fred/bin/fred
tools/codesign.sh com.fred.texts $out/fred/bin/fred-texts
tools/codesign.sh com.fred.window $out/fred/bin/Fred.app
find $out/fred -name .DS_Store -delete
! grep -rq "$HOME" $out/fred || fail "The build mentions $HOME"
COPYFILE_DISABLE=1 tar -C $out --uid 0 --gid 0 --uname '' --gname '' -czf $out/$name fred
printf 'version %s\nfile %s\nsha256 %s\nmacos %s\n' "$version" "$name" "$(shasum -a 256 $out/$name | cut -d' ' -f1)" "$oldest" > $out/note
$b/sign note "$keys/update.key" $out/note > $out/latest
if [ -n "${DRY:-}" ]; then mkdir -p "$DRY"; cp $out/latest $out/$name "$DRY/"; exit; fi

# One commit without history, so the branch stays small. The last version stays too, for anyone halfway through a download.
tree=$({
  printf '100644 blob %s\tlatest\n' "$(git hash-object -w $out/latest)"
  printf '100644 blob %s\t%s\n' "$(git hash-object -w $out/$name)" "$name"
  if [ -n "$last" ]; then git ls-tree origin/release "fred-$last.tar.gz"; fi
} | git mktree)
commit=$(git commit-tree "$tree" -m "Fred $version")
git tag "v$version"
git push -q origin "+$commit:refs/heads/release" "v$version"
echo "Fred $version is out. Installed Freds pick it up within six hours"
