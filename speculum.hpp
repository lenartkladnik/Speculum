/*
* speculum.hpp
* by https://github.com/lenartkladnik
*
* Copyright (C) 2026  Lenart Kladnik
* You may use, distribute and modify this code under the terms of the GPL license,
* see LICENSE file.
*
* version 1.0.0, 8 Dec 2026
*
* Speculum is a one header library that uses C++26's reflection
* to allow easy interfacing between C++ objects and a SQL database.
*
* Usage example:
*
* sqlite3* db = nullptr;
* sqlite3_open("example.db", &db);
*
* struct User {
*   [[=primary_key{}]] int id;
*   std::string name;
*
*   User(int id, std::string name)
*     : id(id), name(name) {};
*
*   bool operator==(const User&) const = default;
* };
*
* speculum::create_table_from<User>(db);
* speculum::write(db, User(0, "First user"));
* speculum::query_by<User>(0, "id")[0].name; // Returns: "First user" 
*
*
* If we are using an integer id as the primary key, the assign_id function
* can help with automatically assigning ids to new and existing instances
*
* struct User {
*   [[=primary_key{}]] int id;
*   std::string name;
*
*   User(int id, std::string name)
*     : id(id), name(name) {};
*   User(std::string name)
*     : name(name) {
*     id = speculum::assign_id<User>(db, name, "name");
*   };
*
*   bool operator==(const User&) const = default;
* };
*
*
* This library also supports 1 level deep nested structs, the inside
* struct will get converted to json so it's types must be json compatible
*
* struct UserSettings {
*   bool dark_mode = true;
*   std::string language = "en";
*   int max_requests = 500;
*   int requests = 0;
*
*   bool operator==(const UserSettings&) const = default;
* };

* struct User {
*   [[=primary_key{}]] int id;
*   std::string name;
*   UserSettings settings;
*
*   User(int id, std::string name, UserSettings settings)
*     : id(id), name(name), settings(settings) {};
*   User();
*
*   bool operator==(const User&) const = default;
* };
*
*/

#ifndef SPECULUM_H
#define SPECULUM_H

#include <meta>
#include <vector>
#include <string>
#include <algorithm>
#include <sqlite3.h>
#include "lib/nlohmann/json.hpp"

namespace speculum {
  struct primary_key {};
  struct unique {};
  struct nullable {};

  // Forward declarations
  template<typename T>
  T convert(const std::string& s);

  template<typename TFunc>
  std::vector<std::vector<std::string>> _run_sql_with_bind_func(sqlite3* db, std::string sql, TFunc bind_func);


  template<typename T>
  int bind_one(sqlite3_stmt* stmt, int idx, const T& value) {
    if constexpr (std::is_convertible_v<T, std::string_view>) {
      std::string_view sv = value;
      return sqlite3_bind_text(stmt, idx, sv.data(), (int)sv.size(), SQLITE_TRANSIENT);
    } else if constexpr (std::is_integral_v<T>) {
      return sqlite3_bind_int64(stmt, idx, value);
    } else if constexpr (std::is_floating_point_v<T>) {
      return sqlite3_bind_double(stmt, idx, value);
    } else {
      static_assert(sizeof(T) == 0, "unsupported bind type");
    }
  }

  // Source: https://stackoverflow.com/a/10930078/22037168

  template<std::size_t... Indices>
  struct indices {
      using next = indices<Indices..., sizeof...(Indices)>;
  };
  template<std::size_t N>
  struct build_indices {
      using type = typename build_indices<N-1>::type::next;
  };
  template<>
  struct build_indices<0> {
      using type = indices<>;
  };
  template<std::size_t N>
  using BuildIndices = typename build_indices<N>::type;

  // Adapted from: https://stackoverflow.com/a/11044592/22037168

  template<typename TObj, size_t num_args>
  struct unpack_constructor {
  private:
    template<typename TArg, size_t... I>
    TObj call(const std::vector<TArg> &args, indices<I...>) const {
      [[maybe_unused]]
      constexpr auto members = std::define_static_array(std::meta::nonstatic_data_members_of(^^TObj, std::meta::access_context::current()));

      return TObj{convert<std::remove_cvref_t<typename [: std::meta::type_of(members[I]) :]>>(args[I])...};
    }

  public:
    template<typename TArg>
    TObj operator () (const std::vector<TArg> &args) const {
      assert(args.size() == num_args); // just to be sure
      return call(args, BuildIndices<num_args>{});
    }
  };

  template<typename T>
  T from_json(const std::string& json) {
    auto parsed = nlohmann::json::parse(json);

    std::vector<std::string> sorted_members = {};

    template for (constexpr auto member : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()))) {
      for (const auto& [key, value] : parsed.items()) {
        if (key == std::meta::identifier_of(member)) {
          sorted_members.push_back(value.is_string() ? value.get<std::string>() : value.dump());
        }
      }
    }

    constexpr size_t N = std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()).size();

    if (N != sorted_members.size()) {
      return T();
    }

    return unpack_constructor<T, N>{}(sorted_members);
  }

  template<typename T>
  T convert(const std::string& s) {
    if constexpr (std::is_same_v<T, bool>) {
      if (s == "true" || s == "1") return true;
      if (s == "false" || s == "0") return false;
      throw std::invalid_argument("When converting: Invalid bool '" + s + "'.");
    } else if constexpr (std::is_convertible_v<T, std::string>) {
      std::string r = s;
      // remove quotes around string
      r.erase(r.begin());
      r.pop_back();

      return r;
    } else if constexpr (std::is_integral_v<T>) {
      T v{};
      auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
      assert(ec == std::errc{});
      return v;
    } else if constexpr (std::is_floating_point_v<T>) {
      return static_cast<T>(std::stod(s));
    } else {
      std::string json = s;
      std::replace(json.begin(), json.end(), '\'', '\"');
      json.erase(json.begin());
      json.pop_back();

      return from_json<T>(json);
    }
  }

  template<typename T>
  constexpr std::string_view sql_type() {
    if constexpr (std::is_integral_v<T>) return "INTEGER";
    else if constexpr (std::is_floating_point_v<T>) return "REAL";
    else if constexpr (std::is_same_v<T, std::string> || std::is_same_v<T, const char*>) return "TEXT";
    else if constexpr (std::is_same_v<T, bool>) return "BOOL";
    else return "TEXT"; // json
  }

  template<typename TAnnotation>
  consteval bool has_annotation(const std::meta::info& r) {
    for (const auto& annotation : std::meta::annotations_of(r)) {
      if (std::meta::remove_const(std::meta::type_of(annotation)) == ^^TAnnotation) {
        return true;
      }
    }

    return false;
  }

  // From: https://en.cppreference.com/cpp/meta/reflection (example; at the bottom of the page)
  struct Json
  {
      template <typename T>
      static constexpr std::string dump(const T& obj)
      {
          std::string out = "{";
          constexpr auto ctx = std::meta::access_context::unchecked();
          constexpr auto size = std::meta::nonstatic_data_members_of(^^T, ctx).size();
          template for (unsigned i{1}; constexpr auto m :
              std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx)))
          {
              out += "\"" + std::string(std::meta::identifier_of(m)) + "\": ",
              append_value(out, obj.[:m:]);
              out = out + (i++ == size ? "" : ",");
          }
          return out += '}';
      }

  private:
      template <typename T>
      static constexpr void append_value(std::string& out, const T& v)
      {
          if constexpr (constexpr auto D = std::meta::dealias(^^T); D == ^^bool)
              out += v ? "true" : "false";
          else if constexpr (std::meta::is_arithmetic_type(D))
              out += std::to_string(v);
          else if constexpr (std::meta::is_convertible_type(D, ^^std::string_view))
              out = out + '"' + v + '"';
          else if constexpr (std::ranges::range<T>)
          {
              out += '[';
              for (int first{}; const auto& e : v)
                  out += std::string(first++ ? ", " : ""),
                  append_value(out, e);
              out += ']';
          }
          else
              out += '\n' + dump(v); // recursion if “v” is an aggregate
      }
  };

  template<typename T>
  std::string general_to_string(T o) {
    if constexpr (std::is_same_v<T, std::string>){
      return o;
    } else if constexpr (std::is_same_v<T, const char*>) {
      return std::string(o);
    } else if constexpr (std::is_arithmetic_v<T>) {
      return std::to_string(o);
    } else {
      return Json::dump<T>(o);
    }
    return "";
  }

  template<typename T>
  int _bind_one_argument(sqlite3_stmt* stmt, int idx, const T& value) {
    if constexpr (std::is_convertible_v<T, std::string_view>) {
      std::string_view sv = value;
      return sqlite3_bind_text(stmt, idx, sv.data(), (int)sv.size(), SQLITE_TRANSIENT);
    } else if constexpr (std::is_integral_v<T>) {
      return sqlite3_bind_int64(stmt, idx, value);
    } else if constexpr (std::is_floating_point_v<T>) {
      return sqlite3_bind_double(stmt, idx, value);
    } else {
      static_assert(sizeof(T) == 0, "unsupported bind type");
    }
  }

  template<typename TFunc>
  std::vector<std::vector<std::string>> _run_sql_with_bind_func(sqlite3* db, std::string sql, TFunc bind_func) {
    sqlite3_stmt* stmt = nullptr;
    std::vector<std::vector<std::string>> result = {};

    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
      throw std::runtime_error("Failed to prepare sqlite query: '" + std::string(sqlite3_errmsg(db)) + "'.");
      return result;
    }

    bind_func(stmt);

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
      std::vector<std::string> column;
      for (int c = 0; c < sqlite3_column_count(stmt); c++) {
        column.push_back(std::string(reinterpret_cast<const char*>(sqlite3_column_text(stmt, c))));
      }
      result.push_back(column);
    }
    if (rc != SQLITE_DONE) {
      throw std::runtime_error("Failed to execute sqlite query: '" + std::string(sqlite3_errmsg(db)) + "'.");
      // no need to exit since finalize still needs to run
    }

    sqlite3_finalize(stmt);

    return result;
  }

  inline std::vector<std::vector<std::string>> run_sql(sqlite3* db, std::string sql) {
    return _run_sql_with_bind_func(db, sql, [](sqlite3_stmt*){});
  }

  template<typename... TArgs>
  std::vector<std::vector<std::string>> run_sql(sqlite3* db, std::string sql, const TArgs&... args) {
    size_t args_size = sizeof...(TArgs);
    auto bind_func = [&args..., args_size](sqlite3_stmt* stmt){
      if (args_size > 0) {
        int i = 1;
        ((_bind_one_argument(stmt, i++, args)), ...);
      }
    };

    return _run_sql_with_bind_func(db, sql, bind_func);
  }

  template<typename TIterable>
  std::vector<std::vector<std::string>> run_sql_range(sqlite3* db, std::string sql, TIterable iterable) {
    auto bind_func = [&iterable](sqlite3_stmt* stmt){
      for (int i = 1; const auto& each : iterable) {
        bind_one(stmt, i++, each);
      }
    };

    return _run_sql_with_bind_func(db, sql, bind_func);
  }

  template<typename T>
  void create_table_from(sqlite3* db) {
    std::string sql = "CREATE TABLE IF NOT EXISTS ";
    sql += std::meta::identifier_of(^^T);
    sql += " (";

    constexpr auto ctx = std::meta::access_context::unchecked();
    constexpr auto size = std::meta::nonstatic_data_members_of(^^T, ctx).size();

    template for (unsigned i = 1; constexpr auto member : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
      sql += std::meta::identifier_of(member);
      sql += ' ';
      sql += sql_type<typename[:std::meta::type_of(member):]>();
      if (has_annotation<speculum::primary_key>(member)) {
        sql += " PRIMARY KEY";
      }
      if (!has_annotation<speculum::nullable>(member)) {
        sql += " NOT NULL";
      }
      if (has_annotation<speculum::unique>(member)) {
        sql += " UNIQUE";
      }
      sql += (i++ == size) ? ");" : ", ";
    }

    run_sql(db, sql);
  }

  template<typename T, typename TValue>
  void remove(sqlite3* db, TValue value, std::string field = "id") {
    std::string sql = "DELETE FROM ";
    sql += std::meta::identifier_of(^^T);
    sql += " WHERE " + field + " = ?;";

    auto parsed_value = (sql_type<TValue>() == "TEXT") ? "'" + general_to_string(value) + "'" : general_to_string(value);

    run_sql(db, sql, parsed_value);
  }

  template<typename T, typename TValue>
  std::vector<T> query_by(sqlite3* db, TValue value, std::string field = "id") {
    std::string sql = "SELECT * FROM ";
    sql += std::meta::identifier_of(^^T);
    sql += " WHERE " + field + " = ?;";

    auto parsed_value = (sql_type<TValue>() == "TEXT") ? "'" + general_to_string(value) + "'" : general_to_string(value);

    std::vector<T> result;
    for (const auto& each : run_sql(db, sql, parsed_value)) {
      constexpr size_t N = std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()).size();
      result.push_back(unpack_constructor<T, N>{}(each));
    }

    return result;
  }

  template<typename T>
  std::vector<T> query_all(sqlite3* db) {
    std::string sql = "SELECT * FROM ";
    sql += std::meta::identifier_of(^^T);
    sql += ";";

    std::vector<T> result;
    for (const auto& each : run_sql(db, sql)) {
      constexpr size_t N = std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unchecked()).size();
      result.push_back(unpack_constructor<T, N>{}(each));
    }

    return result;
  }

  template<typename TPrimaryKey, typename T>
  TPrimaryKey write(sqlite3* db, T object) {
    std::string sql = "INSERT OR REPLACE INTO ";
    sql += std::meta::identifier_of(^^T);
    sql += " (";

    constexpr auto ctx = std::meta::access_context::unchecked();
    constexpr auto size = std::meta::nonstatic_data_members_of(^^T, ctx).size();

    TPrimaryKey primary_key;
    std::vector<std::string> values;

    bool has_marked_primary_key = false;

    template for (unsigned i = 1; constexpr auto member : std::define_static_array(std::meta::nonstatic_data_members_of(^^T, ctx))) {
      auto idf = std::meta::identifier_of(member);

      sql += idf;
      sql += (i++ == size) ? ")" : ", ";
      int value_duplicate_instance = 0;

      if (has_annotation<speculum::unique>(member) && !has_annotation<speculum::primary_key>(member)) {
        bool found_repeat = false;

        while (true) {
          for (const auto& each : query_all<T>(db)) {
            if (each.[:member:] == object.[:member:]) {
              if (sql_type<typename[:std::meta::type_of(member):]>() == "TEXT") {
                value_duplicate_instance++;
                found_repeat = true;
              } else {
                throw std::runtime_error("Non text argument '" + std::string(std::meta::identifier_of(member)) + "' failed unique constraint while writing.");
              }
            }
          }

          if (found_repeat) {
            found_repeat = false;
          } else {
            break;
          }
        }
      }

      std::string value = general_to_string(object.[:member:]);

      if (sql_type<typename[:std::meta::type_of(member):]>() == "TEXT") {
        value = "'" + value + ((value_duplicate_instance > 0) ? (" #" + std::to_string(value_duplicate_instance)) : "") + "'";
      } else if (value_duplicate_instance > 0) {
        throw std::runtime_error("Non text argument '" + std::string(std::meta::identifier_of(member)) + "' failed unique constraint while writing.");
      }

      if (has_annotation<speculum::primary_key>(member)) {
        has_marked_primary_key = true;
        if (sql_type<typename[:std::meta::type_of(member):]>() == "TEXT") {
          if constexpr (std::is_same_v<TPrimaryKey, typename[:std::meta::type_of(^^value):]>) {
            primary_key = value;
          } else {
            throw std::invalid_argument("Actual primary key type doesn't match requested primary key type.");
          }
        } else {
          if constexpr (std::is_same_v<TPrimaryKey, typename[:std::meta::type_of(member):]>) {
            primary_key = object.[:member:];
          } else {
            throw std::invalid_argument("Actual primary key type doesn't match requested primary key type.");
          }
        }
      }

      values.push_back(value);
    }

    if (!has_marked_primary_key) {
      throw std::invalid_argument("Tried to write object that doesn't define a primary key.");
    }

    sql += " VALUES (";
    for (size_t i = 1; const auto& _ : values) {
      sql += "?"; // so it is sanitized by bind
      sql += (i++ == size) ? ");" : ", ";
    }

    run_sql_range(db, sql, values);

    return primary_key;
  }

  template<typename T, typename TValue>
  int assign_id(sqlite3* db, TValue value, std::string field = "id") {
    std::vector<T> existing = query_by(db, value, field);
    if (existing.size() > 0) {
      if (existing.size() != 1) {
        throw std::runtime_error(("Ambiguous assign id since there is more than one object with the same value '" + general_to_string(value) + "' in the same field '" + field + "'.").c_str());
      }

      return existing[0].id;
    }

    return next_id<T>(db);
  }

  template<typename T>
  int next_id(sqlite3* db) {
    int new_id = 0;
    for (const auto& each : query_all<T>(db)) {
      new_id = std::max(each.id, new_id);
    }
    return new_id;
  }
}

#endif
