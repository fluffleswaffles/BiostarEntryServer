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
#include <vector>
#include <string>
#include <memory>
#include <algorithm>

using namespace std;
using namespace std::chrono_literals;
using namespace drogon;
using namespace Json;

uint32_t deviceId;
const char* databaseConnection;
void* context;

binary_semaphore bioStarSemaphore(1);

struct UserBioInfo {
    long id_user;
    int num_fingers;
};

class UserFingerprint{
public:
    int fingerIndex=0;
    int flag=0;
    vector<unsigned char> data;
    UserFingerprint()=default;
    UserFingerprint(int index, int flag, const vector<vector<unsigned char>>& templates):fingerIndex(index),flag(flag){
        data.resize(BS2_FINGER_TEMPLATE_SIZE * BS2_TEMPLATE_PER_FINGER);
        for(size_t i = 0; i < templates.size() && i < BS2_TEMPLATE_PER_FINGER; ++i){
            size_t offset=BS2_FINGER_TEMPLATE_SIZE*i;
            size_t copySize=std::min(templates[i].size(), (size_t)BS2_FINGER_TEMPLATE_SIZE);
            copy(templates[i].begin(), templates[i].begin()+copySize,data.begin() + offset);
            if(copySize<BS2_FINGER_TEMPLATE_SIZE){fill(data.begin()+offset+copySize,data.begin()+offset+BS2_FINGER_TEMPLATE_SIZE, 0);}
        }
    }
};

class User{
public:
    int userId=0;
    int formatVersion=0;
    int flag=0;
    int version=0;
    int fingerChecksum=0;
    int faceChecksum=0;
    int numCards=0;
    int numFingers=0;
    int numFaces=0;
    string userName = "";
    vector<UserFingerprint> userFingersPrint;
};

vector<unsigned char> base64_decode(const string& in){
    vector<unsigned char> out;
    vector<int> T(256, -1);
    for(int i=0; i<64; i++){T["ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[i]]=i;}
    int val = 0;
    int valb = -8;
    for (unsigned char c : in){
        if(T[c] == -1){continue;} 
        val = (val << 6) + T[c];
        valb += 6;
        if(valb >= 0){out.push_back(static_cast<unsigned char>((val >> valb)&0xFF));}
    }
    return out;
}

bool getUserFP(int userId,vector<UserFingerprint>& fingerprints){
    pqxx::connection c(databaseConnection);
    if(!c.is_open()){
        printf("database is not open\n");
        return false;
    }
    pqxx::work txn(c);
    string query = "SELECT finger_id, finger_print_id, fp_template FROM dic.users_bio WHERE id_user="+to_string(userId);
    pqxx::result r=txn.exec(query);
    txn.commit();
    if(r.empty()){printf("empty result from db\n");return false;}
    map<int, vector<vector<unsigned char>>> fingerGroups;

    for(const auto& row : r){
        int fingerId = row["finger_id"].as<int>();
        string fpTemplate=row["fp_template"].as<string>();
        vector<unsigned char> templateData=base64_decode(fpTemplate);
        fingerGroups[fingerId].push_back(move(templateData));
    }
    for(auto& [fingerId, templates] : fingerGroups){fingerprints.emplace_back(fingerId, 0, templates);}
    return !fingerprints.empty();
}

bool getUsersToUpload(vector<User>& bioUsers, bool all){
    pqxx::connection c(databaseConnection);
    if(!c.is_open()){
        printf("database is not open\n");
        return false;
    }
    pqxx::work txn(c);
    string query = R"(WITH _t AS (SELECT id_user, count(DISTINCT finger_id) AS num_fingers FROM billing.dic.users_bio GROUP BY id_user) SELECT _t.* FROM _t INNER JOIN billing.dic.v_users u ON u.id = _t.id_user AND u.active)";
    if(!all){query+=R"(INNER JOIN dic.users_bio_upd bu ON bu.id_user = _t.id_user AND bu.date_scan > COALESCE(bu.date_enroll, '19000101'::date))";}
    pqxx::result r=txn.exec(query);
    txn.commit();

    if(r.empty()){printf("empty result from db\n");return false;}
    printf("%zu rows from db\n",r.size());
    for(const auto& row : r){
        int idUser = row["id_user"].as<int>();
        int numFingers = row["num_fingers"].as<int>();
        vector<UserFingerprint> fps;
        if(!getUserFP(idUser, fps)){printf("no fingerprints for user %d, skipping\n", idUser);continue;}
        User user;
        user.userId = idUser;
        user.numFingers = numFingers;
        user.userFingersPrint = move(fps);
        bioUsers.push_back(move(user));
    }
    printf("%zu users ready for upload\n", bioUsers.size());
    return !bioUsers.empty();
}

bool userListComparable(std::vector<UserBioInfo>& databaseUsers,std::vector<UserBioInfo>& deviceUsers,std::string& errorMessage){
    try{
        pqxx::connection c(databaseConnection);
        if(!c.is_open()){
            errorMessage = "database is not open";
            return false;
        }
        
        pqxx::work txn(c);
        string query = R"(WITH _t AS (SELECT id_user, count(DISTINCT finger_id) AS num_fingers FROM billing.dic.users_bio GROUP BY id_user) SELECT _t.* FROM _t INNER JOIN billing.dic.v_users u ON u.id = _t.id_user AND u.active)";
        pqxx::result r=txn.exec(query);
        txn.commit();
        databaseUsers.clear();
        deviceUsers.clear();

        for(const auto& row:r){
            UserBioInfo info;
            info.id_user = row["id_user"].as<long>();
            info.num_fingers = row["num_fingers"].as<int>();
            databaseUsers.push_back(info);
        }
    
        bioStarSemaphore.acquire();

        try{
            char* uidListObj=nullptr;
            uint32_t numUid=0;
            int getUserResult=BS2_GetUserList(context, deviceId, &uidListObj, &numUid, nullptr);
            
            if(getUserResult==BS_SDK_SUCCESS && numUid > 0){
                vector<BS2UserBlob> userBlobs(numUid);
                for(auto& blob:userBlobs){memset(&blob, 0, sizeof(BS2UserBlob));}
                getUserResult=BS2_GetUserInfos(context, deviceId, uidListObj, numUid, userBlobs.data());
                
                if(getUserResult==BS_SDK_SUCCESS){
                    for(uint32_t i=0; i<numUid; i++){
                        UserBioInfo info;
                        string rawUid(userBlobs[i].user.userID);
                        try{info.id_user = stol(rawUid);}
                        catch(...){info.id_user = -1;}
                        info.num_fingers = static_cast<int>(userBlobs[i].user.numFingers);
                        deviceUsers.push_back(info);
                    }
                } 
                else{
                    errorMessage="failed to get user info from device";
                    if(uidListObj != nullptr){BS2_ReleaseObject(uidListObj);}
                    bioStarSemaphore.release();
                    return false;
                }
                if(uidListObj != nullptr){BS2_ReleaseObject(uidListObj);}
            }
        }
        catch(...){bioStarSemaphore.release();throw;}
        
        
        bioStarSemaphore.release();
        return true;
    }
    catch (const std::exception& e){
        errorMessage = e.what();
        return false;
    }
}

class UserCtrl : public HttpController<UserCtrl> {
    public:
        METHOD_LIST_BEGIN
            ADD_METHOD_TO(UserCtrl::pingEndpoint, "/ping", Get); 
            ADD_METHOD_TO(UserCtrl::syncHandlerSingle, "/enroll/sync", Post);
            ADD_METHOD_TO(UserCtrl::syncHandlerAll, "/enroll/sync-all", Post);
            ADD_METHOD_TO(UserCtrl::deleteUnusedUsers,"/enroll/deleteUnused",Delete);
            ADD_METHOD_TO(UserCtrl::deleteUser,"/enroll/deleteUser",Delete);
        METHOD_LIST_END

        void pingEndpoint(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            Value json;
            json["status"]="success";
            json["message"]="PONG";
            json["code"]=200;
            auto resp=HttpResponse::newHttpJsonResponse(json);
            resp->setStatusCode(k200OK);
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

        void deleteUnusedUsers(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            bioStarSemaphore.acquire();
            try{                
                vector<UserBioInfo>databaseUsers;
                vector<UserBioInfo>deviceUsers;
                string errorMessage;

                bool success = userListComparable(databaseUsers, deviceUsers, errorMessage);
                if(!success){
                    bioStarSemaphore.release();
                    Value json;
                    json["error"] = "failed to get user lists";
                    json["message"] = errorMessage;
                    json["code"] = 500;
                    auto resp = HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k500InternalServerError);
                    callback(resp);
                    return;
                }

                unordered_set<long>dbUserIds;
                for(const auto& user:databaseUsers){dbUserIds.insert(user.id_user);}
                vector<string>usersToDelete;
                for(const auto& deviceUser:deviceUsers){if(dbUserIds.find(deviceUser.id_user)==dbUserIds.end()){usersToDelete.push_back(to_string(deviceUser.id_user));}}

                int deletedCount=0;
                vector<string>failedDeletions;
                for(const auto& userIdStr:usersToDelete){
                    int deleteUser=BS2_RemoveUser(context, deviceId, const_cast<char*>(userIdStr.c_str()), static_cast<uint32_t>(1));
                    if(deleteUser==BS_SDK_SUCCESS){deletedCount++;}
                    else{failedDeletions.push_back(userIdStr+" error: "+to_string(deleteUser));}
                }

                bioStarSemaphore.release();

                Value json;
                json["status"]=deletedCount>0?"success":"error";
                json["message"]=deletedCount>0?"couldn't delete "+to_string(deletedCount)+" users":"no users were deleted";
                json["total_unused"]=static_cast<int>(usersToDelete.size());
                if(!failedDeletions.empty()){
                    json["failed_deletions"]=arrayValue;
                    for(const auto& failed:failedDeletions){json["failed_deletions"].append(failed);}
                }
                json["code"]=200;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k200OK);
                callback(resp);
            }
            catch(const exception& e){
                bioStarSemaphore.release();
                Value json;
                json["error"]="backend error";
                json["message"]=e.what();
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
            }
        }

        void deleteUser(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            bioStarSemaphore.acquire();

            auto idParam = req->getParameter("id");
            if(idParam.empty()){
                bioStarSemaphore.release();
                Value json;
                json["error"] = "missing id";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }

            try{
                long userId = std::stol(idParam);
                (void)userId;
                int deleteUser=BS2_RemoveUser(context, deviceId, &idParam[0], static_cast<uint32_t>(1));
                if(deleteUser==BS_SDK_SUCCESS){
                    pqxx::connection c(databaseConnection);
                    if(!c.is_open()){
                        Value json;
                        json["status"]="error";
                        json["message"]="database error: "+to_string(deleteUser);
                        json["code"]=500;
                        auto resp=HttpResponse::newHttpJsonResponse(json);
                        resp->setStatusCode(k500InternalServerError);
                        callback(resp);
                        bioStarSemaphore.release();
                        return;
                    }

                    pqxx::work txn(c);
                    string query = "DELETE FROM dic.users_bio WHERE id_user="+to_string(userId);
                    pqxx::result r=txn.exec(query);
                    txn.commit();

                    Value json;
                    json["status"]="success";
                    json["message"]="user deleted successfully";
                    json["code"]=200;
                    auto resp = HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k200OK);
                    callback(resp);
                    bioStarSemaphore.release();
                    return;
                }
                else{
                    Value json;
                    json["status"]="error";
                    json["message"]="biostar error: "+to_string(deleteUser);
                    json["code"]=500;
                    auto resp=HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k500InternalServerError);
                    callback(resp);
                    bioStarSemaphore.release();
                    return;
                }
            }
            catch(const invalid_argument& e){
                Value json;
                json["error"] = "no id specified";
                json["message"] = e.what();
                json["code"]=400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                bioStarSemaphore.release();
                callback(resp);
            }
            catch(const out_of_range& e){
                Value json;
                json["error"] = "id out of range";
                json["message"] = e.what();
                json["code"]=400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                bioStarSemaphore.release();
                callback(resp);
            }

            catch(const exception& e){
                Value json;
                json["error"] = "backend error";
                json["message"] = e.what();
                json["code"]=500;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                bioStarSemaphore.release();
                callback(resp);
            }
        }
};

Task<> fetchBioStarData(){
    auto loop = app().getLoop();
    while(true){
        try{
            uint32_t maxId=0;
            uint32_t defaultPageSize=1024; //this is about week's worth of logs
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
            try{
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
                else{
                    printf("fetching error occured!\n");
                    bioStarSemaphore.release();
                    co_await sleepCoro(loop, 60s);
                    continue;
                }
            }
            catch(...){bioStarSemaphore.release(); throw;}
        }
        catch(const std::exception& e){
            printf("[ERROR] ran into an exception!!!\n%s",e.what());
        }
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
            else{printf("failed to open database at: %s\n",databaseConnection); if(context!=NULL){BS2_ReleaseContext(context);}; return 0;}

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