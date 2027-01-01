#!/usr/bin/env bash
# Builds and runs every compiler this system has, with large and small pages.
# Results land in web/, and a short summary prints at the end.
#
#   bash run_all.sh
#
# Close your browser first. Video in a background tab is enough to spoil a run.

cd "$(dirname "$0")" || exit 1

log=$(mktemp)
summary=$(mktemp)
trap 'rm -f "$log" "$summary"' EXIT

run() {
    local name=$1
    shift
    echo
    echo "=== $name ==="
    "$@" | tee "$log"
    {
        echo
        echo "=== $name ==="
        grep -E '^Page size|3-pt floor|differ by more|NOT A RELEASE|^Wrote' "$log"
    } >> "$summary"
}

for preset in gcc clang; do
    case $preset in
        gcc)   compiler=g++ ;;
        clang) compiler=clang++ ;;
    esac

    # On a Mac, g++ is really Clang, and there is no gcc preset.
    if [ "$(uname)" = Darwin ] && [ $preset = gcc ]; then continue; fi

    if ! command -v $compiler > /dev/null; then
        echo "Skipping $preset: $compiler is not installed."
        continue
    fi

    # Forget old settings, such as a failed try before the compiler was installed.
    rm -f build/$preset/CMakeCache.txt
    if ! cmake --preset $preset > "$log" 2>&1 || ! cmake --build build/$preset >> "$log" 2>&1; then
        echo "Skipping $preset: it did not build."
        tail -n 20 "$log"
        continue
    fi

    run "$preset" ./build/$preset/mlp_bench

    # Small pages can only be asked for on Linux.
    if [ "$(uname)" = Linux ]; then
        run "$preset, small pages" ./build/$preset/mlp_bench --4k
    fi
done

echo
echo "################ Summary ################"
cat "$summary"
