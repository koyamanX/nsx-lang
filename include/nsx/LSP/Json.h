// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_LSP_JSON_H
#define NSX_LSP_JSON_H

#include <cstddef> // IWYU pragma: keep
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nsx::lsp {

class JsonValue {
public:
  enum class Kind {
    Null,
    Bool,
    Int,
    Double,
    String,
    Array,
    Object,
  };

  using ArrayType = std::vector<JsonValue>;
  using ObjectField = std::pair<std::string, JsonValue>;
  using ObjectType = std::vector<ObjectField>;

  JsonValue() = default;
  // cppcheck-suppress noExplicitConstructor
  JsonValue(std::nullptr_t) {}
  // cppcheck-suppress noExplicitConstructor
  JsonValue(bool v) : kind_(Kind::Bool), boolVal_(v) {}
  // cppcheck-suppress noExplicitConstructor
  JsonValue(int v) : kind_(Kind::Int), intVal_(v) {}
  // cppcheck-suppress noExplicitConstructor
  JsonValue(int64_t v) : kind_(Kind::Int), intVal_(v) {}
  // cppcheck-suppress noExplicitConstructor
  JsonValue(double v) : kind_(Kind::Double), doubleVal_(v) {}
  // cppcheck-suppress noExplicitConstructor
  JsonValue(std::string v) : kind_(Kind::String), strVal_(std::move(v)) {}
  // cppcheck-suppress noExplicitConstructor
  JsonValue(std::string_view v) : kind_(Kind::String), strVal_(v) {}
  // cppcheck-suppress noExplicitConstructor
  JsonValue(const char *v)
      : kind_(Kind::String), strVal_(v != nullptr ? v : "") {}

  static JsonValue array(ArrayType items = {});
  static JsonValue object(ObjectType fields = {});

  Kind kind() const { return kind_; }
  bool isNull() const { return kind_ == Kind::Null; }
  bool isBool() const { return kind_ == Kind::Bool; }
  bool isInt() const { return kind_ == Kind::Int; }
  bool isNumber() const {
    return kind_ == Kind::Int || kind_ == Kind::Double;
  }
  bool isString() const { return kind_ == Kind::String; }
  bool isArray() const { return kind_ == Kind::Array; }
  bool isObject() const { return kind_ == Kind::Object; }

  bool asBool(bool fallback = false) const;
  int64_t asInt(int64_t fallback = 0) const;
  double asDouble(double fallback = 0.0) const;
  std::string_view asString(std::string_view fallback = "") const;
  const std::string &strVal() const { return strVal_; }
  const ArrayType &asArray() const { return arrVal_; }
  ArrayType &asArrayMut() { return arrVal_; }
  const ObjectType &asObject() const { return objVal_; }
  ObjectType &asObjectMut() { return objVal_; }

  void push(JsonValue item);
  void set(std::string key, JsonValue val);
  const JsonValue *find(std::string_view key) const;

private:
  Kind kind_ = Kind::Null;
  bool boolVal_ = false;
  int64_t intVal_ = 0;
  double doubleVal_ = 0.0;
  std::string strVal_;
  ArrayType arrVal_;
  ObjectType objVal_;
};

bool parseJson(std::string_view input, JsonValue &out, std::string &errOut);
std::string serializeJson(const JsonValue &val);

} // namespace nsx::lsp

#endif // NSX_LSP_JSON_H
