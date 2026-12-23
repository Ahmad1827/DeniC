#!/bin/sh
# Runs every test, a few at a time. Programs must match their .out file;
# broken programs (errors/) must stop with the expected message.
cd "$(dirname "$0")" || exit 1
if [ "$1" = one ]; then
    case $2 in
    errors/*)
        out=$(timeout 30 ../build/denic run "$2" 2>&1); code=$?
        [ $code -eq 1 ] && printf '%s' "$out" | grep -qF -- "$(cat "${2%.denic}.expect")" && exit 0
        echo "FAILED $2 (exit $code): $out" ;;
    *)
        diff=$(timeout 30 ../build/denic run "$2" 2>&1 | diff - "${2%.denic}.out") && exit 0
        echo "FAILED $2
$diff" ;;
    esac
    exit 1
fi
n=$(ls *.denic errors/*.denic | wc -l)
if ls *.denic errors/*.denic | xargs -P 3 -n 1 ./run.sh one && { ! command -v python3 >/dev/null || python3 images.py; }
then echo "all $n tests passed"; else exit 1; fi
