#!/bin/bash
# Turn "module+0xoffset" frames (as printed by tests/leaktrace.c) into function
# names, with the unstripped libraries of the last build. Runs where the
# build ran (the symbolizer is the OpenHarmony tree's own LLVM, used read-only).
#   symbolize.sh < frames.txt          one or more "libfoo.so+0x1234" tokens per line
TOP=${TOP:-$(cd "$(dirname "$0")" && pwd)}
OH=${OH:-${OH_ROOT:?set OH_ROOT (or OH) to the OpenHarmony source tree}}
SYM=$OH/prebuilts/clang/ohos/linux-x86_64/llvm/bin/llvm-symbolizer
tr ' ' '\n' | grep -E '^[A-Za-z0-9_.+-]+\+0x[0-9a-f]+$' | while IFS=+ read -r mod off; do
    lib=$TOP/out/unstripped/$mod
    [ -f "$lib" ] || lib=$(ls "$TOP"/out/unstripped/"${mod%%.so*}".so* 2>/dev/null | head -1)
    if [ -f "$lib" ]; then
        # the return address points after the call: look up the call itself
        fn=$("$SYM" --obj="$lib" --functions=linkage --demangle --no-inlines "$(printf '0x%x' $((off - 4)))" | head -1)
        printf '%-28s %-10s %s\n' "$mod" "$off" "$fn"
    else
        printf '%-28s %-10s (no unstripped copy)\n' "$mod" "$off"
    fi
done
