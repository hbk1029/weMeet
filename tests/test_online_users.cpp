#include "control/online_users.h"
#include "test_common.h"

static void testBasicBindUnbindAndIdempotent()
{
    OnlineUsers users;
    TEST_CHECK(users.userId(10) == 0);
    TEST_CHECK(users.sockfd(1) == -1);
    TEST_CHECK(users.unbind(10) == 0);

    TEST_CHECK(users.bind(1, 10) == -1);
    TEST_CHECK(users.userId(10) == 1 && users.sockfd(1) == 10);

    // 同一 (userId, sockfd) 重复绑定幂等，不踢自己
    TEST_CHECK(users.bind(1, 10) == -1);
    TEST_CHECK(users.userId(10) == 1 && users.sockfd(1) == 10);

    // 解绑后双表清空
    TEST_CHECK(users.unbind(10) == 1);
    TEST_CHECK(users.userId(10) == 0 && users.sockfd(1) == -1);
    TEST_CHECK(users.unbind(10) == 0);
}

static void testSameFdSwitchAndKickOldFd()
{
    OnlineUsers users;
    TEST_CHECK(users.bind(1, 10) == -1);

    // 冲突 1：同一 fd=10 换登 userId=2 → 旧 userId=1 必须被擦除，防串号
    TEST_CHECK(users.bind(2, 10) == -1);
    TEST_CHECK(users.userId(10) == 2 && users.sockfd(2) == 10);
    TEST_CHECK(users.sockfd(1) == -1);

    // 冲突 2：userId=2 在新连接 fd=20 登录 → 返回旧 fd=10 并解绑旧连接
    TEST_CHECK(users.bind(2, 20) == 10);
    TEST_CHECK(users.userId(10) == 0);
    TEST_CHECK(users.userId(20) == 2 && users.sockfd(2) == 20);
}

static void testDoubleConflictSimultaneously()
{
    OnlineUsers users;
    // 初始：user 1 在 fd 10，user 2 在 fd 20
    TEST_CHECK(users.bind(1, 10) == -1);
    TEST_CHECK(users.bind(2, 20) == -1);

    // 双冲突同时发生：fd=10 改登 user 2 → 既擦除旧 user 1，又顶掉 user 2 原连接 fd=20
    TEST_CHECK(users.bind(2, 10) == 20);
    TEST_CHECK(users.sockfd(1) == -1);
    TEST_CHECK(users.userId(20) == 0);
    TEST_CHECK(users.userId(10) == 2 && users.sockfd(2) == 10);
}

int main()
{
    TEST_RUN(testBasicBindUnbindAndIdempotent);
    TEST_RUN(testSameFdSwitchAndKickOldFd);
    TEST_RUN(testDoubleConflictSimultaneously);
    TEST_SUMMARY("online_users");
}
