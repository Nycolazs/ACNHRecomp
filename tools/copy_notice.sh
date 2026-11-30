#!/bin/bash
# Copies the licence text a bundled component came with into <folder>: the first <file> found as LICENSE-<name>.txt,
# any others as LICENSE-<name>-<their name>.txt. The text is the component's own, never one kept here.
# None found: "required" (a layout known to have it) fails, which stops the packaging; "optional" only warns.
# usage: tools/copy_notice.sh <folder> <name> required|optional [<file>...]
DIR=${1:?folder} NAME=${2:?name} MODE=${3:?required or optional}
shift 3
found=0
for f in "$@"; do
  [ -f "$f" ] && [ -s "$f" ] || continue  # also a pattern that matched nothing
  if [ $found = 0 ]; then to=LICENSE-$NAME.txt; else to=LICENSE-$NAME-$(basename "$f" .txt).txt; fi
  cp -L "$f" "$DIR/$to" && chmod u+w "$DIR/$to" || exit 1
  echo "licence of $NAME: $f -> $to"
  found=$((found + 1))
done
[ $found = 0 ] || exit 0
if [ "$MODE" = required ]; then
  echo "ERROR: $NAME is bundled but its licence text was not found ($*)" >&2
  exit 1
fi
[ -n "$GITHUB_ACTIONS" ] && echo "::warning::$NAME is bundled without its licence text"
echo "WARNING: $NAME is bundled but its licence text was not found (${*:-nowhere known to look}): add it before a release" >&2
