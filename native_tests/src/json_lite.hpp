// Minimal strict JSON reader/writer for asserting CLI and MCP payloads.
//
// The suite must not depend on a vendored JSON library (third_party/ belongs to
// the bootstrap unit), and it must be able to *emit* hostile JSON (deep
// nesting, wrong types) as well as parse real output. Depth is bounded so a
// malformed frame can never blow the test runner's stack.
#pragma once

#include <cstddef>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ct::json {

class Error : public std::runtime_error {
 public:
  explicit Error(const std::string& what) : std::runtime_error(what) {}
};

class Value {
 public:
  enum class Type { Null, Bool, Number, String, Array, Object };

  Value() = default;

  static Value boolean(bool v);
  static Value number(double v);
  static Value integer(long long v);
  static Value string(std::string v);
  static Value array();
  static Value object();

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::Null; }
  bool is_bool() const { return type_ == Type::Bool; }
  bool is_number() const { return type_ == Type::Number; }
  bool is_string() const { return type_ == Type::String; }
  bool is_array() const { return type_ == Type::Array; }
  bool is_object() const { return type_ == Type::Object; }

  bool as_bool() const;
  double as_number() const;
  long long as_int() const;
  const std::string& as_string() const;

  const std::vector<Value>& items() const;
  const std::map<std::string, Value>& members() const;
  std::vector<std::string> keys() const;
  bool has(std::string_view key) const;
  const Value& at(std::string_view key) const;
  const Value& at_or_null(std::string_view key) const;
  const Value& operator[](std::size_t index) const;
  std::size_t size() const { return is_array() ? arr_.size()
                                  : is_object() ? obj_.size()
                                                : 0u; }

  void set(std::string key, Value value);
  void push(Value value);

  std::string dump() const;
  void dump_to(std::string& out) const;

 private:
  Type type_ = Type::Null;
  bool bool_ = false;
  double num_ = 0.0;
  std::string str_;
  std::vector<Value> arr_;
  std::map<std::string, Value> obj_;
};

// Parses one JSON document. Trailing non-space content is an error.
Value parse(std::string_view text, std::size_t max_depth = 512);

// Quoted JSON string literal for a UTF-8 payload (writer helper).
std::string quote(std::string_view utf8);

}  // namespace ct::json
