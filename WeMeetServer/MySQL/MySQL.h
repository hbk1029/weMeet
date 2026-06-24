#ifndef _MYSQL_H
#define _MYSQL_H
#include "../Net/def.h"
#include<mutex>
#include <mysql/mysql.h>
#include<list>
#include<string>

using namespace std;


class MySQL {
public:
    bool ConnectMysql(const char *server, const char *user, const char *password, const char *database);
    bool SelectMysql(char* szSql,int nColumn,list<string>& lst);
    bool UpdateMysql(char *szsql);
    void DisConnect();
    // SQL 注入防护：转义用户输入中的特殊字符（' " \ 等）
    string Escape(const string& input);

private:
    MYSQL *conn;
    mutex m_lock;
};




#endif
