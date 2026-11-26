import os
import re
import struct

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = BASE_DIR if os.path.isdir(os.path.join(BASE_DIR, "TMessagesProj")) else os.path.join(BASE_DIR, "exteraGram")
ED_PATH = os.path.join(REPO_ROOT, "TMessagesProj", "src", "main", "java", "org", "telegram", "messenger", "EmojiData.java")
EPK_PATH = os.path.join(REPO_ROOT, "TMessagesProj", "src", "main", "assets", "emoji.pack")
OUT_HPP = os.path.join(BASE_DIR, "exteraSwitch", "source", "emoji_table.hpp")

txt = open(ED_PATH, encoding="utf-8").read()
m = re.search(r"public static final String\[\]\[\] data = \{(.*?)\n\s*\};", txt, re.S)
assert m, "EmojiData.data not found"
pages = re.findall(r"new String\[\]\s*\{(.*?)\}", m.group(1), re.S)

epk = open(EPK_PATH, "rb").read()
magic, ver, esize, w, h, cnt, ecnt, fsz, res = struct.unpack_from("<IHHIIIIII", epk, 0)
assert magic == 0x334B5045, f"Bad magic {hex(magic)}"
epk_ids = set()
codecs = {}
for i in range(ecnt):
    e = 32 + i * 20
    eid = struct.unpack_from("<H", epk, e)[0]
    epk_ids.add(eid)
    codecs[epk[e + 16]] = codecs.get(epk[e + 16], 0) + 1
print(f"EPK3 ver={ver} cnt={cnt} ecnt={ecnt} codecs={codecs}")

# Parse aliases
m_old = re.search(r"aliasOld\s*=\s*\{(.*?)\};", txt, re.S)
m_new = re.search(r"aliasNew\s*=\s*\{(.*?)\};", txt, re.S)

entries = {} # normalized utf8 -> eid
for p_idx, page_body in enumerate(pages):
    items = re.findall(r'"((?:\\.|[^"])*)"', page_body)
    for idx, raw in enumerate(items):
        # Unescape java unicode escapes if any
        s = raw.encode("utf-8").decode("unicode_escape")
        # Wait unicode_escape turns utf8 into latin1! Decode properly:
        s = bytes(ord(c) for c in s).decode("utf-8", errors="ignore")
        eid = (p_idx << 12) | idx
        if eid not in epk_ids:
            continue
        # Store both raw and FE0F-stripped forms
        entries.setdefault(s, eid)
        stripped = s.replace("\ufe0f", "")
        if stripped:
            entries.setdefault(stripped, eid)

if m_old and m_new:
    olds = re.findall(r'"((?:\\.|[^"])*)"', m_old.group(1))
    news = re.findall(r'"((?:\\.|[^"])*)"', m_new.group(1))
    for o_raw, n_raw in zip(olds, news):
        o = bytes(ord(c) for c in o_raw.encode("utf-8").decode("unicode_escape")).decode("utf-8", errors="ignore")
        n = bytes(ord(c) for c in n_raw.encode("utf-8").decode("unicode_escape")).decode("utf-8", errors="ignore")
        n_str = n.replace("\ufe0f", "")
        target_eid = entries.get(n) or entries.get(n_str)
        if target_eid is not None:
            entries.setdefault(o, target_eid)
            o_str = o.replace("\ufe0f", "")
            if o_str:
                entries.setdefault(o_str, target_eid)

# Sort by UTF-8 byte sequence (for binary search) and track max byte length
sorted_items = sorted(entries.items(), key=lambda kv: kv[0].encode("utf-8"))
print("Total mapped emoji keys:", len(sorted_items))

with open(OUT_HPP, "w", encoding="utf-8") as out:
    out.write("// Auto-generated from exteraGram EmojiData.java + emoji.pack\n")
    out.write("#pragma once\n")
    out.write("#include <cstdint>\n\n")
    out.write("struct EmojiMapEntry {\n")
    out.write("    const char* utf8;\n")
    out.write("    uint8_t len;\n")
    out.write("    uint16_t packId;\n")
    out.write("};\n\n")
    out.write("inline constexpr EmojiMapEntry kEmojiTable[] = {\n")
    for s, eid in sorted_items:
        b = s.encode("utf-8")
        esc = "".join(f"\\x{x:02x}" for x in b)
        out.write(f'    {{"{esc}", {len(b)}, {eid}u}},\n')
    out.write("};\n")
print("Wrote", OUT_HPP)
