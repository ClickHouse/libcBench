#!/usr/bin/env bash
# Collects the result records (results/*.json, one per machine) into data.generated.js,
# which index.html loads. Run it after adding or changing a record.
set -euo pipefail
cd "$(dirname "$0")"

{
  echo 'const data = ['
  first=1
  for f in results/*.json; do
    [ $first = 1 ] || echo ','
    first=0
    cat "$f"
  done
  echo '];'
} > data.generated.js.new
mv data.generated.js.new data.generated.js
echo "data.generated.js: $(ls results/*.json | wc -l | tr -d ' ') machines, $(du -h data.generated.js | cut -f1)"
