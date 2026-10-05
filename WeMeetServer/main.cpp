#include"./Kernel/kernel.h"
#include "version_info.h"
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
    Kernel* m_pKernel = Kernel::getInstance();
    if (!m_pKernel->startServer()) {
        cout << "打开服务器失败" << endl;
        return -1;
    }
    m_pKernel->runServer();
    return 0;
}
