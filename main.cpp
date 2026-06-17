#include <BS_API.h>
#include <BS_Errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <drogon/drogon.h>
#include <drogon/utils/coroutine.h>
#include <drogon/utils/Utilities.h>
#include <json/json.h>
#include <chrono>
#include <semaphore>
#include <pqxx/pqxx>

using namespace std;
using namespace std::chrono_literals;
using namespace drogon;
using namespace Json;

binary_semaphore bioStarSemaphore(1);

class UserCtrl : public HttpController<UserCtrl> {
    public:
        METHOD_LIST_BEGIN
            ADD_METHOD_TO(UserCtrl::pingEndpoint, "/ping", Get); 
            ADD_METHOD_TO(UserCtrl::syncHandlerSingle, "/enroll/sync", Post);
            ADD_METHOD_TO(UserCtrl::syncHandlerAll, "/enroll/sync-all", Post);
        METHOD_LIST_END

        void pingEndpoint(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            Value json;json["message"]="PONG";
            auto resp=HttpResponse::newHttpJsonResponse(json);
            callback(resp);
        }

        void syncHandlerSingle(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            bioStarSemaphore.acquire();
            //do stuff
            bioStarSemaphore.release();
        }

        void syncHandlerAll(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){

        }
};

Task<> fetchBioStarData(){
    auto loop = app().getLoop();
    while(true){
        try{
            bioStarSemaphore.acquire();
            std::time_t raw_time = std::time(nullptr);
            char buffer[80];
            strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", std::localtime(&raw_time));
            printf("fetching data! timestamp: %s\n",buffer);
            //do stuff
        }
        catch(const std::exception& e){
            printf("[ERROR] ran into an exception!!!\n%s",e.what());
        }
        bioStarSemaphore.release();
        co_await sleepCoro(loop, 60s);
    }
    co_return;
}

int main(int argc, char* argv[]){
    if(argc != 6){printf("usage: %s <device_address> <device_port> <device_id> <server_port> <database_conn_string>\n", argv[0]);return 0;}

    printf("starting bioentry control center\nsdk version: %s\n",BS2_Version());

    const char* deviceAddress=argv[1];
    uint16_t devicePort=atoi(argv[2]);
    uint32_t deviceId=atoi(argv[3]);
    uint16_t serverPort=atoi(argv[4]);
    const char* databaseConnection=argv[5];

    void* context = NULL;
    context = BS2_AllocateContext();
    printf("context: %p\n", context);
    if(context != NULL){
        printf("context allocated\n");
        int result = BS2_Initialize(context);
        if(result == BS_SDK_SUCCESS){
            printf("sdk initialized with result: %d\n", result);
            printf("trying to connect to device with address: %s, port: %d and id: %u\n", deviceAddress, devicePort, deviceId);
            int result = BS2_ConnectDeviceViaIP(context, deviceAddress, devicePort, &deviceId);
            if(result == BS_SDK_SUCCESS){printf("the device ID while connected to the network is: %d\n", deviceId);}
            else{printf("failed to connect to device. (error code: 0x%x)\n", result);}

            pqxx::connection c(databaseConnection);
            if(c.is_open()){printf("database connection established successfully, connection: %s\n",databaseConnection);}
            else{printf("failed to open database at: %s\n",databaseConnection);}

            app().getLoop()->queueInLoop(async_func([]() -> Task<> {
                co_await fetchBioStarData();
                printf("data fetch completed successfully!\n");
            }));

            printf("starting web server\nlistening on port %d\n",serverPort);
            drogon::app().addListener("0.0.0.0", serverPort).run();
        }
        else{
            printf("sdk initialization failed: %d\n", result);
            return 0;
        }
    }
    else{printf("out of memory\n");}
    if(context != NULL){BS2_ReleaseContext(context);}
    return 0;
}