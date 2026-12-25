#pragma once
#include "common/protocol.h"
#include <mutex>
#include <mysql.h>
#include <list>
#include <string>

class MySQL {
public:
    ~MySQL();
    bool connect(const char* host, const char* user, const char* password, const char* database);
    bool query(const char* sql, int columns, std::list<std::string>& out);
    bool execute(const char* sql);
    void disconnect();
    // SQL 注入防护：转义用户输入中的特殊字符（' " \ 等）
    std::string escape(const std::string& input);

private:
    MYSQL* m_conn = nullptr;
    std::mutex m_lock;
};
