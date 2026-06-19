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
#include <cctype>

using namespace std;
using namespace std::chrono_literals;
using namespace drogon;
using namespace Json;

uint32_t deviceId;
const char* databaseConnection;
void* context;

binary_semaphore bioStarSemaphore(1);

class UserCtrl : public HttpController<UserCtrl> {
    public:
        METHOD_LIST_BEGIN
            ADD_METHOD_TO(UserCtrl::pingEndpoint, "/ping", Get); 
            ADD_METHOD_TO(UserCtrl::syncHandlerSingle, "/enroll/sync", Post);
            ADD_METHOD_TO(UserCtrl::syncHandlerAll, "/enroll/sync-all", Post);
            ADD_METHOD_TO(UserCtrl::getCurrentUsers, "/enroll/getUsers", Get);
            ADD_METHOD_TO(UserCtrl::deleteUnusedUsers,"/enroll/deleteUnused",Post);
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
            bioStarSemaphore.acquire();
            //do stuff
            bioStarSemaphore.release();
        }

        void getCurrentUsers(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            try{
                pqxx::connection c(databaseConnection);
                if(!c.is_open()){
                    Value errorJson;errorJson["error"]="db connection failed";
                    auto resp=HttpResponse::newHttpJsonResponse(errorJson);
                    callback(resp);
                    return;
                }
                pqxx::work txn(c);
                string query = R"(WITH _t AS (SELECT id_user, count(DISTINCT finger_id) AS num_fingers FROM billing.dic.users_bio GROUP BY id_user) SELECT _t.* FROM _t INNER JOIN billing.dic.v_users u ON u.id = _t.id_user AND u.active)";
                pqxx::result r=txn.exec(query);
                txn.commit();

                Value root(Json::objectValue);
                Value databaseArray(Json::arrayValue);
                Value deviceArray(Json::arrayValue);

                for(const auto& row:r){
                    Value rowObj(objectValue);
                    rowObj["id_user"]=row["id_user"].as<long>();
                    rowObj["num_fingers"]=row["num_fingers"].as<int>();
                    databaseArray.append(rowObj);
                }
            
                bioStarSemaphore.acquire();

                char* uidListObj=nullptr;
                uint32_t numUid=0;
                int getUserResult=BS2_GetUserList(context,deviceId,&uidListObj,&numUid,nullptr);
                if(getUserResult==BS_SDK_SUCCESS&&numUid>0){
                    vector<BS2UserBlob> userBlobs(numUid);
                    for(auto& blob : userBlobs) {memset(&blob, 0, sizeof(BS2UserBlob));}
                    getUserResult=BS2_GetUserInfos(context, deviceId, uidListObj, numUid, userBlobs.data());
                    if(getUserResult==BS_SDK_SUCCESS){
                        for(uint32_t i=0;i<numUid;i++){
                            Value devObj(objectValue);
                            string rawUid(userBlobs[i].user.userID);
                            long parsedId=0;
                            try{parsedId=stol(rawUid);}
                            catch(...){parsedId=-1;}

                            devObj["id_user"]=parsedId;
                            devObj["num_fingers"]=static_cast<int>(userBlobs[i].user.numFingers);
                            deviceArray.append(devObj);

                        }
                    }
                }
                if(uidListObj!=nullptr){BS2_ReleaseObject(uidListObj);}

                bioStarSemaphore.release();

                root["database"]=databaseArray;
                root["device"]=deviceArray;

                auto resp = HttpResponse::newHttpJsonResponse(root);
                callback(resp);
            }

            catch (const std::exception& e) {
                Value errorJson;
                errorJson["error"] = e.what();
                auto resp = HttpResponse::newHttpJsonResponse(errorJson);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
            }
        }

        void deleteUnusedUsers(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){

        }
};

Task<> fetchBioStarData(){
    auto loop = app().getLoop();
    while(true){
        try{
            uint32_t maxId;
            uint32_t defaultPageSize=1024;
            BS2Event* outEventLogObjs;
            uint32_t numLog;
            
            std::time_t raw_time = std::time(nullptr);
            char buffer[80];
            strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", std::localtime(&raw_time));
            printf("fetching data! timestamp: %s\n",buffer);

            pqxx::connection c(databaseConnection);
            if(!c.is_open()){printf("db connection failed\n");co_return;}
            c.prepare("insert_attendance","INSERT INTO billing.busact.attendance (device_id, id, user_id, event_time, code) VALUES ($1, $2, $3, $4, $5)");

            try{
                pqxx::work txn(c);
                string query = R"(SELECT coalesce(max(id), 0) as max_id FROM billing.busact.attendance)";
                pqxx::result result = txn.exec(query);
                txn.commit();
                if(result.empty()){printf("possible db error detected!!\n");} 
                else{maxId = result[0][0].as<uint32_t>(0);}
            } 
            catch (const std::exception& e){printf("database error: %s\n", e.what());}

            bioStarSemaphore.acquire();
            int getLog=BS2_GetLog(context, deviceId, maxId, defaultPageSize, &outEventLogObjs, &numLog);
            if(getLog==BS_SDK_SUCCESS){
                if(numLog>0&&outEventLogObjs!=nullptr){
                    printf("starting db transaction to insert %u entries\n", numLog);
                    pqxx::work txn(c); 
                    uint32_t inserted = 0;
                    for(uint32_t i=0;i<numLog;i++){
                        BS2Event eventLog=outEventLogObjs[i];
                        int64_t parsedUserId = 0;
                        string userIdStr(eventLog.userID); 
                        if (!userIdStr.empty()){try{parsedUserId=stoll(userIdStr);}catch(...){parsedUserId=0;}}
                        time_t log_raw_time = static_cast<time_t>(eventLog.dateTime); 
                        char log_time_str[80];
                        strftime(log_time_str, sizeof(log_time_str), "%Y-%m-%d %H:%M:%S", std::localtime(&log_raw_time));

                        txn.exec_prepared("insert_attendance",deviceId,eventLog.id,parsedUserId,log_time_str,eventLog.code);
                        inserted++;
                    }
                    txn.commit(); 
                    printf("inserted and committed %u entries successfully!\n", inserted);
                    BS2_ReleaseObject(outEventLogObjs); 
                }
            }
        }
        catch(const std::exception& e){
            printf("[ERROR] ran into an exception!!!\n%s",e.what());
        }
        bioStarSemaphore.release();
        co_await sleepCoro(loop, 60s);
    }
    co_return;
}

Task<> rebootBioStarDevice(){
    auto loop = app().getLoop();
    while(true){
        auto now=chrono::system_clock::now();
        auto targetTime=floor<chrono::days>(now)+3h+0min+0s;
        if(targetTime<=now){targetTime+=chrono::days(1);}

        co_await sleepCoro(loop,targetTime-now);
        printf("executing daily reboot!\n");

        bioStarSemaphore.acquire();
        int deviceRebootScheduled=BS2_RebootDevice(context,deviceId);
        if(deviceRebootScheduled==BS_SDK_SUCCESS){printf("device was rebooted successfully!\n");}
        else{printf("there was an issue rebooting the device\n");}
        bioStarSemaphore.release();
    }
    co_return;
}

bool isService() {
    if(std::getenv("INVOCATION_ID")!=nullptr){return true;}
    if(!isatty(STDIN_FILENO)){return true;} 
    return false;
}

int main(int argc, char* argv[]){
    if(argc != 6){printf("usage: %s <device_address> <device_port> <device_id> <server_port> <database_conn_string>\n", argv[0]);return 0;}

    printf("starting bioentry control center\nsdk version: %s\n",BS2_Version());

    const char* deviceAddress=argv[1];
    uint16_t devicePort=atoi(argv[2]);
    deviceId=atoi(argv[3]);
    uint16_t serverPort=atoi(argv[4]);
    databaseConnection=argv[5];

    context = NULL;
    context = BS2_AllocateContext();
    printf("context: %p\n", context);
    if(context != NULL){
        printf("context allocated\n");
        int result = BS2_Initialize(context);
        if(result == BS_SDK_SUCCESS){
            printf("sdk initialized with result: %d\n", result);
            printf("trying to connect to device with address: %s, port: %d and id: %u\n", deviceAddress, devicePort, deviceId);
            int result = BS2_ConnectDeviceViaIP(context, deviceAddress, devicePort, &deviceId);
            if(result == BS_SDK_SUCCESS){printf("success! the device ID while connected to the network is: %d\n", deviceId);}
            else{
                while(true){
                    printf("failed to connect to device. (error code: 0x%x)\ncontinue searching for device automatically? y/n\n", result);
                    char response;
                    if(scanf(" %c",&response)!=1){printf("input error\n");continue;}
                    if(isService() || tolower(static_cast<unsigned char>(response))=='y'){
                        printf("starting automatic search\n");

                        uint32_t* deviceList=NULL;
                        uint32_t numDevice=0;

                        int autoSearch = BS2_SearchDevices(context);
                        if(autoSearch == BS_SDK_SUCCESS){
                            int foundDevice=BS2_GetDevices(context, &deviceList, &numDevice);
                            if(foundDevice==BS_SDK_SUCCESS && numDevice>0){
                                printf("devices found: %u\n",numDevice);
                                for(uint32_t i=0;i<numDevice;i++){printf("device %u: ID=%u\n",i+1,deviceList[i]);}
                                deviceId=deviceList[0];
                                printf("connecting to the device id: %u\n",deviceId);
                                int deviceConnection=BS2_ConnectDevice(context, deviceId);
                                if(deviceConnection==BS_SDK_SUCCESS){printf("the device was successfully connected!\n");}
                                else{printf("couldn't connect to the device ID: %u\n please ensure that your IP matches the one in the device settings\n",deviceId);}
                            }
                            
                        }
                        else{printf("couldn't find device. ensure you're connected to the network. error: 0x%x\n",autoSearch);}
                        break;
                    }
                    else{printf("SKIPPING DEVICE SEARCH!\nNOTE: stuff WILL break.\n");break;}
                }
                
            }

            pqxx::connection c(databaseConnection);
            if(c.is_open()){printf("database connection established successfully, connection: %s\n",databaseConnection);}
            else{printf("failed to open database at: %s\n",databaseConnection); return 0;}

            app().getLoop()->queueInLoop(async_func([]() -> Task<> {
                co_await fetchBioStarData();
                printf("data fetch completed successfully!\n");
                co_await rebootBioStarDevice();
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