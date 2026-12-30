#include "control/password_hasher.h"
#include <sodium.h>

bool PasswordHasher::init()
{
    static const bool ready = (sodium_init() >= 0);
    return ready;
}

bool PasswordHasher::hash(const std::string& password, std::string& outHash)
{
    outHash.clear();
    if (!init() || password.empty()) return false;

    char hashed[crypto_pwhash_STRBYTES] = {};
    const int ret = crypto_pwhash_str(
        hashed,
        password.c_str(),
        static_cast<unsigned long long>(password.size()),
        crypto_pwhash_OPSLIMIT_INTERACTIVE,
        crypto_pwhash_MEMLIMIT_INTERACTIVE);
    if (ret == 0) {
        outHash.assign(hashed);
    }
    sodium_memzero(hashed, sizeof(hashed));
    return ret == 0;
}

bool PasswordHasher::verify(const std::string& password, const std::string& storedHash)
{
    if (!init() || password.empty() || storedHash.empty()) return false;

    return crypto_pwhash_str_verify(
        storedHash.c_str(),
        password.c_str(),
        static_cast<unsigned long long>(password.size())) == 0;
}
