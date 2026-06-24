#include "../MySQL/MySQL.h"
#include <iostream>
using namespace std;

bool MySQL::ConnectMysql(const char* server,const char* user,const char* password, const char* database)
{
    conn = mysql_init(NULL);
    if (!conn) {
        cout << "mysql_init failed" << endl;
        return false;
    }
    bool reconnect = true;
    mysql_options(conn, MYSQL_OPT_RECONNECT, &reconnect);
    if(!mysql_real_connect(conn,server,user,password,database,0,NULL,0))
    {
        cout << "mysql_real_connect failed: " << mysql_error(conn) << endl;
        return false;
    }
    mysql_set_character_set(conn,"utf8");
    return true;
}

bool MySQL::SelectMysql(char* szSql, int nColumn, list<string>& lst)
{
    MYSQL_RES* results = NULL;
    lock_guard<mutex> lock(m_lock);
    if(mysql_query(conn,szSql)) {
        cout << "SelectMysql error: " << mysql_error(conn) << " sql: " << szSql << endl;
        return false;
    }
    results = mysql_store_result(conn);
    if(NULL == results) return false;
    MYSQL_ROW record;
    while((record = mysql_fetch_row(results)))
    {
        for(int i=0; i<nColumn; i++)
        {
            lst.push_back( record[i] );
        }
    }
    mysql_free_result(results);
    return true;
}

bool MySQL::UpdateMysql(char *szsql)
{
    if(!szsql) return false;
    lock_guard<mutex> lock(m_lock);
    if(mysql_query(conn,szsql)){
        cout << "UpdateMysql error: " << mysql_error(conn) << " sql: " << szsql << endl;
        return false;
    }
    return true;
}

string MySQL::Escape(const string& input)
{
    if (input.empty()) return "";
    string out(input.size() * 2 + 1, '\0');
    mysql_real_escape_string(conn, &out[0], input.c_str(), input.size());
    out.resize(strlen(out.c_str()));
    return out;
}

void MySQL::DisConnect()
{
    mysql_close(conn);
}
