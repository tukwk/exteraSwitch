import os
import re

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = BASE_DIR if os.path.isdir(os.path.join(BASE_DIR, "TMessagesProj")) else os.path.join(BASE_DIR, "exteraGram")
TL_DIR = os.path.join(REPO_ROOT, "TMessagesProj", "src", "main", "java", "org", "telegram", "tgnet")
OUT_HPP = os.path.join(BASE_DIR, "exteraSwitch", "source", "tl_schema.hpp")

FLAG_MAP = {f"FLAG_{i}": i for i in range(32)}

def parse_flag_cond(s):
    # Matches: if (hasFlag(flags, FLAG_X)) or if (hasFlag(flags2, FLAG_X)) or if ((flags & 1) != 0) or if (chosen = hasFlag(flags, FLAG_0))
    m = re.search(r"hasFlag\((flags2?)\s*,\s*([^)]+)\)", s)
    if m:
        is_f2 = (m.group(1) == "flags2")
        arg = m.group(2).strip()
        if arg in FLAG_MAP:
            bit = FLAG_MAP[arg]
        elif arg.startswith("1 << ") or arg.startswith("1<<"):
            bit = int(arg.split("<<")[1].strip())
        else:
            val = int(arg, 0)
            bit = (val & -val).bit_length() - 1
        return (33 + bit) if is_f2 else (1 + bit)
    m2 = re.search(r"\((flags2?)\s*&\s*(\d+)\)", s)
    if m2:
        is_f2 = (m2.group(1) == "flags2")
        val = int(m2.group(2))
        bit = (val & -val).bit_length() - 1
        return (33 + bit) if is_f2 else (1 + bit)
    return None

def parse_read_op(line):
    s = line.strip()
    if not s or s.startswith("//"):
        return None
    # Check flags assignment first
    if re.match(r"^(?:this\.)?flags\s*=\s*stream\.readInt32\(exception\)", s):
        return ("FLAGS", "flags")
    if re.match(r"^(?:this\.)?flags2\s*=\s*stream\.readInt32\(exception\)", s):
        return ("FLAGS2", "flags2")

    # Vector calls
    if "Vector.deserialize" in s or "Vector.TLDeserialize" in s:
        m = re.match(r"(?:this\.)?(\w+)\s*=", s)
        fname = m.group(1) if m else ""
        if "deserializeInt" in s or "TLDeserializeInt" in s:
            return ("VEC_I32", fname)
        if "deserializeLong" in s or "TLDeserializeLong" in s:
            return ("VEC_I64", fname)
        if "deserializeString" in s:
            return ("VEC_STR", fname)
        if "deserializeByteArray" in s:
            return ("VEC_BYTES", fname)
        return ("VEC_OBJ", fname)

    # TLdeserialize calls (nested objects)
    if "TLdeserialize(" in s:
        m = re.match(r"(?:this\.)?(\w+)\s*=", s)
        fname = m.group(1) if m else ""
        return ("OBJ", fname)

    # stream.read*
    m = re.search(r"(?:(?:this\.)?(\w+)\s*=\s*.*?)?stream\.read(Int32|Int64|Double|Bool|String|ByteArray|ByteBuffer)\(exception\)", s)
    if m:
        fname = m.group(1) or ""
        kind = m.group(2)
        op_map = {
            "Int32": "I32",
            "Int64": "I64",
            "Double": "F64",
            "Bool": "BOOL",
            "String": "STR",
            "ByteArray": "BYTES",
            "ByteBuffer": "BYTES",
        }
        return (op_map[kind], fname)

    return None

def extract_all():
    ctors = {}
    for root, _, files in os.walk(TL_DIR):
        for fn in sorted(files):
            if not fn.endswith(".java"):
                continue
            path = os.path.join(root, fn)
            with open(path, "r", encoding="utf-8", errors="ignore") as f:
                lines = f.readlines()

            i = 0
            while i < len(lines):
                mc = re.match(r"\s*(?:public|private|protected)?\s*(?:final\s+)?static\s+(?:final\s+)?class\s+(\w+)\b", lines[i])
                if not mc:
                    i += 1
                    continue
                cls_name = mc.group(1)
                ctor_val = None
                j = i + 1
                depth = lines[i].count("{") - lines[i].count("}")
                rp_lines = []
                in_rp = False
                rp_depth = 0
                while j < len(lines) and depth > 0:
                    line = lines[j]
                    m_ctor = re.search(r"public static final int constructor\s*=\s*(0x[0-9a-fA-F]+|-?\d+)\s*;", line)
                    if m_ctor and ctor_val is None:
                        ctor_val = int(m_ctor.group(1), 0) & 0xFFFFFFFF
                    if re.search(r"\bvoid readParams\s*\(\s*InputSerializedData\s+stream,\s*boolean\s+exception", line):
                        in_rp = True
                        rp_depth = line.count("{") - line.count("}")
                        rp_lines_cur = []
                    elif in_rp:
                        rp_depth += line.count("{") - line.count("}")
                        if rp_depth <= 0:
                            in_rp = False
                            # Ignore 1-line forwarding wrapper like readParams(stream, exception, true);
                            if not (len(rp_lines_cur) == 1 and "readParams(stream, exception," in rp_lines_cur[0]):
                                rp_lines = rp_lines_cur
                        else:
                            rp_lines_cur.append(line)
                    depth += line.count("{") - line.count("}")
                    j += 1

                if ctor_val is not None:
                    ops = []
                    cond_stack = []
                    block_stack = []
                    for rl in rp_lines:
                        s = rl.strip()
                        opens = rl.count("{")
                        closes = rl.count("}")

                        fc = None
                        if s.startswith("if"):
                            fc = parse_flag_cond(s)

                        if fc is not None and opens > closes:
                            cond_stack.append(fc)
                            block_stack.append("COND")
                        elif opens > closes:
                            for _ in range(opens - closes):
                                block_stack.append("OTHER")

                        # Single-line if without braces (not typical in TLRPC, but safe)
                        if fc is not None and opens == closes:
                            op = parse_read_op(s[s.find(")") + 1:])
                            if op:
                                ops.append((op[0], fc, op[1]))
                        else:
                            op = parse_read_op(rl)
                            if op:
                                active_cond = cond_stack[-1] if cond_stack else 0
                                if active_cond == 0 and "?" in s and "hasFlag" in s:
                                    tern_fc = parse_flag_cond(s.split("?", 1)[0])
                                    if tern_fc is not None:
                                        active_cond = tern_fc
                                ops.append((op[0], active_cond, op[1]))

                        if closes > opens:
                            for _ in range(closes - opens):
                                if block_stack:
                                    b = block_stack.pop()
                                    if b == "COND" and cond_stack:
                                        cond_stack.pop()

                    # Keep the entry if new or if previous was empty and this has ops
                    if ctor_val not in ctors or (len(ctors[ctor_val][1]) == 0 and len(ops) > 0):
                        ctors[ctor_val] = (cls_name, ops)
                i = j
    return ctors

ctors = extract_all()

# Collect unique field names
field_names = [""]
field_id_map = {"": 0}
for ctor, (name, ops) in sorted(ctors.items()):
    for op_type, cond, fname in ops:
        if fname not in field_id_map:
            field_id_map[fname] = len(field_names)
            field_names.append(fname)

# Print diagnostics for core constructors
for test_c in [0xFC89F7F3, 0xB1B8CC83, 0x41cbf256, 0x1c6e1c11, 0x7ad15240, 0x3b6d152e, 0x15ba6c40, 0x71e094f3]:
    if test_c in ctors:
        cname, ops = ctors[test_c]
        print(f"0x{test_c:08x} {cname}: {len(ops)} ops -> {ops[:8]}")

# Emit C++ header
all_ops = []
entries = []
for ctor in sorted(ctors.keys()):
    cname, ops = ctors[ctor]
    start = len(all_ops)
    for op_type, cond, fname in ops:
        all_ops.append((op_type, cond, field_id_map[fname]))
    entries.append((ctor, start, len(ops)))

with open(OUT_HPP, "w", encoding="utf-8") as out:
    out.write("// Auto-generated from exteraGram tgnet Layer 233 Java TL classes\n")
    out.write("#pragma once\n")
    out.write("#include <algorithm>\n")
    out.write("#include <cstdint>\n")
    out.write("#include <cstring>\n")
    out.write("#include <string>\n")
    out.write("#include <vector>\n\n")
    out.write("enum TlOpType : uint8_t {\n")
    for idx, t in enumerate(["FLAGS", "FLAGS2", "I32", "I64", "F64", "BOOL", "STR", "BYTES", "OBJ", "VEC_OBJ", "VEC_I32", "VEC_I64", "VEC_STR", "VEC_BYTES"]):
        out.write(f"    TL_OP_{t} = {idx},\n")
    out.write("};\n\n")

    out.write("struct TlFieldOp {\n")
    out.write("    uint8_t op;\n")
    out.write("    uint8_t flagCond; // 0=always, 1..32=flags bit, 33..64=flags2 bit\n")
    out.write("    uint16_t nameId;\n")
    out.write("};\n\n")

    out.write("struct TlCtorSpec {\n")
    out.write("    uint32_t ctor;\n")
    out.write("    uint32_t offset;\n")
    out.write("    uint16_t count;\n")
    out.write("    uint16_t nameIdx;\n")
    out.write("};\n\n")

    out.write("inline const char* const kTlFieldNames[] = {\n")
    for fn in field_names:
        safe = fn.replace("\\", "\\\\").replace('"', '\\"')
        out.write(f'    "{safe}",\n')
    out.write("};\n\n")

    out.write("inline const char* const kTlCtorNames[] = {\n")
    for ctor, start, cnt in entries:
        cname = ctors[ctor][0].replace("\\", "\\\\").replace('"', '\\"')
        out.write(f'    "{cname}",\n')
    out.write("};\n\n")

    out.write("inline const TlFieldOp kTlOps[] = {\n")
    for op_t, cond, fid in all_ops:
        out.write(f"    {{TL_OP_{op_t}, {cond}, {fid}}},\n")
    out.write("};\n\n")

    out.write("inline const TlCtorSpec kTlSpecs[] = {\n")
    for idx_e, (ctor, start, cnt) in enumerate(entries):
        out.write(f"    {{0x{ctor:08x}u, {start}u, {cnt}u, {idx_e}u}},\n")
    out.write("};\n\n")

    # Emit generic TL decoder
    out.write(r"""
struct TlVal {
    enum Kind : uint8_t { K_NONE = 0, K_I32, K_I64, K_F64, K_BOOL, K_STR, K_OBJ, K_VEC };
    Kind kind = K_NONE;
    uint32_t ctor = 0;
    int64_t i64 = 0;
    double f64 = 0.0;
    std::string str;
    std::vector<std::pair<uint16_t, TlVal>> fields;
    std::vector<TlVal> vec;

    const TlVal* get(const char* name) const {
        for (const auto& kv : fields) {
            if (std::strcmp(kTlFieldNames[kv.first], name) == 0) return &kv.second;
        }
        return nullptr;
    }
    int64_t getInt(const char* name, int64_t def = 0) const {
        const TlVal* v = get(name);
        if (!v) return def;
        if (v->kind == K_I32 || v->kind == K_I64) return v->i64;
        return def;
    }
    bool getBool(const char* name, bool def = false) const {
        const TlVal* v = get(name);
        if (!v) return def;
        if (v->kind == K_BOOL) return v->i64 != 0;
        return def;
    }
    std::string getStr(const char* name, const std::string& def = "") const {
        const TlVal* v = get(name);
        if (!v || v->kind != K_STR) return def;
        return v->str;
    }
    const TlVal* getObj(const char* name) const {
        const TlVal* v = get(name);
        if (!v || v->kind != K_OBJ) return nullptr;
        return v;
    }
    const std::vector<TlVal>* getVec(const char* name) const {
        const TlVal* v = get(name);
        if (!v || v->kind != K_VEC) return nullptr;
        return &v->vec;
    }
    bool flag(int bit) const { return (getInt("flags") & (1ULL << bit)) != 0; }
    bool flag2(int bit) const { return (getInt("flags2") & (1ULL << bit)) != 0; }
};

class TlDecoder {
public:
    TlDecoder(const uint8_t* data, size_t len) : data_(data), len_(len) {}

    bool readU32(uint32_t& out) {
        if (off_ + 4 > len_) return false;
        out = static_cast<uint32_t>(data_[off_]) |
              (static_cast<uint32_t>(data_[off_ + 1]) << 8) |
              (static_cast<uint32_t>(data_[off_ + 2]) << 16) |
              (static_cast<uint32_t>(data_[off_ + 3]) << 24);
        off_ += 4;
        return true;
    }

    bool readI64(int64_t& out) {
        if (off_ + 8 > len_) return false;
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(data_[off_ + i]) << (i * 8);
        off_ += 8;
        out = static_cast<int64_t>(v);
        return true;
    }

    bool readF64(double& out) {
        int64_t raw = 0;
        if (!readI64(raw)) return false;
        std::memcpy(&out, &raw, sizeof(out));
        return true;
    }

    bool readStr(std::string& out) {
        if (off_ >= len_) return false;
        size_t slen = data_[off_++];
        size_t hdr = 1;
        if (slen == 254) {
            if (off_ + 3 > len_) return false;
            slen = static_cast<size_t>(data_[off_]) |
                   (static_cast<size_t>(data_[off_ + 1]) << 8) |
                   (static_cast<size_t>(data_[off_ + 2]) << 16);
            off_ += 3;
            hdr = 4;
        }
        if (off_ + slen > len_) return false;
        out.assign(reinterpret_cast<const char*>(data_ + off_), slen);
        off_ += slen;
        size_t pad = (4 - ((hdr + slen) % 4)) % 4;
        if (off_ + pad > len_) return false;
        off_ += pad;
        return true;
    }

    bool decodeObject(TlVal& out, int depth = 0) {
        if (depth > 32) return false;
        uint32_t ctor = 0;
        if (!readU32(ctor)) return false;
        return decodeByCtor(ctor, out, depth);
    }

    bool decodeByCtor(uint32_t ctor, TlVal& out, int depth = 0) {
        out.kind = TlVal::K_OBJ;
        out.ctor = ctor;

        if (ctor == 0x997275b5u) { out.kind = TlVal::K_BOOL; out.i64 = 1; return true; }
        if (ctor == 0xbc799737u) { out.kind = TlVal::K_BOOL; out.i64 = 0; return true; }
        if (ctor == 0x56730eccu) { return true; } // null
        if (ctor == 0x1cb5c415u) {
            uint32_t cnt = 0;
            if (!readU32(cnt) || cnt > 4096) return false;
            out.kind = TlVal::K_VEC;
            out.vec.resize(cnt);
            for (uint32_t i = 0; i < cnt; ++i) {
                if (!decodeObject(out.vec[i], depth + 1)) return false;
            }
            return true;
        }

        const size_t specCount = sizeof(kTlSpecs) / sizeof(kTlSpecs[0]);
        auto it = std::lower_bound(kTlSpecs, kTlSpecs + specCount, ctor,
            [](const TlCtorSpec& s, uint32_t c) { return s.ctor < c; });
        if (it == kTlSpecs + specCount || it->ctor != ctor) {
            unknownCtor_ = ctor;
            failOff_ = off_;
            return false;
        }

        const char* curCtorName = kTlCtorNames[it->nameIdx];
        uint32_t flags = 0, flags2 = 0;
        for (uint16_t i = 0; i < it->count; ++i) {
            const TlFieldOp& op = kTlOps[it->offset + i];
            if (op.flagCond > 0) {
                if (op.flagCond <= 32) {
                    if ((flags & (1u << (op.flagCond - 1))) == 0) continue;
                } else {
                    if ((flags2 & (1u << (op.flagCond - 33))) == 0) continue;
                }
            }

            TlVal val;
            bool ok = true;
            switch (op.op) {
                case TL_OP_FLAGS: {
                    uint32_t v = 0;
                    if (!readU32(v)) ok = false;
                    else { flags = v; val.kind = TlVal::K_I32; val.i64 = static_cast<int32_t>(v); }
                    break;
                }
                case TL_OP_FLAGS2: {
                    uint32_t v = 0;
                    if (!readU32(v)) ok = false;
                    else { flags2 = v; val.kind = TlVal::K_I32; val.i64 = static_cast<int32_t>(v); }
                    break;
                }
                case TL_OP_I32: {
                    uint32_t v = 0;
                    if (!readU32(v)) ok = false;
                    else { val.kind = TlVal::K_I32; val.i64 = static_cast<int32_t>(v); }
                    break;
                }
                case TL_OP_I64: {
                    if (!readI64(val.i64)) ok = false;
                    else val.kind = TlVal::K_I64;
                    break;
                }
                case TL_OP_F64: {
                    if (!readF64(val.f64)) ok = false;
                    else val.kind = TlVal::K_F64;
                    break;
                }
                case TL_OP_BOOL: {
                    uint32_t b = 0;
                    if (!readU32(b)) ok = false;
                    else { val.kind = TlVal::K_BOOL; val.i64 = (b == 0x997275b5u) ? 1 : 0; }
                    break;
                }
                case TL_OP_STR:
                case TL_OP_BYTES: {
                    if (!readStr(val.str)) ok = false;
                    else val.kind = TlVal::K_STR;
                    break;
                }
                case TL_OP_OBJ: {
                    if (!decodeObject(val, depth + 1)) ok = false;
                    break;
                }
                case TL_OP_VEC_OBJ: {
                    uint32_t vc = 0, cnt = 0;
                    if (!readU32(vc) || vc != 0x1cb5c415u || !readU32(cnt) || cnt > 4096) { ok = false; break; }
                    val.kind = TlVal::K_VEC;
                    val.vec.resize(cnt);
                    for (uint32_t k = 0; k < cnt; ++k) {
                        if (!decodeObject(val.vec[k], depth + 1)) {
                            if (failTrace_.size() < 120) failTrace_ = "[" + std::to_string(k) + "]" + (failTrace_.empty() ? "" : ("." + failTrace_));
                            ok = false; break;
                        }
                    }
                    break;
                }
                case TL_OP_VEC_I32: {
                    uint32_t vc = 0, cnt = 0;
                    if (!readU32(vc) || vc != 0x1cb5c415u || !readU32(cnt) || cnt > 4096) { ok = false; break; }
                    val.kind = TlVal::K_VEC;
                    val.vec.resize(cnt);
                    for (uint32_t k = 0; k < cnt; ++k) {
                        uint32_t iv = 0;
                        if (!readU32(iv)) { ok = false; break; }
                        val.vec[k].kind = TlVal::K_I32;
                        val.vec[k].i64 = static_cast<int32_t>(iv);
                    }
                    break;
                }
                case TL_OP_VEC_I64: {
                    uint32_t vc = 0, cnt = 0;
                    if (!readU32(vc) || vc != 0x1cb5c415u || !readU32(cnt) || cnt > 4096) { ok = false; break; }
                    val.kind = TlVal::K_VEC;
                    val.vec.resize(cnt);
                    for (uint32_t k = 0; k < cnt; ++k) {
                        if (!readI64(val.vec[k].i64)) { ok = false; break; }
                        val.vec[k].kind = TlVal::K_I64;
                    }
                    break;
                }
                case TL_OP_VEC_STR:
                case TL_OP_VEC_BYTES: {
                    uint32_t vc = 0, cnt = 0;
                    if (!readU32(vc) || vc != 0x1cb5c415u || !readU32(cnt) || cnt > 4096) { ok = false; break; }
                    val.kind = TlVal::K_VEC;
                    val.vec.resize(cnt);
                    for (uint32_t k = 0; k < cnt; ++k) {
                        if (!readStr(val.vec[k].str)) { ok = false; break; }
                        val.vec[k].kind = TlVal::K_STR;
                    }
                    break;
                }
            }
            if (!ok) {
                if (failTrace_.size() < 120) {
                    std::string step = std::string(curCtorName) + "." + kTlFieldNames[op.nameId];
                    failTrace_ = failTrace_.empty() ? step : (step + " -> " + failTrace_);
                }
                return false;
            }
            if (op.nameId != 0) {
                out.fields.emplace_back(op.nameId, std::move(val));
            }
        }
        return true;
    }

    uint32_t unknownCtor() const { return unknownCtor_; }
    size_t offset() const { return off_; }
    size_t failOff() const { return failOff_; }
    const std::string& failTrace() const { return failTrace_; }

private:
    const uint8_t* data_;
    size_t len_;
    size_t off_ = 0;
    uint32_t unknownCtor_ = 0;
    size_t failOff_ = 0;
    std::string failTrace_;
};
""")

print(f"Generated {OUT_HPP}: {len(entries)} constructors, {len(all_ops)} ops, {len(field_names)} field names")
