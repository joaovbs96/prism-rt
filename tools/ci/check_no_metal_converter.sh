#!/bin/sh
# Scans built macOS PrismRT packages and wheels for Apple's Metal shader
# converter: file names, Mach-O load commands, symbols and strings.
#   sh check_no_metal_converter.sh <dir | *.tar.gz | *.tgz | *.whl | *.zip | *.dmg | file>...
# Exit 0: clean. Exit 1: at least one hit (listed). Exit 2: usage or tool error.
# The Mach-O files are picked out first (perl reads each file's magic, many
# files per process), then scanned with otool, nm and strings three at a time;
# every other file's text content is searched by batched grep calls.
set -u
api='IRCompiler[A-Z][A-Za-z]*|IRObject(CreateFrom[A-Za-z]*|Destroy|Get[A-Za-z]*)|IRRootSignature[A-Za-z]*|IRVersionedRootSignature[A-Za-z]*|IRShaderIdentifier[A-Za-z]*|IRMetalLib[A-Za-z]*|IRDescriptorTable[A-Za-z]*|IRRaytracing[A-Za-z]*|IRRayTracingPipelineConfiguration[A-Za-z]*|IRRuntime[A-Za-z]*|IRShaderReflection[A-Za-z]*|IRError(GetCode|GetPayload|Destroy|Create)|IRDispatchRaysArgument|IRBytecodeOwnership[A-Za-z]*'
sympat="(^|[^A-Za-z0-9_])_?($api)([^A-Za-z0-9_]|\$)"
# The variable name PRISM_METAL_IR_CONVERTER is not a pattern: every build
# carries it in the environment-variable table (core/environment_variables.h)
# that warns about unsupported overrides. The converter's own library names
# and API are what a build with the converter would contain.
strpat="metalirconverter|metal_irconverter|metal-shaderconverter|IR_PRIVATE_IMPLEMENTATION|$sympat"
# One worker: scans the Mach-O files it is given, appending hits to
# $SCAN_HITS and the files otool reads to $SCAN_MACHO (short appends, so
# parallel workers do not interleave lines).
if [ "${1:-}" = --scan-macho ]; then
    shift
    for f in "$@"; do
        lc=$(otool -l "$f" 2>/dev/null) || continue
        printf '%s\n' "$f" >> "$SCAN_MACHO"
        if printf '%s\n' "$lc" | grep -i -q 'irconverter'; then
            line="load command: $f: $(printf '%s\n' "$lc" | grep -i 'irconverter' | head -3 | tr -s ' ' | tr '\n' ';')"
            printf '%s\n' "$line" >> "$SCAN_HITS"; printf 'HIT: %s\n' "$line"
        fi
        if nm -m -a "$f" 2>/dev/null | grep -E -q "$sympat"; then
            line="symbol: $f: $(nm -m -a "$f" 2>/dev/null | grep -E "$sympat" | head -5 | tr -s ' ' | tr '\n' ';')"
            printf '%s\n' "$line" >> "$SCAN_HITS"; printf 'HIT: %s\n' "$line"
        fi
        if strings -a "$f" 2>/dev/null | grep -E -q "$strpat"; then
            line="string: $f: $(strings -a "$f" 2>/dev/null | grep -E "$strpat" | head -5 | tr '\n' ';')"
            printf '%s\n' "$line" >> "$SCAN_HITS"; printf 'HIT: %s\n' "$line"
        fi
    done
    exit 0
fi
[ $# -gt 0 ] || { echo "usage: $0 <dir|archive|file>..." >&2; exit 2; }
for tool in otool nm strings find perl xargs tr tar unzip grep mktemp; do
    command -v "$tool" >/dev/null 2>&1 || { echo "missing tool: $tool" >&2; exit 2; }
done
work=$(mktemp -d "${TMPDIR:-/tmp}/prism-scan.XXXXXX") || exit 2
trap 'rm -rf "$work"' EXIT
trap 'exit 2' INT TERM
roots="$work/roots.txt"; files="$work/files.txt"; hits="$work/hits.txt"
: > "$roots"; : > "$hits"
hit() { printf '%s\n' "$1" >> "$hits"; printf 'HIT: %s\n' "$1"; }
n=0
for p in "$@"; do
    n=$((n + 1))
    case "$(basename "$p")" in *[Ii][Rr][Cc][Oo][Nn][Vv][Ee][Rr][Tt][Ee][Rr]*) hit "argument name: $p" ;; esac
    case "$p" in
        *.tar.gz|*.tgz) d="$work/x$n"; mkdir -p "$d"; tar -xzf "$p" -C "$d" || { echo "cannot extract $p" >&2; exit 2; }; printf '%s\n' "$d" >> "$roots" ;;
        *.whl|*.zip) d="$work/x$n"; mkdir -p "$d"; unzip -q "$p" -d "$d" || { echo "cannot extract $p" >&2; exit 2; }; printf '%s\n' "$d" >> "$roots" ;;
        *.dmg) d="$work/x$n"; mkdir -p "$d" "$work/volume"
            hdiutil attach "$p" -nobrowse -noautoopen -readonly -mountpoint "$work/volume" >/dev/null || { echo "cannot open $p" >&2; exit 2; }
            for f in "$work"/volume/*.app; do ditto "$f" "$d/$(basename "$f")" || copied=no; done
            hdiutil detach "$work/volume" >/dev/null || hdiutil detach -force "$work/volume" >/dev/null || exit 2
            [ "${copied:-yes}" = yes ] || { echo "cannot copy the app of $p" >&2; exit 2; }
            printf '%s\n' "$d" >> "$roots" ;;
        *) [ -e "$p" ] || { echo "no such path: $p" >&2; exit 2; }; printf '%s\n' "$p" >> "$roots" ;;
    esac
done
: > "$files"
while IFS= read -r r; do
    find "$r" \( -iname '*irconverter*' -o -iname '*shaderconverter*' \) -print > "$work/names.txt"
    while IFS= read -r f; do hit "file name: $f"; done < "$work/names.txt"
    find "$r" -type f -print >> "$files"
done < "$roots"
total=$(wc -l < "$files" | tr -d ' ')
# The Mach-O files, by their magic: thin 64- and 32-bit in either byte order,
# and universal (cafebabe, which Java class files share: otool rejects those).
# The perl program's $ are perl's.
# shellcheck disable=SC2016
tr '\n' '\0' < "$files" | xargs -0 perl -e '
    for my $f (@ARGV) {
        open(my $h, "<:raw", $f) or next;
        my $n = read($h, my $m, 4);
        close($h);
        next unless defined $n && $n == 4;
        print "$f\n" if unpack("H8", $m) =~ /^(cffaedfe|cefaedfe|feedfacf|feedface|cafebabe|bebafeca)$/;
    }' > "$work/macho-candidates.txt" || { echo "cannot read the files' magic" >&2; exit 2; }
# Every other file's text content (grep -I skips binary files). An empty
# pattern file is not given to grep -f, whose implementations read it differently.
if [ -s "$work/macho-candidates.txt" ]; then grep -v -x -F -f "$work/macho-candidates.txt" "$files"; else cat "$files"; fi |
    tr '\n' '\0' |
    xargs -0 grep -I -l -E 'metal_irconverter|IR_PRIVATE_IMPLEMENTATION|IRCompilerCreate|IRDescriptorTableSetBuffer' \
    > "$work/text.txt" 2>/dev/null
while IFS= read -r f; do hit "text content: $f"; done < "$work/text.txt"
SCAN_HITS=$hits SCAN_MACHO="$work/macho.txt"
export SCAN_HITS SCAN_MACHO
: > "$SCAN_MACHO"
tr '\n' '\0' < "$work/macho-candidates.txt" | xargs -0 -n 20 -P 3 sh "$0" --scan-macho ||
    { echo "a Mach-O scan worker failed" >&2; exit 2; }
macho=$(wc -l < "$SCAN_MACHO" | tr -d ' ')
echo "scanned $total files, $macho Mach-O"
if [ -s "$hits" ]; then echo "FAIL: $(wc -l < "$hits" | tr -d ' ') hit(s) for Apple's Metal shader converter" >&2; exit 1; fi
echo "clean: no Metal shader converter file, load command, symbol or string"
exit 0
