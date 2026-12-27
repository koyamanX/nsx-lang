// SPDX-License-Identifier: Apache-2.0
#include "nsx/LSP/Json.h"

#include "nsx/Frontend/Diagnostic.h"

#include <array>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstddef> // IWYU pragma: keep
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace nsx::lsp {

JsonValue JsonValue::array(ArrayType items) {
  JsonValue v;
  v.kind_ = Kind::Array;
  v.arrVal_ = std::move(items);
  return v;
}

JsonValue JsonValue::object(ObjectType fields) {
  JsonValue v;
  v.kind_ = Kind::Object;
  v.objVal_ = std::move(fields);
  return v;
}

bool JsonValue::asBool(bool fallback) const {
  return kind_ == Kind::Bool ? boolVal_ : fallback;
}

int64_t JsonValue::asInt(int64_t fallback) const {
  if (kind_ == Kind::Int)
    return intVal_;
  if (kind_ == Kind::Double) {
    constexpr double kMinI64 = -9223372036854775808.0;
    constexpr double kUpperExclI64 = 9223372036854775808.0;
    if (std::isfinite(doubleVal_) && doubleVal_ >= kMinI64 &&
        doubleVal_ < kUpperExclI64) {
      return static_cast<int64_t>(doubleVal_);
    }
  }
  return fallback;
}

double JsonValue::asDouble(double fallback) const {
  if (kind_ == Kind::Double)
    return doubleVal_;
  if (kind_ == Kind::Int)
    return static_cast<double>(intVal_);
  return fallback;
}

std::string_view JsonValue::asString(std::string_view fallback) const {
  return kind_ == Kind::String ? std::string_view(strVal_) : fallback;
}

void JsonValue::push(JsonValue item) {
  if (kind_ != Kind::Array) {
    kind_ = Kind::Array;
    arrVal_.clear();
  }
  arrVal_.push_back(std::move(item));
}

void JsonValue::set(std::string key, JsonValue val) {
  if (kind_ != Kind::Object) {
    kind_ = Kind::Object;
    objVal_.clear();
  }
  for (auto &kv : objVal_) {
    if (kv.first == key) {
      kv.second = std::move(val);
      return;
    }
  }
  objVal_.emplace_back(std::move(key), std::move(val));
}

const JsonValue *JsonValue::find(std::string_view key) const {
  if (kind_ != Kind::Object)
    return nullptr;
  for (const auto &kv : objVal_) {
    if (kv.first == key)
      return &kv.second;
  }
  return nullptr;
}

namespace {

constexpr unsigned kMaxJsonDepth = 128;

void appendUtf8Codepoint(uint32_t cp, std::string &out) {
  if (cp > 0x10FFFFU)
    return;
  unsigned tailCount = (cp > 0x7FU) + (cp > 0x7FFU) + (cp > 0xFFFFU);
  if (tailCount == 0) {
    out.push_back(static_cast<char>(cp));
    return;
  }
  unsigned leadPrefix = (0xF0U << (3U - tailCount)) & 0xFFU;
  out.push_back(
      static_cast<char>(leadPrefix | (cp >> (tailCount * 6U))));
  while (tailCount > 0) {
    --tailCount;
    out.push_back(
        static_cast<char>(0x80U | ((cp >> (tailCount * 6U)) & 0x3FU)));
  }
}

bool parseFourHexDigits(std::string_view src, size_t pos, uint32_t &outVal) {
  if (pos + 4 > src.size())
    return false;
  uint32_t acc = 0;
  for (size_t i = 0; i < 4; ++i) {
    auto ch = static_cast<unsigned char>(src[pos + i]);
    if (!std::isxdigit(ch))
      return false;
    uint32_t digit = 0;
    if (ch >= '0' && ch <= '9')
      digit = static_cast<uint32_t>(ch - '0');
    else
      digit = static_cast<uint32_t>((std::tolower(ch) - 'a') + 10);
    acc = (acc << 4U) | digit;
  }
  outVal = acc;
  return true;
}

class JsonParser {
public:
  JsonParser(std::string_view src, std::string &err) : src_(src), err_(err) {}

  bool parseRoot(JsonValue &out) {
    skipWs();
    if (!parseValue(out, 0))
      return false;
    skipWs();
    if (pos_ != src_.size())
      return fail("unexpected trailing characters after JSON value");
    return true;
  }

private:
  std::string_view src_;
  size_t pos_ = 0;
  std::string &err_;

  bool fail(std::string_view msg) {
    err_ = "JSON parse error at offset " + std::to_string(pos_) + ": ";
    err_.append(msg);
    return false;
  }

  void skipWs() {
    while (pos_ < src_.size()) {
      char c = src_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
        ++pos_;
      else
        break;
    }
  }

  bool consumeKeyword(std::string_view kw) {
    if (src_.substr(pos_, kw.size()) != kw)
      return false;
    pos_ += kw.size();
    return true;
  }

  bool parseValue(JsonValue &out, unsigned depth) {
    if (depth > kMaxJsonDepth)
      return fail("maximum JSON nesting depth exceeded");
    skipWs();
    if (pos_ >= src_.size())
      return fail("unexpected end of JSON input");

    char c = src_[pos_];
    if (c == '"') {
      std::string s;
      if (!parseString(s))
        return false;
      out = JsonValue(std::move(s));
      return true;
    }
    if (c == '{')
      return parseObject(out, depth + 1);
    if (c == '[')
      return parseArray(out, depth + 1);
    if (c == 't') {
      if (!consumeKeyword("true"))
        return fail("invalid literal");
      out = JsonValue(true);
      return true;
    }
    if (c == 'f') {
      if (!consumeKeyword("false"))
        return fail("invalid literal");
      out = JsonValue(false);
      return true;
    }
    if (c == 'n') {
      if (!consumeKeyword("null"))
        return fail("invalid literal");
      out = JsonValue(nullptr);
      return true;
    }
    if (c == '-' || (c >= '0' && c <= '9'))
      return parseNumber(out);
    return fail("unexpected token");
  }

  bool parseUnicodeEscape(std::string &out) {
    uint32_t cp = 0;
    if (!parseFourHexDigits(src_, pos_, cp))
      return fail("invalid \\uXXXX escape");
    pos_ += 4;
    if (cp >= 0xD800U && cp <= 0xDBFFU) {
      if (pos_ + 6 > src_.size() || src_[pos_] != '\\' ||
          src_[pos_ + 1] != 'u') {
        return fail("unpaired high UTF-16 surrogate");
      }
      uint32_t low = 0;
      if (!parseFourHexDigits(src_, pos_ + 2, low) || low < 0xDC00U ||
          low > 0xDFFFU) {
        return fail("invalid low UTF-16 surrogate");
      }
      pos_ += 6;
      cp = 0x10000U + (((cp - 0xD800U) << 10U) | (low - 0xDC00U));
    } else if (cp >= 0xDC00U && cp <= 0xDFFFU) {
      return fail("unpaired low UTF-16 surrogate");
    }
    appendUtf8Codepoint(cp, out);
    return true;
  }

  bool parseEscape(std::string &out) {
    if (pos_ >= src_.size())
      return fail("unterminated string escape");
    char esc = src_[pos_++];
    if (esc == 'u')
      return parseUnicodeEscape(out);
    static constexpr std::array<std::pair<char, char>, 8> kEscapes = {{
        {'"', '"'},
        {'\\', '\\'},
        {'/', '/'},
        {'b', '\b'},
        {'f', '\f'},
        {'n', '\n'},
        {'r', '\r'},
        {'t', '\t'},
    }};
    for (const auto &kv : kEscapes) {
      if (kv.first == esc) {
        out.push_back(kv.second);
        return true;
      }
    }
    return fail("unsupported escape sequence");
  }

  bool parseString(std::string &out) {
    ++pos_; // consume opening '"'
    out.clear();
    while (pos_ < src_.size()) {
      auto ch = static_cast<unsigned char>(src_[pos_++]);
      if (ch == '"')
        return true;
      if (ch == '\\') {
        if (!parseEscape(out))
          return false;
        continue;
      }
      if (ch < 0x20U)
        return fail("unescaped control character in string");
      out.push_back(static_cast<char>(ch));
    }
    return fail("unterminated string literal");
  }

  bool scanDigits() {
    if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9')
      return false;
    while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9')
      ++pos_;
    return true;
  }

  bool scanNumberChars(bool &isFloatOut) {
    isFloatOut = false;
    if (src_[pos_] == '-')
      ++pos_;
    if (pos_ >= src_.size())
      return fail("incomplete number");
    if (src_[pos_] == '0') {
      ++pos_;
      if (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9')
        return fail("leading zeros are not allowed in JSON numbers");
    } else if (!scanDigits()) {
      return fail("expected digits in number");
    }
    if (pos_ < src_.size() && src_[pos_] == '.') {
      isFloatOut = true;
      ++pos_;
      if (!scanDigits())
        return fail("expected fractional digits after '.'");
    }
    if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
      isFloatOut = true;
      ++pos_;
      if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-'))
        ++pos_;
      if (!scanDigits())
        return fail("expected exponent digits");
    }
    return true;
  }

  bool parseNumber(JsonValue &out) {
    size_t start = pos_;
    bool isFloat = false;
    if (!scanNumberChars(isFloat))
      return false;

    std::string token(src_.substr(start, pos_ - start));
    if (!isFloat) {
      errno = 0;
      char *endPtr = nullptr;
      long long iv = std::strtoll(token.c_str(), &endPtr, 10);
      if (errno == 0 && endPtr == token.c_str() + token.size()) {
        out = JsonValue(static_cast<int64_t>(iv));
        return true;
      }
    }
    errno = 0;
    char *endPtr = nullptr;
    double dv = std::strtod(token.c_str(), &endPtr);
    if (errno != 0 || endPtr != token.c_str() + token.size() ||
        !std::isfinite(dv)) {
      return fail("number out of range");
    }
    out = JsonValue(dv);
    return true;
  }

  bool parseArray(JsonValue &out, unsigned depth) {
    ++pos_; // '['
    JsonValue arr = JsonValue::array();
    skipWs();
    if (pos_ < src_.size() && src_[pos_] == ']') {
      ++pos_;
      out = std::move(arr);
      return true;
    }
    while (true) {
      JsonValue elem;
      if (!parseValue(elem, depth))
        return false;
      arr.push(std::move(elem));
      skipWs();
      if (pos_ >= src_.size())
        return fail("unterminated array");
      if (src_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (src_[pos_] == ']') {
        ++pos_;
        out = std::move(arr);
        return true;
      }
      return fail("expected ',' or ']' in array");
    }
  }

  bool parseObject(JsonValue &out, unsigned depth) {
    ++pos_; // '{'
    JsonValue obj = JsonValue::object();
    skipWs();
    if (pos_ < src_.size() && src_[pos_] == '}') {
      ++pos_;
      out = std::move(obj);
      return true;
    }
    while (true) {
      skipWs();
      if (pos_ >= src_.size() || src_[pos_] != '"')
        return fail("expected string key in object");
      std::string key;
      if (!parseString(key))
        return false;
      skipWs();
      if (pos_ >= src_.size() || src_[pos_] != ':')
        return fail("expected ':' after object key");
      ++pos_;
      JsonValue val;
      if (!parseValue(val, depth))
        return false;
      obj.set(std::move(key), std::move(val));
      skipWs();
      if (pos_ >= src_.size())
        return fail("unterminated object");
      if (src_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (src_[pos_] == '}') {
        ++pos_;
        out = std::move(obj);
        return true;
      }
      return fail("expected ',' or '}' in object");
    }
  }
};

void writeSerializedJson(std::ostringstream &os, const JsonValue &val) {
  switch (val.kind()) {
  case JsonValue::Kind::Null:
    os << "null";
    return;
  case JsonValue::Kind::Bool:
    os << (val.asBool() ? "true" : "false");
    return;
  case JsonValue::Kind::Int:
    os << val.asInt();
    return;
  case JsonValue::Kind::Double: {
    double dv = val.asDouble();
    if (std::isfinite(dv)) {
      std::ostringstream numOs;
      numOs << std::setprecision(std::numeric_limits<double>::max_digits10)
            << dv;
      os << numOs.str();
    } else {
      os << "null";
    }
    return;
  }
  case JsonValue::Kind::String:
    os << '"' << nsx::fe::jsonEscape(val.strVal()) << '"';
    return;
  case JsonValue::Kind::Array: {
    os << '[';
    const auto &items = val.asArray();
    for (size_t i = 0; i < items.size(); ++i) {
      if (i > 0)
        os << ',';
      writeSerializedJson(os, items[i]);
    }
    os << ']';
    return;
  }
  case JsonValue::Kind::Object: {
    os << '{';
    const auto &fields = val.asObject();
    for (size_t i = 0; i < fields.size(); ++i) {
      if (i > 0)
        os << ',';
      os << '"' << nsx::fe::jsonEscape(fields[i].first) << "\":";
      writeSerializedJson(os, fields[i].second);
    }
    os << '}';
    return;
  }
  }
}

} // namespace

bool parseJson(std::string_view input, JsonValue &out, std::string &errOut) {
  errOut.clear();
  JsonParser parser(input, errOut);
  return parser.parseRoot(out);
}

std::string serializeJson(const JsonValue &val) {
  std::ostringstream os;
  writeSerializedJson(os, val);
  return os.str();
}

} // namespace nsx::lsp
