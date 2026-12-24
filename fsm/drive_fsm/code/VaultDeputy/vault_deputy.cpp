#include "vault_deputy.h"

#include "../MsgServer.h"
#include "../FSM/DriveFSM.h"

void DoVaultDeputy(MsgServer::Message message)
{
    DriveFSM::Instance().Request<void>(eProcess, []() {
        
    });
}