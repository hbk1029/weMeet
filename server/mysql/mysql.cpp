#include "mysql/mysql.h"
#include <algorithm>
#include <iostream>
using namespace std;

MySQL::~MySQL()
{
    disconnect();
}

bool MySQL::connect(const char* host, const char* user, const char* password, const char* database)
{
    lock_guard<mutex> lock(m_lock);
    if (m_conn) {
        mysql_close(m_conn);
        m_conn = nullptr;
    }
    m_conn = mysql_init(NULL);
    if (!m_conn) {
        cout << "mysql_init failed" << endl;
        return false;
    }
    bool reconnect = true;
    mysql_options(m_conn, MYSQL_OPT_RECONNECT, &reconnect);
    if (!mysql_real_connect(m_conn, host, user, password, database, 0, NULL, 0)) {
        cout << "mysql_real_connect failed: " << mysql_error(m_conn) << endl;
        mysql_close(m_conn);
        m_conn = nullptr;
        return false;
    }
    mysql_set_character_set(m_conn, "utf8");
    return true;
}

bool MySQL::query(const char* sql, int columns, list<string>& out)
{
    if (!sql) return false;
    MYSQL_RES* results = NULL;
    lock_guard<mutex> lock(m_lock);
    if (!m_conn) return false;
    if (mysql_query(m_conn, sql)) {
        cout << "MySQL::query error: " << mysql_error(m_conn) << " sql: " << sql << endl;
        return false;
    }
    results = mysql_store_result(m_conn);
    if (NULL == results) return false;
    const int cols = min(columns, static_cast<int>(mysql_num_fields(results)));
    MYSQL_ROW record;
    while ((record = mysql_fetch_row(results))) {
        for (int i = 0; i < cols; i++) {
            out.push_back(record[i] ? record[i] : "");
        }
    }
    mysql_free_result(results);
    return true;
}

bool MySQL::execute(const char* sql)
{
    if (!sql) return false;
    lock_guard<mutex> lock(m_lock);
    if (!m_conn) return false;
    if (mysql_query(m_conn, sql)) {
        cout << "MySQL::execute error: " << mysql_error(m_conn) << " sql: " << sql << endl;
        return false;
    }
    return true;
}

string MySQL::escape(const string& input)
{
    if (input.empty()) return "";
    lock_guard<mutex> lock(m_lock);
    if (!m_conn) return "";
    string out(input.size() * 2 + 1, '\0');
    unsigned long escapedLen = mysql_real_escape_string(m_conn, &out[0], input.c_str(), input.size());
    out.resize(escapedLen);
    return out;
}

void MySQL::disconnect()
{
    lock_guard<mutex> lock(m_lock);
    if (m_conn) {
        mysql_close(m_conn);
        m_conn = nullptr;
    }
}
