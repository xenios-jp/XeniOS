#!/usr/bin/env python3
"""Writes the patch assembler's table from the game-patches checkout's own (patch.py), and the
words its tools give every block of the bundled patch files, for the patcher's tests to compare.

    patch_asm_table.py GAME_PATCHES_DIR OUT_DIR
"""
import os
import sys

sys.dont_write_bytecode = True  # nothing written into the checkout
sys.path.insert(0, sys.argv[1])
import patch  # noqa: E402

out = sys.argv[2]
os.makedirs(out, exist_ok=True)
with open(os.path.join(out, "patch_asm_table.inc"), "w", encoding="utf-8") as f:
    f.write("// Generated from game-patches patch.py by tools/build/patch_asm_table.py.\n// clang-format off\n")
    f.write("struct Field { std::string_view name; int shift, width; char kind; };  // kind: r, f, c(r), n(umber), s(igned)\n"
            "struct Spelling { std::string_view name; uint32_t bits; std::string_view ops[5]; };\n"
            "constexpr Field kFields[] = {\n")
    for name, (shift, width, kind) in patch.FIELDS.items():
        f.write(f'    {{"{name}", {shift}, {width}, \'{kind[0]}\'}},\n')
    f.write("};\nconstexpr Spelling kSpellings[] = {\n")
    for name, bits, ops in patch.SPELLINGS:
        quoted = ", ".join('"%s"' % o for o in ops)
        f.write(f'    {{"{name}", 0x{bits:08X}u, {{{quoted}}}}},\n')
    f.write("};\n")
    for name, pattern in (("kNumber", patch.NUMBER.pattern), ("kFloat", patch.FLOAT.pattern), ("kHalf", patch.HALF.pattern),
                          ("kMemory", patch.MEM.pattern), ("kPlain", patch.PLAIN_CODE.pattern)):
        f.write(f'const std::regex& {name} = *new std::regex(R"re({pattern})re");\n')
    f.write(f'const std::string kPlaceNumber = R"re({patch.PLACE_NUMBER})re";\n')
with open(os.path.join(out, "patch_asm_words.txt"), "w", encoding="utf-8") as f:
    f.write("".join(line + "\n" for line in patch.block_words(sys.argv[1])))
