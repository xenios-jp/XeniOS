/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/patcher/patch_asm.h"

#include <bit>
#include <cmath>
#include <limits>
#include <regex>

#include "third_party/fmt/include/fmt/format.h"

namespace xe {
namespace patcher {
namespace {

// Field, Spelling, kFields, kSpellings and the number, float, ha/lo, d(rA),
// code and place-number forms of the repository's patch.py, written by
// tools/build/patch_asm_table.py.
#include "patch_asm_table.inc"

const std::regex kPlace("([A-Za-z_][A-Za-z0-9_.]*)?((?:[+-]" + kPlaceNumber +
                        ")*)");
const std::regex kTerm("[+-]" + kPlaceNumber);
const std::regex kDifference(R"((.+?[^+-])-([A-Za-z_][A-Za-z0-9_]*))");
const std::regex kLine(
    R"(\s*(?:([A-Za-z_][A-Za-z0-9_.]*):)?\s*(\S*)\s*(.*?)\s*)");
const std::regex kHex(R"([0-9A-Fa-f?\s]+)");

struct AsmError {
  std::string why;
};
[[noreturn]] void Fail(std::string why) { throw AsmError{std::move(why)}; }

std::string Strip(const std::string& s) {
  return std::regex_replace(s, std::regex(R"(^\s+|\s+$)"), "");
}

std::string NoSpaces(std::string s) { return std::erase(s, ' '), s; }

int64_t Number(const std::string& text) {
  std::smatch m;
  const std::string t = Strip(text);
  const bool hex = std::regex_match(t, m, kNumber) && m[2].length() > 1 &&
                   (m.str(2)[1] | 0x20) == 'x';
  const int64_t v = m.empty() ? -1 : std::stoll(m[2], nullptr, hex ? 16 : 10);
  if (v < 0 || v > 0xFFFFFFFF) {
    Fail("not a number: " + t);
  }
  return m[1].length() ? -v : v;
}

int64_t Range(int64_t v, int64_t lo, int64_t hi, std::string_view what) {
  if (v < lo || v > hi) {
    Fail(fmt::format("{} {} out of range", what, v));
  }
  return v;
}

// A symbol of the file (empty for a plain address) plus an offset.
struct Place {
  std::string base;
  int64_t off = 0;
  std::string Text() const {
    return base.empty() ? fmt::format("0x{:08X}", uint32_t(off))
                        : base + (off ? fmt::format("{:+#x}", off) : "");
  }
};
using Labels = std::map<std::string, int64_t, std::less<>>;

// "name", "name+0x10-4", "0x82001000" or a label of the block.
Place ParsePlace(const std::string& text, const Labels& labels = {},
                 const Place& block = {}) {
  const std::string t = NoSpaces(text);
  std::smatch m;
  if (static const std::regex kAddress(kPlaceNumber);
      std::regex_match(t, kAddress)) {
    return {"", Number(t)};
  }
  if (!std::regex_match(t, m, kPlace) || t.empty()) {
    Fail("not a place: " + t);
  }
  Place place{m[1], 0};
  const std::string terms = m[2];
  for (std::sregex_iterator it(terms.begin(), terms.end(), kTerm), end;
       it != end; ++it) {
    const std::string term = it->str();
    place.off += Number(term.substr(term[0] == '+'));
    if (std::abs(place.off) > 0xFFFFFFFF) {
      Fail("not a place: " + t);
    }
  }
  const auto label = labels.find(place.base);
  return label == labels.end()
             ? place
             : Place{block.base, block.off + label->second + place.off};
}

bool IsHex(char c) { return std::isxdigit(uint8_t(c)) != 0; }

// A number, the same rule as the repository's ppc.py: decimal (at most 10
// digits) or 0x hex (at most 8), optionally negative, no larger than
// 0xFFFFFFFF either way.
constexpr int64_t kMaxNumber = 0xFFFFFFFF;
std::optional<int64_t> ParseInt(std::string_view text) {
  text = Trim(text);
  const bool negative = text.starts_with('-');
  if (negative) {
    text.remove_prefix(1);
  }
  if (m[2].length() > 2 || std::stoi(m[2]) > (kind == 'c' ? 7 : 31)) {
    Fail("no register " + text);
  }
  return uint32_t(std::stoi(m[2]));
}

struct Word {
  uint32_t word = 0;
  std::string reloc, target;  // b, bl, ha or lo, filled in at load.
};

uint32_t Put(std::string_view name, int64_t v) {
  const Field& f = *std::ranges::find(kFields, name, &Field::name);
  return (uint32_t(v) & ((1u << f.width) - 1)) << f.shift;
}

uint32_t Register(char kind, std::string_view raw) {
  const std::string_view text = Trim(raw);
  const std::string_view prefix = kind == 'r' ? "r" : kind == 'f' ? "f" : "cr";
  const char* what = kind == 'r'   ? "register"
                     : kind == 'f' ? "float register"
                                   : "cr field";
  if (!text.starts_with(prefix) || text.size() == prefix.size() ||
      !std::ranges::all_of(text.substr(prefix.size()),
                           [](char c) { return std::isdigit(uint8_t(c)); }) ||
      (kind == 'c' && text.size() != 3)) {
    throw AsmError{fmt::format("expected a {}: {}", what, text)};
  }
  uint64_t number = 0;
  for (char c : text.substr(prefix.size())) {
    number = std::min<uint64_t>(number * 10 + (c - '0'), 1000);
  }
  if (number > (kind == 'c' ? 7u : 31u)) {
    throw AsmError{fmt::format("no register {}", text)};
  }
  return uint32_t(number);
}

int64_t InRange(int64_t value, int64_t lo, int64_t hi, std::string_view what) {
  if (value < lo || value > hi) {
    throw AsmError{fmt::format("{} {} out of range", what, value)};
  }
  return value;
}

// "ha(x)" or "lo(x)": which, and x.
std::optional<std::pair<std::string, std::string>> Half(const std::string& t) {
  if (t.size() > 4 && (t.starts_with("ha(") || t.starts_with("lo(")) &&
      t.back() == ')') {
    return std::pair{t.substr(0, 2), t.substr(3, t.size() - 4)};
  }
  return std::nullopt;
}

std::vector<std::string> SplitOperands(std::string_view text) {
  std::vector<std::string> out;
  int depth = 0;
  std::string current;
  for (char c : text) {
    if (c == '(') {
      ++depth;
    } else if (c == ')') {
      --depth;
    }
    if (c == ',' && depth == 0) {
      out.emplace_back(Trim(current));
      current.clear();
    } else {
      current += c;
    }
  }
  if (!Trim(current).empty()) {
    out.emplace_back(Trim(current));
  }
  return out;
}

std::vector<std::string> Words(std::string_view text) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && text[i] == ' ') {
      ++i;
    }
    size_t j = i;
    while (j < text.size() && text[j] != ' ') {
      ++j;
    }
    if (j > i) {
      out.emplace_back(text.substr(i, j - i));
    }
    i = j;
  }
  return out;
}

AsmWord Encode(const Spelling& spelling, const std::vector<std::string>& args,
               const AsmPlace& pc, const std::map<std::string, int64_t>& labels,
               const AsmPlace& block) {
  std::vector<std::string> ops = Words(spelling.operands);
  size_t required = 0;
  for (const std::string& op : ops) {
    required += !op.ends_with('?');
  }
  if (args.size() < required || args.size() > ops.size()) {
    Fail(fmt::format(
        "{} takes {} operand(s){}", s.name, required,
        required < ops.size() ? fmt::format(" or {}", ops.size()) : ""));
  }
  if (args.size() < ops.size()) {
    std::erase_if(ops, [](const std::string& op) { return op.ends_with('?'); });
  }
  Word w{s.bits};
  auto half = [&](const std::string& t) {  // ha(place) or lo(place)
    std::smatch m, d;
    if (!std::regex_match(t, m, kHalf)) {
      return false;
    }
    w.reloc = m[1];
    const std::string inside = m[2];
    w.target = w.reloc == "lo" && std::regex_match(inside, d, kDifference)
                   ? ParsePlace(d[1], labels, start).Text() + "-" + d[2].str()
                   : ParsePlace(inside, labels, start).Text();
    return true;
  };
  for (size_t i = 0; i < ops.size(); ++i) {
    const std::string op = ops[i].substr(0, ops[i].find('?'));
    const std::string& a = args[i];
    const std::string compact = NoSpaces(a);
    const auto field = std::ranges::find(kFields, op, &Field::name);
    std::smatch m;
    if (const size_t eq = op.find('='); eq != std::string::npos) {
      const uint32_t v = Reg('r', a);
      w.word |= Put(op.substr(0, eq), v) | Put(op.substr(eq + 1), v);
    } else if (field != std::end(kFields)) {
      if (field->kind == 'n' || field->kind == 's') {
        if (!(op.ends_with("imm") && half(compact))) {
          w.word |= Put(op, field->kind == 's'
                                ? Range(Number(a), -0x8000, 0x7FFF, "immediate")
                                : Range(Number(a), op == "uimm" ? -0x8000 : 0,
                                        (1 << field->width) - 1, op));
        }
      } else {
        w.word |= Put(op, Reg(field->kind, a));
      }
    } else if (op == "crfBI") {
      w.word |= Reg('c', a) << 18;
    } else if (op == "d(rA)" || op == "ds(rA)") {
      if (!std::regex_match(compact, m, kMemory)) {
        Fail("expected d(rA): " + a);
      }
      w.word |= Reg('r', m[2]) << 16;
      if (half(m[1])) {
        if (op == "ds(rA)") {
          Fail("ha()/lo() in a DS-form offset");
        }
        continue;
      }
      const int64_t d =
          m[1].length() ? Range(Number(m[1]), -0x8000, 0x7FFF, "offset") : 0;
      if (op == "ds(rA)" && (d & 3)) {
        Fail("offset not a multiple of 4");
      }
      w.word |= uint32_t(d) & (op == "d(rA)" ? 0xFFFF : 0xFFFC);
    } else if (op == "bd" || op == "li") {
      const Place t = ParsePlace(a, labels, start);
      const int64_t delta = t.off - pc.off;
      const int64_t reach = op == "bd" ? 0x8000 : 0x2000000;
      if (s.name == "ba" || s.name == "bla") {
        if (!t.base.empty()) {
          Fail("ba/bla take an address");
        }
        if (t.off < 0 || (t.off & 3) ||
            (t.off >= 0x02000000 && t.off < 0xFE000000)) {
          Fail("ba/bla can't reach " + a);
        }
        w.word |= uint32_t(t.off) & 0x03FFFFFC;
      } else if (t.base == pc.base) {
        if ((delta & 3) || delta < -reach || delta >= reach) {
          Fail("branch out of reach: " + a);
        }
        w.word |= uint32_t(delta) & uint32_t(reach * 2 - 4);
      } else if (op == "li") {
        w.reloc = w.word & 1 ? "bl" : "b";
        w.target = t.Text();
      } else {
        Fail("a conditional branch can only go to its own block's base: " + a);
      }
    } else if (op == "spr") {
      const std::string name = Strip(a);
      const int64_t v = name == "lr"    ? 8
                        : name == "ctr" ? 9
                        : name == "xer" ? 1
                                        : Range(Number(a), 0, 1023, "spr");
      w.word |= uint32_t((v & 0x1F) << 16 | (v >> 5) << 11);
    } else if (op == "sh6" || op == "mb6") {
      const int64_t v = Range(Number(a), 0, 63, op);
      w.word |= uint32_t(op == "sh6" ? (v & 0x1F) << 11 | (v >> 5) << 1
                                     : (v & 0x1F) << 6 | (v >> 5) << 5);
    } else if (op.starts_with("n:")) {
      // slwi, srwi and sldi: rlwinm or rldicr with a shift n.
      const int64_t n =
          Range(Number(a), op == "n:srwi", op == "n:sldi" ? 63 : 31, "shift");
      const int64_t me = 63 - n;
      w.word |=
          uint32_t(op == "n:slwi"   ? n << 11 | (31 - n) << 1
                   : op == "n:srwi" ? (32 - n) % 32 << 11 | n << 6 | 31 << 1
                                    : (n & 0x1F) << 11 | (n >> 5) << 1 |
                                          (me & 0x1F) << 6 | (me >> 5) << 5);
    } else {
      Fail("operand " + op);
    }
  }
  return w;
}

// The words of the PowerPC text of a block that starts at |start|: one
// instruction a line, `label:`, `# comment`, `.long` and `.float`.
std::vector<Word> Assemble(const std::string& text, const Place& start) {
  struct Line {
    size_t number;
    std::string name;
    std::vector<std::string> args;
  };
  static const std::regex kNewline("\n");
  const std::vector<std::string> lines(
      std::sregex_token_iterator(text.begin(), text.end(), kNewline, -1), {});
  // Labels first: a line is a word, or a directive's values.
  Labels labels;
  std::vector<Line> parsed;
  int64_t words = 0;
  for (size_t i = 0; i < lines.size(); ++i) {
    const std::string code = lines[i].substr(0, lines[i].find('#'));
    std::smatch m;
    if (!std::regex_match(code, kPlain) || !std::regex_match(code, m, kLine)) {
      Fail(fmt::format("line {}: only ASCII outside a comment", i + 1));
    }
    if (m[1].matched && !labels.emplace(m[1], words * 4).second) {
      Fail(fmt::format("line {}: label {} twice", i + 1, m[1].str()));
    }
    if (!m[2].length()) {
      continue;
    }
    Line line{i + 1, m[2], {}};
    std::string arg, rest = m[3];
    for (size_t k = 0, depth = 0; k <= rest.size(); ++k) {
      if (k < rest.size() && (rest[k] != ',' || depth)) {
        depth += rest[k] == '(' ? 1 : rest[k] == ')' ? -1 : 0;
        arg += rest[k];
      } else if (k < rest.size() || !Strip(arg).empty()) {
        line.args.push_back(Strip(arg));
        arg.clear();
      }
    }
    words += line.name.starts_with('.') ? int64_t(line.args.size()) : 1;
    parsed.push_back(std::move(line));
  }
  std::vector<Word> out;
  for (const Line& line : parsed) {
    const Place pc{start.base, start.off + int64_t(out.size()) * 4};
    try {
      if (line.name.starts_with('.')) {
        if ((line.name != ".long" && line.name != ".float") ||
            line.args.empty()) {
          Fail(line.args.empty() ? line.name + " needs a value"
                                 : "unknown directive " + line.name);
        }
        for (const std::string& a : line.args) {
          const bool real = std::regex_match(a, kFloat);
          const double d = real ? std::strtod(a.c_str(), nullptr) : 0;
          if (line.name == ".long") {
            out.push_back({uint32_t(
                Range(Number(a), -(1ll << 31), 0xFFFFFFFF, ".long"))});
          } else if (!real || std::abs(d) > std::numeric_limits<float>::max()) {
            Fail("not a float: " + Strip(a));
          } else {
            out.push_back({std::bit_cast<uint32_t>(float(d))});
          }
        }
        continue;
      }
      auto s = std::ranges::find(kSpellings, line.name, &Spelling::name);
      if (s == std::end(kSpellings)) {
        Fail("unknown instruction " + line.name);
      }
      for (;; ++s) {
        try {
          out.push_back(EncodeOne(*s, line.args, pc, labels, start));
          break;
        } catch (const AsmError&) {
          if (s + 1 == std::end(kSpellings) || s[1].name != line.name) {
            throw;
          }
        }
      }
    } catch (const AsmError& e) {
      Fail(fmt::format("line {}: {}: {}", line.number,
                       Strip(lines[line.number - 1]), e.why));
    }
  }
  return out;
}

// Each word's expect as eight hex digits, ?? for a byte that may be anything,
// or empty for none.
std::vector<std::string> Expects(const toml::table& block, size_t n,
                                 const Place& at) {
  const toml::node* node = block.get("expect");
  const auto text = node ? node->value_exact<std::string>() : std::nullopt;
  std::string hex = text ? *text : "";
  std::erase_if(hex, [](char c) { return std::isspace(c); });
  if (!node) {
    return std::vector<std::string>(n);
  } else if (const auto number = node->value_exact<int64_t>()) {
    if (n != 1) {
      Fail("a number as expect is for a block of one word");
    }
    hex = fmt::format(
        "{:08X}", uint32_t(Range(*number, -(1ll << 31), 0xFFFFFFFF, "expect")));
  } else if (!text) {
    Fail("expect is \"zeros\", hex bytes or assembly");
  } else if (hex == "zeros") {
    hex = std::string(8 * n, '0');
  } else if (!std::regex_match(*text, kHex) || hex.size() != 8 * n) {
    hex.clear();
    for (const Word& word : Assemble(*text, at)) {
      hex +=
          word.reloc.empty() ? fmt::format("{:08X}", word.word) : "relocated";
    }
    if (hex.size() != 8 * n || hex.find('r') != std::string::npos) {
      Fail(fmt::format("expect has {} word(s) for a block of {}",
                       (hex.size() + 7) / 8, n));
    }
  }
  if (std::regex_search(hex, std::regex(R"(^(..)*(\?[^?]|[^?]\?))"))) {
    Fail("expect: ?? stands for a whole byte");
  }
  std::vector<std::string> out(n);
  for (size_t i = 0; i < hex.size(); i += 8) {
    out[i / 8] = hex.substr(i, 8);
  }
  return out;
}

}  // namespace

bool ExpandAsmBlocks(toml::table& patch, std::string* error) {
  // Edits a copy of the patch: an error leaves it half done.
  patch.insert("be32", toml::array());
  toml::array* be32 = patch["be32"].as_array();
  const toml::array* blocks = patch["asm"].as_array();
  for (size_t b = 0; !blocks || b < blocks->size(); ++b) {
    const toml::table* block = blocks ? (*blocks)[b].as_table() : nullptr;
    const toml::node* at = block ? block->get("at") : nullptr;
    try {
      if (!block || !be32) {
        Fail("asm is a list of blocks and be32 a list of entries");
      }
      for (auto&& [key, value] : *block) {
        if (!std::regex_match(std::string(key.str()),
                              std::regex("at|code|expect|builds|edram"))) {
          Fail(fmt::format("unknown key {}", key.str()));
        }
      }
      const auto code = (*block)["code"].value_exact<std::string>();
      if (!at || (!at->is_integer() && !at->is_string()) || !code) {
        Fail(at && (at->is_integer() || at->is_string()) ? "it has no code"
                                                         : "it has no at");
      }
      const Place place = at->is_string()
                              ? ParsePlace(at->value_or(std::string()))
                              : Place{"", Range(at->value_or(int64_t(0)), 0,
                                                0xFFFFFFFF, "address")};
      const std::vector<Word> words = Assemble(*code, place);
      const std::vector<std::string> expects =
          Expects(*block, words.size(), place);
      for (size_t i = 0; i < words.size(); ++i) {
        const Place p{place.base, place.off + 4 * int64_t(i)};
        toml::table entry{{"value", int64_t(words[i].word)}};
        p.base.empty() ? entry.insert("address", p.off)
                       : entry.insert("address", p.Text());
        if (!words[i].reloc.empty()) {
          entry.insert(words[i].reloc, words[i].target);
        }
        const std::string& x = expects[i];
        if (x.find('?') != std::string::npos) {
          entry.insert("expect",
                       std::regex_replace(x, std::regex("(..)(?!$)"), "$1 "));
        } else if (!x.empty()) {
          entry.insert("expect", int64_t(std::stoul(x, nullptr, 16)));
        }
        for (const char* key : {"builds", "edram"}) {
          if (const toml::node* value = block->get(key)) {
            entry.insert(key, *value);
          }
        }
        be32->push_back(std::move(entry));
      }
    } catch (const AsmError& e) {
      *error = fmt::format(
          "block at {}: {}",
          at && at->is_string()
              ? at->value_or(std::string())
              : fmt::format("0x{:08X}", at ? at->value_or(int64_t(0)) : 0),
          e.why);
      return false;
    }
  }
  patch.erase("asm");
  return true;
}

}  // namespace patcher
}  // namespace xe
