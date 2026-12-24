```sh
#!/bin/sh

set -e

OBJCOPY="${OBJCOPY:-objcopy}"

if [ "$#" -lt 1 ]; then
    echo "Usage: $0 input-file [-o output-file]"
    exit 2
fi

INPUT="$1"
shift

if [ ! -f "$INPUT" ]; then
    echo "Error: input file not found: $INPUT"
    exit 1
fi

INFILEDIR=$(dirname "$INPUT")
INFILE=$(basename "$INPUT")

OUTFILEDIR="$INFILEDIR"
OUTFILE="$INFILE.dbg"

while getopts "o:" opt; do
    case "$opt" in
        o)
            OUTFILEDIR=$(dirname "$OPTARG")
            mkdir -p "$OUTFILEDIR"
            OUTFILE=$(basename "$OPTARG")
            ;;
        *)
            exit 2
            ;;
    esac
done

INFILE="$INFILEDIR/$INFILE"
OUTFILE="$OUTFILEDIR/$OUTFILE"

echo "Generating debug symbols: $OUTFILE"

"$OBJCOPY" --only-keep-debug "$INFILE" "$OUTFILE"
"$OBJCOPY" --strip-debug "$INFILE"
"$OBJCOPY" --add-gnu-debuglink="$OUTFILE" "$INFILE"

echo "Debug symbols generated successfully"
```
