#pragma once
#include <string>

// 密码哈希器（基于 libsodium Argon2id）：只负责密码慢哈希与恒定时间校验
class PasswordHasher
{
public:
    // 初始化 libsodium（进程启动时调用一次，线程安全幂等）
    static bool init();

    // 生成 Argon2id 哈希字符串（内含算法参数与 16B 随机盐，不抛异常）
    static bool hash(const std::string& password, std::string& outHash);

    // 恒定时间校验明文密码与已存 Argon2id 哈希
    static bool verify(const std::string& password, const std::string& storedHash);
};
