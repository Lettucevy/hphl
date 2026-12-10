# sql - HP-HL Cross-Platform SQL Database Library (`hphl.sql`)

Official cross-platform database abstraction and SQLite3 client driver for HP-HL applications and tools.

## Features

- Native FFI bindings to SQLite3 (`sqlite3.dll` on Windows / `libsqlite3.so` on Linux).
- Prepared statements with typed parameter binding (`BindInt`, `BindDouble`, `BindString`, `BindNull`).
- Efficient row cursor iteration (`Step`, `Next`, `GetInt`, `GetDouble`, `GetString`).
- Transaction support (`BeginTransaction`, `Commit`, `Rollback`).
- In-memory database support (`":memory:"`) for instant caching or unit testing.

## Usage

```hphl
import sql;

void Main() {
  Connection db = OpenDatabase(":memory:");
  if (db != null) {
    db.Execute("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, score REAL);");
    db.Execute("INSERT INTO users VALUES (1, 'Alice', 98.5);");
    db.Execute("INSERT INTO users VALUES (2, 'Bob', 87.0);");

    Statement stmt = db.Prepare("SELECT id, name, score FROM users;");
    while (stmt.Next()) {
      int id = stmt.GetInt(0);
      string name = stmt.GetString(1);
      double score = stmt.GetDouble(2);
      print("User ", id, ": ", name, " -> ", score, "\n");
    }
    stmt.Finalize();
    db.Close();
  }
}
```
