#include "json_lite.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ct::json {
namespace {

const Value& null_value() {
  static const Value v;
  return v;
}

const char* type_name(Value::Type t) {
  switch (t) {
    case Value::Type::Null: return "null";
    case Value::Type::Bool: return "bool";
    case Value::Type::Number: return "number";
    case Value::Type::String: return "string";
    case Value::Type::Array: return "array";
    case Value::Type::Object: return "object";
  }
  return "?";
}

class Parser {
 public:
  Parser(std::string_view text, std::size_t max_depth)
      : s_(text), depth_limit_(max_depth) {}

  Value run() {
    skip_ws();
    Value v = parse_value(0);
    skip_ws();
    if (i_ != s_.size()) fail("trailing content");
    return v;
  }

 private:
  std::string_view s_;
  std::size_t i_ = 0;
  std::size_t depth_limit_;

  [[noreturn]] void fail(const std::string& what) const {
    throw Error("json: " + what + " at offset " + std::to_string(i_));
  }

  void skip_ws() {
    while (i_ < s_.size()) {
      char c = s_[i_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++i_;
      } else {
        break;
      }
    }
  }

  char peek() const { return i_ < s_.size() ? s_[i_] : '\0'; }

  Value parse_value(std::size_t depth) {
    if (depth > depth_limit_) fail("nesting too deep");
    if (i_ >= s_.size()) fail("unexpected end of input");
    char c = s_[i_];
    switch (c) {
      case '{': return parse_object(depth);
      case '[': return parse_array(depth);
      case '"': return Value::string(parse_string());
      case 't':
        expect_literal("true");
        return Value::boolean(true);
      case 'f':
        expect_literal("false");
        return Value::boolean(false);
      case 'n':
        expect_literal("null");
        return Value();
      default:
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        fail("unexpected character");
    }
  }

  void expect_literal(std::string_view lit) {
    if (s_.substr(i_, lit.size()) != lit) fail("bad literal");
    i_ += lit.size();
  }

  Value parse_number() {
    std::size_t start = i_;
    if (peek() == '-') ++i_;
    while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
    if (peek() == '.') {
      ++i_;
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
    }
    if (peek() == 'e' || peek() == 'E') {
      ++i_;
      if (peek() == '+' || peek() == '-') ++i_;
      while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
    }
    std::string token(s_.substr(start, i_ - start));
    if (token.empty() || token == "-") fail("bad number");
    char* end = nullptr;
    double d = std::strtod(token.c_str(), &end);
    if (end == nullptr || *end != '\0') fail("bad number");
    if (!std::isfinite(d)) fail("non-finite number");
    return Value::number(d);
  }

  std::string parse_string() {
    if (peek() != '"') fail("expected string");
    ++i_;
    std::string out;
    while (true) {
      if (i_ >= s_.size()) fail("unterminated string");
      unsigned char c = static_cast<unsigned char>(s_[i_++]);
      if (c == '"') break;
      if (c == '\\') {
        if (i_ >= s_.size()) fail("bad escape");
        char e = s_[i_++];
        switch (e) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            if (i_ + 4 > s_.size()) fail("bad \\u escape");
            unsigned cp = 0;
            for (int k = 0; k < 4; ++k) {
              char h = s_[i_ + k];
              cp <<= 4;
              if (h >= '0' && h <= '9') cp |= unsigned(h - '0');
              else if (h >= 'a' && h <= 'f') cp |= unsigned(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F') cp |= unsigned(h - 'A' + 10);
              else fail("bad hex digit");
            }
            i_ += 4;
            append_codepoint(out, cp);
            break;
          }
          default: fail("unknown escape");
        }
        continue;
      }
      out.push_back(static_cast<char>(c));
    }
    return out;
  }

  static void append_codepoint(std::string& out, unsigned cp) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  Value parse_object(std::size_t depth) {
    ++i_;  // '{'
    Value obj = Value::object();
    skip_ws();
    if (peek() == '}') {
      ++i_;
      return obj;
    }
    while (true) {
      skip_ws();
      std::string key = parse_string();
      skip_ws();
      if (peek() != ':') fail("expected ':'");
      ++i_;
      skip_ws();
      obj.set(std::move(key), parse_value(depth + 1));
      skip_ws();
      if (peek() == ',') {
        ++i_;
        continue;
      }
      if (peek() == '}') {
        ++i_;
        return obj;
      }
      fail("expected ',' or '}'");
    }
  }

  Value parse_array(std::size_t depth) {
    ++i_;  // '['
    Value arr = Value::array();
    skip_ws();
    if (peek() == ']') {
      ++i_;
      return arr;
    }
    while (true) {
      skip_ws();
      arr.push(parse_value(depth + 1));
      skip_ws();
      if (peek() == ',') {
        ++i_;
        continue;
      }
      if (peek() == ']') {
        ++i_;
        return arr;
      }
      fail("expected ',' or ']'");
    }
  }
};

}  // namespace

Value Value::boolean(bool v) {
  Value out;
  out.type_ = Type::Bool;
  out.bool_ = v;
  return out;
}

Value Value::number(double v) {
  Value out;
  out.type_ = Type::Number;
  out.num_ = v;
  return out;
}

Value Value::integer(long long v) { return number(static_cast<double>(v)); }

Value Value::string(std::string v) {
  Value out;
  out.type_ = Type::String;
  out.str_ = std::move(v);
  return out;
}

Value Value::array() {
  Value out;
  out.type_ = Type::Array;
  return out;
}

Value Value::object() {
  Value out;
  out.type_ = Type::Object;
  return out;
}

bool Value::as_bool() const {
  if (type_ != Type::Bool) throw Error("json: not a bool");
  return bool_;
}

double Value::as_number() const {
  if (type_ != Type::Number) throw Error("json: not a number");
  return num_;
}

long long Value::as_int() const {
  if (type_ != Type::Number) throw Error("json: not a number");
  return static_cast<long long>(num_ < 0 ? num_ - 0.5 : num_ + 0.5);
}

const std::string& Value::as_string() const {
  if (type_ != Type::String) throw Error("json: not a string");
  return str_;
}

const std::vector<Value>& Value::items() const {
  if (type_ != Type::Array) throw Error("json: not an array");
  return arr_;
}

const std::map<std::string, Value>& Value::members() const {
  if (type_ != Type::Object) throw Error("json: not an object");
  return obj_;
}

std::vector<std::string> Value::keys() const {
  std::vector<std::string> out;
  if (type_ != Type::Object) return out;
  out.reserve(obj_.size());
  for (const auto& kv : obj_) out.push_back(kv.first);
  return out;
}

bool Value::has(std::string_view key) const {
  return type_ == Type::Object && obj_.find(std::string(key)) != obj_.end();
}

const Value& Value::at(std::string_view key) const {
  if (type_ != Type::Object) {
    throw Error("json: member '" + std::string(key) + "' on " +
                type_name(type_));
  }
  auto it = obj_.find(std::string(key));
  if (it == obj_.end()) {
    throw Error("json: missing member '" + std::string(key) + "'");
  }
  return it->second;
}

const Value& Value::at_or_null(std::string_view key) const {
  if (type_ != Type::Object) return null_value();
  auto it = obj_.find(std::string(key));
  return it == obj_.end() ? null_value() : it->second;
}

const Value& Value::operator[](std::size_t index) const {
  if (type_ != Type::Array) throw Error("json: not an array");
  if (index >= arr_.size()) throw Error("json: index out of range");
  return arr_[index];
}

void Value::set(std::string key, Value value) {
  if (type_ != Type::Object) {
    type_ = Type::Object;
    arr_.clear();
  }
  obj_[std::move(key)] = std::move(value);
}

void Value::push(Value value) {
  if (type_ != Type::Array) {
    type_ = Type::Array;
    obj_.clear();
  }
  arr_.push_back(std::move(value));
}

std::string quote(std::string_view utf8) {
  std::string out;
  out.reserve(utf8.size() + 2);
  out.push_back('"');
  for (unsigned char c : utf8) {
    switch (c) {
      case '"': out.append("\\\""); break;
      case '\\': out.append("\\\\"); break;
      case '\b': out.append("\\b"); break;
      case '\f': out.append("\\f"); break;
      case '\n': out.append("\\n"); break;
      case '\r': out.append("\\r"); break;
      case '\t': out.append("\\t"); break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out.append(buf);
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  out.push_back('"');
  return out;
}

void Value::dump_to(std::string& out) const {
  switch (type_) {
    case Type::Null: out.append("null"); break;
    case Type::Bool: out.append(bool_ ? "true" : "false"); break;
    case Type::Number: {
      char buf[40];
      if (num_ == static_cast<double>(static_cast<long long>(num_))) {
        std::snprintf(buf, sizeof(buf), "%lld",
                      static_cast<long long>(num_));
      } else {
        std::snprintf(buf, sizeof(buf), "%.17g", num_);
      }
      out.append(buf);
      break;
    }
    case Type::String: out.append(quote(str_)); break;
    case Type::Array: {
      out.push_back('[');
      for (std::size_t i = 0; i < arr_.size(); ++i) {
        if (i) out.push_back(',');
        arr_[i].dump_to(out);
      }
      out.push_back(']');
      break;
    }
    case Type::Object: {
      out.push_back('{');
      bool first = true;
      for (const auto& kv : obj_) {
        if (!first) out.push_back(',');
        first = false;
        out.append(quote(kv.first));
        out.push_back(':');
        kv.second.dump_to(out);
      }
      out.push_back('}');
      break;
    }
  }
}

std::string Value::dump() const {
  std::string out;
  dump_to(out);
  return out;
}

Value parse(std::string_view text, std::size_t max_depth) {
  return Parser(text, max_depth).run();
}

}  // namespace ct::json
