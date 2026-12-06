#!/bin/sh
set -eu

if [ "$#" -gt 1 ]; then
    echo "Usage: $0 [IMAGE]" >&2
    exit 2
fi

project_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
image=${1-"$project_dir/disk.txt"}
make -s -C "$project_dir/src" all >&2
exec "$project_dir/build/shell" "$image"
