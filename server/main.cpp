#include "control/kernel.h"
#include "control/password_hasher.h"
#include "common/protocol.h"
#include <signal.h>
#include <iostream>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

using namespace std;

int main(int argc, char* argv[])
{
    const bool versionOnly = argc > 1 && std::string(argv[1]) == "--version";
    cout << "WeMeetServer " << WeMeetVersion::AppVersion
         << " git=" << WeMeetVersion::GitCommit
         << " built=" << WeMeetVersion::BuildTime
         << " protocol=" << WeMeetVersion::ProtocolVersion
         << " count=" << _DEF_PROTOCOL_COUNT << endl;
    if (versionOnly) return 0;

    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IONBF, 0);
    srand(time(NULL));
    if (!PasswordHasher::init()) {
        cerr << "[Main] FATAL: libsodium init failed" << endl;
        return -1;
    }
    Kernel kernel;
    if (!kernel.start()) {
        cout << "打开服务器失败" << endl;
        return -1;
    }
    kernel.run();
    return 0;
}
