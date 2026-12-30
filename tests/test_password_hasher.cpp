#include "control/password_hasher.h"
#include "test_common.h"
#include <string>

static void testHashAndVerify()
{
    TEST_CHECK(PasswordHasher::init());

    std::string h1, h2;
    TEST_CHECK(PasswordHasher::hash("Test1234", h1));
    TEST_CHECK(PasswordHasher::hash("Test1234", h2));
    TEST_CHECK(h1.compare(0, 10, "$argon2id$") == 0);
    TEST_CHECK(h1 != h2);  // 随机盐保证同密码哈希不同

    TEST_CHECK(PasswordHasher::verify("Test1234", h1));
    TEST_CHECK(PasswordHasher::verify("Test1234", h2));
    TEST_CHECK(!PasswordHasher::verify("Test1235", h1));
}

static void testLongPassword()
{
    // 验证长密码不会被截断：前 75 字节相同、末尾不同必须能区分
    const std::string prefix(75, 'A');
    const std::string pass1 = prefix + "1a";
    const std::string pass2 = prefix + "2b";

    std::string hashed;
    TEST_CHECK(PasswordHasher::hash(pass1, hashed));
    TEST_CHECK(PasswordHasher::verify(pass1, hashed));
    TEST_CHECK(!PasswordHasher::verify(pass2, hashed));
}

static void testInvalidInput()
{
    std::string out;
    TEST_CHECK(!PasswordHasher::hash("", out));
    TEST_CHECK(!PasswordHasher::verify("", "$argon2id$invalid"));
    TEST_CHECK(!PasswordHasher::verify("Test1234", ""));
    TEST_CHECK(!PasswordHasher::verify("Test1234", "$2a$12$legacybcrypthash"));
}

int main()
{
    TEST_RUN(testHashAndVerify);
    TEST_RUN(testLongPassword);
    TEST_RUN(testInvalidInput);
    TEST_SUMMARY("password_hasher");
}
