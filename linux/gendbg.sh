```bash
#!/usr/bin/env bash

set -e

OBJCOPY="${OBJCOPY:-objcopy}"

function usage {
    echo "$0 /path/to/input/file [-o /path/to/output/file]"
    echo ""
}

if [ $# -eq 0 ]; then
    usage
    exit 2
fi

INPUT="$1"
shift

if [ ! -f "$INPUT" ]; then
    echo "Error: input file not found: $INPUT"
    exit 1
fi

INFILEDIR=$(cd "$(dirname "$INPUT")" && pwd)
INFILE=$(basename "$INPUT")

OUTFILEDIR="$INFILEDIR"
OUTFILE="$INFILE.dbg"

while getopts "o:" opt; do
    case "$opt" in
        o)
            mkdir -p "$(dirname "$OPTARG")"
            OUTFILEDIR=$(cd "$(dirname "$OPTARG")" && pwd)
            OUTFILE=$(basename "$OPTARG")
            ;;
        *)
            usage
            exit 2
            ;;
    esac
done

INFILE="$INFILEDIR/$INFILE"
OUTFILE="$OUTFILEDIR/$OUTFILE"

echo "Generating debug symbols:"
echo "Input:  $INFILE"
echo "Output: $OUTFILE"

# Extract debug symbols.
"$OBJCOPY" --only-keep-debug "$INFILE" "$OUTFILE"

# Remove debug symbols from the original library.
"$OBJCOPY" --strip-debug "$INFILE"

# Attach debug symbol reference.
"$OBJCOPY" --add-gnu-debuglink="$OUTFILE" "$INFILE"

echo "Debug symbols generated successfully: $OUTFILE"
