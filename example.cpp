#include <sqlite3.h>
#include "speculum.hpp"
#include <print>

sqlite3* db;

struct MyTable {
  [[=speculum::primary_key{}]] int id;
  [[=speculum::unique{}]] std::string somedata;

  MyTable(int id, std::string somedata) : id(id), somedata(somedata) {}
  MyTable(std::string somedata) : somedata(somedata) {
    id = speculum::next_id<MyTable>(db);
  }
};

int main() {
  if (sqlite3_open("example.db", &db) != SQLITE_OK) {
    throw std::runtime_error("Cannot create db.");
  }

  speculum::create_table_from<MyTable>(db);

  int id = speculum::write<int, MyTable>(db, MyTable("string"));

  auto result = speculum::query_by<MyTable>(db, id)[0];
  std::println("{}", result.id);
  std::println("{}", result.somedata);

  return 0;
}