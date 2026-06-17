#include <BS_API.h>
#include <BS_Errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <drogon/drogon.h>
#include <json/json.h>

using namespace std;
using namespace drogon;
using namespace Json;

int webHandlers(uint16_t serverPort){
    app().registerHandler("/ping",[](const HttpRequestPtr& req, function<void (const HttpResponsePtr &)> &&callback) {Value json;json["message"]="PONG";auto resp=HttpResponse::newHttpJsonResponse(json);callback(resp);},{drogon::Get});

    drogon::app().addListener("0.0.0.0", serverPort).run();

    return 0;
}

int main(int argc, char* argv[]){
    if(argc != 5){printf("usage: %s <device_address> <device_port> <device_id> <server_port>\n", argv[0]);return 0;}

    printf("starting bioentry control center\nsdk version: %s\n",BS2_Version());

    const char* deviceAddress=argv[1];
    uint16_t devicePort=atoi(argv[2]);
    uint32_t deviceId=atoi(argv[3]);
    uint16_t serverPort=atoi(argv[4]);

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

            printf("starting web server!!!\nlistening on port %d\n",serverPort);
            webHandlers(serverPort);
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