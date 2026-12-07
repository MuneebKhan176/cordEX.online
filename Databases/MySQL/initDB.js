const fs = require("node:fs");
const path = require("node:path");
const mysql = require("mysql2/promise");

function requiredEnv(name) {
    const value = process.env[name];
    if (!value) throw new Error(`Missing required environment variable: ${name}`);
    return value;
}

// Columns added after the first release. MySQL has no "ADD COLUMN IF NOT EXISTS",
// so each one is checked in information_schema first. This makes re-running the
// init job against an existing volume safe (a plain ALTER would fail with
// "Duplicate column name" and abort the whole stack start).
const PENDING_USERS_COLUMNS = [
    ["attempts", "INT NOT NULL DEFAULT 0"],
    ["locked_until", "DATETIME NULL"],
    ["last_sent_at", "DATETIME NULL"],
    ["resend_count", "INT NOT NULL DEFAULT 0"]
];

async function ensureColumns(connection, database, table, columns) {
    const [rows] = await connection.query(
        "SELECT COLUMN_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ?",
        [database, table]
    );
    const existing = new Set(rows.map(r => r.COLUMN_NAME.toLowerCase()));
    for (const [name, definition] of columns) {
        if (!existing.has(name.toLowerCase())) {
            await connection.query(`ALTER TABLE \`${table}\` ADD COLUMN \`${name}\` ${definition}`);
            console.log(`Added missing column ${table}.${name}`);
        }
    }
}

async function initDatabase() {
    const database = requiredEnv("DB_NAME");
    if (!/^[A-Za-z0-9_]+$/.test(database)) {
        throw new Error("DB_NAME may contain only letters, digits, and underscores.");
    }

    const connection = await mysql.createConnection({
        host: requiredEnv("DB_HOST"),
        port: Number(process.env.DB_PORT || 3306),
        user: process.env.MYSQL_ROOT_USER || "root",
        password: requiredEnv("MYSQL_ROOT_PASSWORD"),
        multipleStatements: true,
        connectTimeout: 10000
    });

    try {
        await connection.query(`CREATE DATABASE IF NOT EXISTS \`${database}\` CHARACTER SET utf8mb4 COLLATE utf8mb4_0900_ai_ci`);
        await connection.query(`USE \`${database}\``);

        const schemaPath = path.join(__dirname, "schema.sql");
        const schemaSql = fs.readFileSync(schemaPath, "utf8");
        await connection.query(schemaSql);
        await ensureColumns(connection, database, "pending_users", PENDING_USERS_COLUMNS);
        console.log(`MySQL schema initialized successfully in database "${database}".`);
    } finally {
        await connection.end();
    }
}

initDatabase().catch(error => {
    console.error("MySQL schema initialization failed:", error.message);
    process.exitCode = 1;
});