#ifndef _MYSQL_H
#define _MYSQL_H
#include "../Net/def.h"
#include<mutex>
#include <mysql/mysql.h>
#include<list>
#include<string>

class MySQL {
public:
    bool ConnectMysql(const char *server, const char *user, const char *password, const char *database);
    bool SelectMysql(char* szSql,int nColumn,std::list<std::string>& lst);
    bool UpdateMysql(char *szsql);
    void DisConnect();
    // SQL 注入防护：转义用户输入中的特殊字符（' " \ 等）
    std::string Escape(const std::string& input);

private:
    MYSQL *conn;
    std::mutex m_lock;
};




#endif
