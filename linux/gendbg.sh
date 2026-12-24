```sh
#!/bin/sh

set -e

if [ "$#" -lt 1 ]; then
    echo "Usage: $0 input-file"
    exit 2
fi

INPUT="$1"
OBJCOPY="${OBJCOPY:-objcopy}"

if [ ! -f "$INPUT" ]; then
    echo "Error: File not found: $INPUT"
    exit 1
fi

OUTPUT="${INPUT}.dbg"

echo "Extracting debug symbols..."

"$OBJCOPY" --only-keep-debug "$INPUT" "$OUTPUT"

echo "Stripping release binary..."

"$OBJCOPY" --strip-debug "$INPUT"

echo "Adding debug link..."

"$OBJCOPY" --add-gnu-debuglink="$OUTPUT" "$INPUT"

echo "Done: $OUTPUT"
```
