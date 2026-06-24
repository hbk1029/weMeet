#include"./Kernel/kernel.h"
#include <signal.h>
#include <iostream>
#include <cstdio>
#include <cstdlib>
#include <ctime>

using namespace std;

int main()
{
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
