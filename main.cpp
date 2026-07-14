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
#include <csetjmp>
#include <cstddef>
#include <jpeglib.h>
#include <jerror.h>

using namespace std;
using namespace std::chrono_literals;
using namespace drogon;
using namespace Json;

uint32_t deviceId;
const char* databaseConnection;
void* context;
BS2SimpleDeviceInfo deviceInfo;

binary_semaphore bioStarSemaphore(1);
binary_semaphore deviceUsedSemaphore(1);

//raii helper guards bc optimization
struct SemaphoreGuard{
    binary_semaphore& sem;
    bool owns;
    explicit SemaphoreGuard(binary_semaphore& s):sem(s),owns(true){sem.acquire();}
    ~SemaphoreGuard(){if(owns){sem.release();}}
    void release(){if(owns){sem.release();owns=false;}}
    explicit operator bool() const{return owns;}
    SemaphoreGuard(const SemaphoreGuard&)=delete;
    SemaphoreGuard& operator=(const SemaphoreGuard&)=delete;
};

struct SemaphoreTryGuard{
    binary_semaphore& sem;
    bool owns;
    explicit SemaphoreTryGuard(binary_semaphore& s):sem(s),owns(s.try_acquire()){}
    ~SemaphoreTryGuard(){if(owns){sem.release();}}
    explicit operator bool() const{return owns;}
    SemaphoreTryGuard(const SemaphoreTryGuard&) = delete;
    SemaphoreTryGuard& operator=(const SemaphoreTryGuard&) = delete;
};

struct BS2ObjectGuard {
    void* obj;
    BS2ObjectGuard():obj(nullptr) {}
    template<typename T>
    explicit BS2ObjectGuard(T* o) : obj(static_cast<void*>(o)) {}
    ~BS2ObjectGuard(){ if(obj){ BS2_ReleaseObject(obj); } }
    template<typename T>
    void reset(T* o){if(obj){BS2_ReleaseObject(obj);}obj=static_cast<void*>(o);}
    void* release(){ void* tmp=obj; obj=nullptr; return tmp; }
    BS2ObjectGuard(const BS2ObjectGuard&) = delete;
    BS2ObjectGuard& operator=(const BS2ObjectGuard&) = delete;
};

struct CStringGuard {
    char* ptr;
    explicit CStringGuard(char* p = nullptr) : ptr(p) {}
    ~CStringGuard(){ if(ptr){ free(ptr); } }
    CStringGuard(CStringGuard&& other) noexcept : ptr(other.ptr) { other.ptr = nullptr; }
    CStringGuard& operator=(CStringGuard&& other) noexcept{if(this != &other){if(ptr){free(ptr);}ptr=other.ptr;other.ptr=nullptr;}return *this;}
    char* get() const{return ptr;}
    char* release(){char* tmp=ptr; ptr=nullptr; return tmp;}
    explicit operator bool() const{return ptr!=nullptr;}
    CStringGuard(const CStringGuard&)=delete;
    CStringGuard& operator=(const CStringGuard&)=delete;
};


struct UserBioInfo {
    long id_user;
    int num_fingers;
};

class UserFingerprint{
public:
    int fingerIndex=0;
    int flag=0;
    bool valid=true; //false if any template for this finger was corrupt/short - must NOT be uploaded to the device
    vector<unsigned char> data;
    UserFingerprint()=default;
    UserFingerprint(int index, int flag, const vector<vector<unsigned char>>& templates):fingerIndex(index),flag(flag){
        data.resize(BS2_FINGER_TEMPLATE_SIZE * BS2_TEMPLATE_PER_FINGER);
        if(templates.size() < BS2_TEMPLATE_PER_FINGER){
            printf("finger_id=%d has only %zu/%d templates. marking invalid\n", index, templates.size(), BS2_TEMPLATE_PER_FINGER);
            valid=false;
        }
        for(size_t i = 0; i < templates.size() && i < BS2_TEMPLATE_PER_FINGER; ++i){
            size_t offset=BS2_FINGER_TEMPLATE_SIZE*i;
            if (templates[i].size() != BS2_FINGER_TEMPLATE_SIZE){
                printf("[WARN] finger_id=%d template size %zu != expected %d - discarding this finger, it will NOT be uploaded to the device\n", index, templates[i].size(), BS2_FINGER_TEMPLATE_SIZE);
                valid=false;
                continue;
            }
            copy(templates[i].begin(), templates[i].end(), data.begin() + offset);
        }
    }
};

// mask value from docs - 0x0020
constexpr BS2_USER_MASK USER_MASK_CARD = static_cast<BS2_USER_MASK>(0x0020);

class UserCard{
public:
    int smartcardId=0;
    int type=0;
    int size=0;
    vector<unsigned char> data;
    UserCard()=default;
    UserCard(int smartcardId,int type,int size,vector<unsigned char> data):smartcardId(smartcardId),type(type),size(size),data(move(data)){}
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
    BS2UserSetting userSetting{};
    string userName = "";
    vector<UserFingerprint> userFingersPrint;
    vector<UserCard> userCards;
};

class UserUploadResult {
    int userId = 0;
    chrono::sys_time<chrono::milliseconds> updateTime;
    int result = 0;

public:
    UserUploadResult(int userId, int result) : userId(userId), updateTime(std::chrono::time_point_cast<std::chrono::milliseconds>(std::chrono::system_clock::now())), result(result){}
    int getUserId() const{return userId;}
    chrono::sys_time<chrono::milliseconds> getUpdateTime() const{return updateTime;}
    int getResult() const{return result;}
};

struct FingerPrintObject{
    int id;
    int userId;
    bool accepted=false;

    UserFingerprint fingerPrint1;
    UserFingerprint fingerPrint2;

    void Accept(){accepted=true;}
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
        if(valb >= 0){out.push_back(static_cast<unsigned char>((val >> valb)&0xFF)); valb -= 8;}
    }
    return out;
}

char* fingerprintToBase64(const uint8_t* imageData, uint32_t imageSize){
    static const char base64_table[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if(!imageData||imageSize == 0){return NULL;}
    size_t output_len=4*((imageSize + 2)/3);
    char* base64_str=(char*)malloc(output_len + 1);
    if(!base64_str){return NULL;}
    
    size_t i = 0, j = 0;
    uint32_t octet_a, octet_b, octet_c;
    uint32_t triple;
    
    while(i < imageSize){
        octet_a=i<imageSize?imageData[i++]:0;
        octet_b=i<imageSize?imageData[i++]:0;
        octet_c=i<imageSize?imageData[i++]:0;
        triple=(octet_a<<16)|(octet_b<<8)|octet_c;
        base64_str[j++]=base64_table[(triple>>18) & 0x3F];
        base64_str[j++]=base64_table[(triple>>12) & 0x3F];
        base64_str[j++]=base64_table[(triple>>6) & 0x3F];
        base64_str[j++]=base64_table[triple&0x3F];
    }

    size_t padding=(3-(imageSize % 3))%3;
    for(size_t p=0; p<padding; p++){base64_str[output_len-1-p]='=';}
    
    base64_str[output_len] = '\0';
    return base64_str;
}

struct JpegErrorManager{
    struct jpeg_error_mgr pub;
    jmp_buf setjmpBuffer;
};

void jpegErrorExit(j_common_ptr cinfo){
    JpegErrorManager* err=reinterpret_cast<JpegErrorManager*>(cinfo->err);
    longjmp(err->setjmpBuffer, 1);
}

char* grayscaleToJpegBase64(const uint8_t* pixels, uint32_t width, uint32_t height, int quality=85){
    if(!pixels||width==0||height==0){return NULL;}

    struct jpeg_compress_struct cinfo;
    JpegErrorManager jerr;
    cinfo.err=jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit=jpegErrorExit;

    unsigned char* jpegBuffer=NULL;
    unsigned long jpegSize=0;

    if(setjmp(jerr.setjmpBuffer)){
        jpeg_destroy_compress(&cinfo);
        if(jpegBuffer){free(jpegBuffer);}
        return NULL;
    }

    jpeg_create_compress(&cinfo);
    jpeg_mem_dest(&cinfo,&jpegBuffer,&jpegSize);

    cinfo.image_width=width;
    cinfo.image_height=height;
    cinfo.input_components=1;
    cinfo.in_color_space=JCS_GRAYSCALE;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo,quality,TRUE);

    jpeg_start_compress(&cinfo,TRUE);

    JSAMPROW rowPointer[1];
    while(cinfo.next_scanline<cinfo.image_height){
        rowPointer[0]=const_cast<JSAMPROW>(pixels+cinfo.next_scanline*width);
        jpeg_write_scanlines(&cinfo,rowPointer,1);
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    char* result=fingerprintToBase64(jpegBuffer,jpegSize);
    free(jpegBuffer);
    return result;
}

bool getUserFP(int userId,vector<UserFingerprint>& fingerprints){
    pqxx::connection c(databaseConnection);
    if(!c.is_open()){
        printf("database is not open\n");
        return false;
    }
    pqxx::work txn(c);
    //ONLY use dense_rank from now on to prevent database corruption on the device
    string query = "SELECT finger_id, fp_template DENSE_RANK() OVER (ORDER BY finger_id) - 1 AS device_slot FROM billing.dic.users_bio WHERE id_user="+to_string(userId)+" ORDER BY finger_id ";
    pqxx::result r=txn.exec(query);
    txn.commit();
    if(r.empty()){printf("empty result from db\n");return false;}
    map<int, vector<vector<unsigned char>>> fingerGroups;
    map<int, int> fingerSlots;

    for(const auto& row : r){
        int fingerId = row["finger_id"].as<int>();
        int deviceSlot = row["device_slot"].as<int>();
        string fpTemplate=row["fp_template"].as<string>();
        printf("getUserFP raw string len=%zu for finger_id=%d (device_slot=%d)\n", fpTemplate.length(), fingerId, deviceSlot);
        vector<unsigned char> templateData=base64_decode(fpTemplate);
        fingerGroups[fingerId].push_back(move(templateData));
        fingerSlots[fingerId]=deviceSlot;
    }
    if(fingerGroups.size() > BS2_MAX_NUM_OF_FINGER_PER_USER){printf("user %d has %zu enrolled fingerprints, device supports only %d per user - refusing to upload\n",userId, fingerGroups.size(), BS2_MAX_NUM_OF_FINGER_PER_USER);return false;}
    for(auto& [fingerId, templates] : fingerGroups){
        UserFingerprint ufp(fingerSlots[fingerId], 0, templates);
        if(!ufp.valid){
            printf("user %d: finger_id=%d is corrupted in the database. skipping it\n", userId, fingerId);
            continue;
        }
        fingerprints.push_back(move(ufp));
    }
    return !fingerprints.empty();
}

bool getUserCards(int userId, vector<UserCard>& cards){
    pqxx::connection c(databaseConnection);
    if(!c.is_open()){
        printf("database is not open\n");
        return false;
    }
    pqxx::work txn(c);
    string query = "SELECT smartcard_id, smartcard_type, smartcard_data_size, smartcard_data FROM billing.dic.users_cards WHERE id_user="+to_string(userId)+" ORDER BY smartcard_id";
    pqxx::result r=txn.exec(query);
    txn.commit();
    if(r.empty()){return false;}

    for(const auto& row : r){
        int smartcardId=row["smartcard_id"].as<int>();
        int type=row["smartcard_type"].as<int>();
        int size=row["smartcard_data_size"].as<int>();
        pqxx::bytes raw=row["smartcard_data"].as<pqxx::bytes>();
        vector<unsigned char> data(reinterpret_cast<const unsigned char*>(raw.data()), reinterpret_cast<const unsigned char*>(raw.data())+raw.size());
        cards.emplace_back(smartcardId, type, size, move(data));
    }
    return !cards.empty();
}

bool getUsersToUpload(vector<User>& bioUsers, bool all) {
    pqxx::connection c(databaseConnection);
    if (!c.is_open()){
        printf("database is not open\n");
        return false;
    }

    string query = R"(WITH users_with_bio AS (SELECT DISTINCT id_user FROM billing.dic.users_bio), users_with_cards AS (SELECT DISTINCT id_user FROM billing.dic.users_cards),all_users AS (SELECT id_user FROM users_with_bio UNION SELECT id_user FROM users_with_cards) SELECT au.id_user FROM all_users au INNER JOIN billing.dic.v_users u ON u.id = au.id_user AND u.active )";
    if(!all){query += R"(INNER JOIN billing.dic.users_bio_upd bu ON bu.id_user = au.id_user WHERE bu.date_scan > COALESCE(bu.date_enroll, '1900-01-01'::date))";
    }

    pqxx::work txn(c);
    pqxx::result r = txn.exec(query);
    txn.commit();

    if (r.empty()) {
        printf("empty result from db\n");
        return false;
    }

    printf("%zu rows from db\n", r.size());

    for (const auto& row : r) {
        int idUser = row["id_user"].as<int>();
        vector<UserFingerprint> fps;
        bool hasFps=getUserFP(idUser, fps);
        vector<UserCard> cards;
        bool hasCards=getUserCards(idUser, cards);
        if(!hasFps && !hasCards){printf("user %d has no fingerprints or cards, skipping\n", idUser);continue;}

        User user;
        user.userId = idUser;
        user.numFingers = static_cast<int>(fps.size());
        user.userFingersPrint = move(fps);
        user.numCards = static_cast<int>(cards.size());
        user.userCards = move(cards);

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
    
        SemaphoreGuard bioGuard(bioStarSemaphore);

        char* uidListObj=nullptr;
        uint32_t numUid=0;
        int getUserResult=BS2_GetUserList(context, deviceId, &uidListObj, &numUid, nullptr);
        
        if(getUserResult==BS_SDK_SUCCESS && numUid > 0){
            BS2ObjectGuard uidGuard(uidListObj);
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
                return false;
            }
        }
        
        return true;
    }
    catch (const std::exception& e){
        errorMessage = e.what();
        return false;
    }
}

vector<UserUploadResult> UploadUsers(vector<User> bioUsers){
    vector<UserUploadResult> uur;
    for(int i=0;i<bioUsers.size();i++){
        User& bioUser=bioUsers[i];
        BS2User user;
        memset(&user, 0, sizeof(BS2User));

        /*there might be an error if SDK expects a null terminator at the end of byte array*/
        string userIdStr=to_string(bioUser.userId);
        size_t copyLen=min(userIdStr.length(),(size_t)BS2_USER_ID_SIZE-1);
        memcpy(user.userID, userIdStr.c_str(), copyLen);
        //user->userID[copyLen] = '\0'; uncimment this if stuff breaks

        user.formatVersion=static_cast<uint8_t>(bioUser.formatVersion);
        user.flag=static_cast<uint8_t>(bioUser.flag);
        user.version=static_cast<uint8_t>(bioUser.version);
        user.fingerChecksum=static_cast<uint8_t>(bioUser.fingerChecksum);
        user.faceChecksum=static_cast<uint8_t>(bioUser.faceChecksum);

        size_t validCardCount = deviceInfo.cardSupported ? bioUser.userCards.size() : 0;
        user.numCards=static_cast<unsigned char>(validCardCount);
        size_t validFingerCount = static_cast<size_t>(count_if(
            bioUser.userFingersPrint.begin(), bioUser.userFingersPrint.end(),
            [](const UserFingerprint& f){return f.valid;}));
        user.numFingers=deviceInfo.fingerSupported ? static_cast<unsigned char>(validFingerCount) : 0;
        user.numFaces=deviceInfo.faceSupported ? static_cast<unsigned char>(bioUser.numFaces) : 0;

        BS2UserBlob userBlob[1];
        memset(&userBlob[0], 0, sizeof(BS2UserBlob));
        userBlob[0].user=user;
        userBlob[0].setting.startTime = 0;
        userBlob[0].setting.endTime = 0;
        /*
        if(deviceInfo.fingerSupported && bioUser.numFingers > 0){userBlob[0].setting.fingerAuthMode=0;} 
        else{userBlob[0].setting.fingerAuthMode = 254;}
        if (deviceInfo.cardSupported && bioUser.numCards > 0) {
            if(bioUser.numFingers > 0){userBlob[0].setting.cardAuthMode=3;} 
            else{userBlob[0].setting.cardAuthMode=2;}
        } 
        else{userBlob[0].setting.cardAuthMode = 254;}
        */
        userBlob[0].setting.cardAuthMode=2;
        userBlob[0].setting.fingerAuthMode=0;
        userBlob[0].setting.idAuthMode = 7;
        userBlob[0].setting.securityLevel = 0;

        printf("cardAuthMode:%d\n",userBlob[0].setting.cardAuthMode);
        printf("fingerAuthMode:%d\n",userBlob[0].setting.fingerAuthMode);

        fill_n(userBlob[0].user_name, BS2_USER_NAME_LEN, 0); //user_name not name like in docs (i'm guessing)
        if (deviceInfo.userNameSupported) {
            string& userNameStr = bioUser.userName;
            size_t copyLength = min(userNameStr.length(), static_cast<size_t>(BS2_USER_NAME_LEN));
            memcpy(userBlob[0].user_name, userNameStr.c_str(), copyLength);
        }

        userBlob[0].user_photo.size=0;
        fill_n(userBlob[0].user_photo.data, BS2_USER_PHOTO_SIZE, 0);//no photos
        fill_n(userBlob[0].pin, BS2_PIN_HASH_SIZE, 0); // no pins
        unique_ptr<BS2CSNCard[]> cardObjsGuard;
        unique_ptr<BS2Fingerprint[]> fingerObjsGuard;

        if(validCardCount>0){
            cardObjsGuard=make_unique<BS2CSNCard[]>(validCardCount);
            userBlob[0].cardObjs=cardObjsGuard.get();
            for(size_t c=0;c<validCardCount;c++){
                const UserCard& uc=bioUser.userCards[c];
                BS2CSNCard& csn=userBlob[0].cardObjs[c];
                memset(&csn, 0, sizeof(BS2CSNCard));
                csn.type=static_cast<uint8_t>(uc.type);
                csn.size=static_cast<uint8_t>(BS2_CARD_DATA_SIZE); //must be the fixed value 32 (why?)
                size_t copyLen=min(uc.data.size(),static_cast<size_t>(BS2_CARD_DATA_SIZE));
                memcpy(csn.data, uc.data.data(), copyLen);
            }
        }
        else{userBlob[0].cardObjs=nullptr;} //no cards
        userBlob[0].faceObjs=nullptr; //no faces
        fill_n(userBlob[0].accessGroupId, BS2_MAX_ACCESS_GROUP_PER_USER, 0); //no access groups

        if(user.numFingers>0){
            fingerObjsGuard=make_unique<BS2Fingerprint[]>(validFingerCount);
            userBlob[0].fingerObjs=fingerObjsGuard.get();
            BS2Fingerprint* currFingerObjs=userBlob[0].fingerObjs;
            size_t written=0;
            for(const auto& ufp : bioUser.userFingersPrint){
                if(!ufp.valid){continue;}
                if(written>=validFingerCount){break;} //extra safety net it should never trigger
                unsigned char fingerIndex=static_cast<unsigned char>(ufp.fingerIndex);
                unsigned char fingerFlag=static_cast<unsigned char>(ufp.flag);
                const auto& templateData = ufp.data;

                unsigned char* bytePtr=reinterpret_cast<unsigned char*>(currFingerObjs);
                *bytePtr=fingerIndex;bytePtr++;
                *bytePtr=fingerFlag;bytePtr+=3;
                size_t templateSize=BS2_TEMPLATE_PER_FINGER*BS2_FINGER_TEMPLATE_SIZE;
                memcpy(bytePtr,templateData.data(),templateSize);

                bytePtr+=templateSize;
                currFingerObjs=reinterpret_cast<BS2Fingerprint*>(bytePtr);
                written++;
            }
        }
        else{userBlob[0].fingerObjs=nullptr;}

        printf("TRYING TO ENROLL NOW\n");
        int enrollResult=BS2_EnrolUser(context,deviceId,userBlob,1,1);
        printf("enroll result = %d\n",enrollResult);


        bool cardsOk=true; //stays true when there's nothing to do
        if(enrollResult==BS_SDK_SUCCESS && deviceInfo.cardSupported && !bioUser.userCards.empty()){
            size_t cardCount=bioUser.userCards.size();

            BS2UserBlob cardBlob;
            memset(&cardBlob, 0, sizeof(BS2UserBlob));
            cardBlob.user=user;
            cardBlob.user.numCards=static_cast<unsigned char>(cardCount);
            auto cardBlobObjsGuard=make_unique<BS2CSNCard[]>(cardCount);
            cardBlob.cardObjs=cardBlobObjsGuard.get();

            for(size_t c=0;c<cardCount;c++){
                const UserCard& uc=bioUser.userCards[c];
                BS2CSNCard& csn=cardBlob.cardObjs[c];
                memset(&csn, 0, sizeof(BS2CSNCard));
                csn.type=static_cast<uint8_t>(uc.type);
                csn.size=static_cast<uint8_t>(BS2_CARD_DATA_SIZE); //must be the fixed value 32 (why?)
                size_t copyLen=min(uc.data.size(),static_cast<size_t>(BS2_CARD_DATA_SIZE));
                memcpy(csn.data, uc.data.data(), copyLen);
            }

            printf("trying to push %zu cards\n", cardCount);
            int cardUpdateResult=BS2_PartialUpdateUser(context,deviceId,USER_MASK_CARD,&cardBlob,1);
            printf("card partial update result: %d\n", cardUpdateResult);
            cardsOk=(cardUpdateResult==BS_SDK_SUCCESS);

        }

        (enrollResult==BS_SDK_SUCCESS && cardsOk) ? uur.emplace_back(bioUser.userId,1) : uur.emplace_back(bioUser.userId,0);
    }
    return uur;
}

void readyToScanAction(void* context, uint32_t deviceId){
    BS2Action action={0};

    action.deviceID=deviceId;
    action.type=11;
    action.stopFlag=0;
    action.delay=0;

    action.led.count=1;

    action.led.signal[0].color=3;
    action.led.signal[0].duration=200;
    action.led.signal[0].delay=200;

    action.led.signal[1].color=3;
    action.led.signal[1].duration=200;
    action.led.signal[1].delay=200;

    action.led.signal[2].color=3;
    action.led.signal[2].duration=200;
    action.led.signal[2].delay=0;
    
    int result=BS2_RunAction(context, deviceId, &action);
    if(result!=BS_SDK_SUCCESS){printf("failed to run LED action: %d\n", result);}

    BS2Action buzzerAction = {0};
    buzzerAction.deviceID = deviceId;
    buzzerAction.type = 10;
    buzzerAction.stopFlag = 0;
    buzzerAction.delay = 0;

    buzzerAction.buzzer.count=1;
    buzzerAction.buzzer.signal[0].tone=2;
    buzzerAction.buzzer.signal[0].duration=200;
    buzzerAction.buzzer.signal[0].delay=0;
    buzzerAction.buzzer.signal[0].fadeout=0;
    
    result=BS2_RunAction(context, deviceId, &buzzerAction);
    if(result != BS_SDK_SUCCESS){printf("failed to run buzzer action: %d\n", result);}
}

static void OnReadyToScanCallback(BS2_DEVICE_ID deviceId, uint32_t sequence){
    printf("device is being set into scanning mode\n");
    readyToScanAction(context,deviceId);
}

void printFingerprintConfig(const BS2FingerprintConfig& config) {
    printf("securityLevel:%u\n", config.securityLevel);
    printf("fastMode:%u\n", config.fastMode);
    printf("sensitivity:%u\n", config.sensitivity);
    printf("sensorMode:%u\n", config.sensorMode);
    printf("templateFormat:%u (0x%04X)\n", config.templateFormat, config.templateFormat);
    printf("scanTimeout:%u ms\n", config.scanTimeout);
    printf("successiveScan:%u\n", config.successiveScan);
    printf("advancedEnrollment:%u\n", config.advancedEnrollment);
    printf("showImage:%u\n", config.showImage);
    printf("lfdLevel:%u\n", config.lfdLevel);
    printf("checkDuplicate:%s\n", config.checkDuplicate ? "true" : "false");
    
    printf("reserved3:");
    for(int i = 0; i < 31; i++) {
        printf("%02X ", config.reserved3[i]);
    }
    printf("\n");
}

class UserCtrl : public HttpController<UserCtrl> {
    public:
        METHOD_LIST_BEGIN
            ADD_METHOD_TO(UserCtrl::pingEndpoint, "/ping", Get); 
            ADD_METHOD_TO(UserCtrl::syncHandler, "/enroll/sync", Post);
            ADD_METHOD_TO(UserCtrl::deleteUnusedUsers,"/enroll/deleteUnused",Delete); //tested, works perfectly
            ADD_METHOD_TO(UserCtrl::deleteUser,"/enroll/deleteUser",Delete);
            ADD_METHOD_TO(UserCtrl::deleteFingerprint,"/enroll/deleteFingerprint",Delete);
            ADD_METHOD_TO(UserCtrl::deleteKeycard,"/enroll/deleteKeycard",Delete);
            ADD_METHOD_TO(UserCtrl::scanNewUser,"/enroll/scanNewUser",Post);
            ADD_METHOD_TO(UserCtrl::scanNewCard,"/enroll/scanNewCard",Post);
            ADD_METHOD_TO(UserCtrl::scanToDb,"/enroll/scanToDb",Post);
            ADD_METHOD_TO(UserCtrl::getAllUsers,"/enroll/getAllUsers",Get);
            ADD_METHOD_TO(UserCtrl::loadFP,"/enroll/loadFP",Get);
            ADD_METHOD_TO(UserCtrl::loadCards,"/enroll/loadCards",Get);
        METHOD_LIST_END

        void pingEndpoint(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            /*bioStarSemaphore.acquire();
            BS2FingerprintConfig config;
            int fpInfo=BS2_GetFingerprintConfig(context, deviceId, &config);
            if(fpInfo==BS_SDK_SUCCESS){printFingerprintConfig(config);}
            else{printf("what the fuck are you doing?\n");}
            bioStarSemaphore.release();*/
            Value json;
            json["status"]="success";
            json["message"]="PONG";
            json["code"]=200;
            auto resp=HttpResponse::newHttpJsonResponse(json);
            resp->setStatusCode(k200OK);
            callback(resp);
        }

        void syncHandler(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            auto allParam = req->getParameter("all");
            if(allParam.empty()){
                Value json;
                json["error"] = "missing parameters";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }
            printf("trying to sync now!\n");
            vector<User> bioUsers;
            bool allCheck;
            istringstream(allParam)>>boolalpha>>allCheck;

            vector<UserUploadResult> uploadResult;
            {
                SemaphoreGuard guard(bioStarSemaphore);

                if(!getUsersToUpload(bioUsers,allCheck)){
                    Value json;
                    json["status"]="success";
                    json["message"]="no users to sync";
                    json["code"]=200;
                    auto resp=HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k200OK);
                    callback(resp);
                    return;
                }

                try{uploadResult=UploadUsers(bioUsers);}
                catch(const exception& e){
                    Value json;
                    json["status"]="error";
                    json["message"]=e.what();
                    json["code"]=500;
                    auto resp=HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k500InternalServerError);
                    callback(resp);
                    return;
                }
            }

            if(uploadResult.size()==0||uploadResult.empty()){
                Value json;
                json["status"]="error";
                json["message"]="no users to upload";
                json["code"]=400;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }

            pqxx::connection c(databaseConnection);
            if(!c.is_open()){
                Value json;
                json["status"]="error";
                json["message"]="database error";
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }

            pqxx::work txn(c);
            int successCount=0;
            Value failedUsers=arrayValue;
            for(const auto& item : uploadResult){
                if(item.getResult()!=1){
                    failedUsers.append(item.getUserId());
                    continue;
                }
                auto time_t = chrono::system_clock::to_time_t(item.getUpdateTime());
                char buffer[64];
                strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", localtime(&time_t));
                string query="UPDATE billing.dic.users_bio_upd SET date_enroll=" + txn.quote(string(buffer)) + " WHERE id_user=" + txn.quote(item.getUserId()) + ";";
                txn.exec(query);
                successCount++;
            }
            txn.commit();

            Value json;
            json["status"]=failedUsers.empty() ? "success" : "partial_success";
            json["message"]=to_string(successCount)+" uploaded, "+to_string(failedUsers.size())+" failed";
            json["failed_users"]=failedUsers;
            json["code"]=200;
            auto resp=HttpResponse::newHttpJsonResponse(json);
            resp->setStatusCode(k200OK);
            callback(resp);
        }

        void deleteUnusedUsers(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            try{
                vector<UserBioInfo>databaseUsers;
                vector<UserBioInfo>deviceUsers;
                string errorMessage;

                bool success = userListComparable(databaseUsers, deviceUsers, errorMessage);
                if(!success){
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
                {
                    SemaphoreGuard guard(bioStarSemaphore);
                    for(const auto& userIdStr:usersToDelete){
                        int deleteUser=BS2_RemoveUser(context, deviceId, const_cast<char*>(userIdStr.c_str()), static_cast<uint32_t>(1));
                        if(deleteUser==BS_SDK_SUCCESS){deletedCount++;}
                        else{failedDeletions.push_back(userIdStr+" error: "+to_string(deleteUser));}
                    }
                }

                Value json;
                if(deletedCount > 0 && failedDeletions.empty()){
                    json["status"]="success";
                    json["message"]="successfully deleted "+to_string(deletedCount)+" users";
                }
                else if(deletedCount > 0 && !failedDeletions.empty()){
                    json["status"]="partial";
                    json["message"]="deleted "+to_string(deletedCount)+" users. failed to delete "+to_string(failedDeletions.size())+" users";
                }
                else{
                    json["status"]="error";
                    json["message"]="no users were deleted";
                }
                
                json["total_unused"]=static_cast<int>(usersToDelete.size());
                json["deleted_count"] = deletedCount;
                json["failed_count"] = static_cast<int>(failedDeletions.size());
                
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
            auto idParam = req->getParameter("id");
            if(idParam.empty()){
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
                int deleteUser;
                {
                    SemaphoreGuard guard(bioStarSemaphore);
                    deleteUser=BS2_RemoveUser(context, deviceId, &idParam[0], static_cast<uint32_t>(1));
                }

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
                        return;
                    }

                    pqxx::work txn(c);
                    txn.exec("DELETE FROM billing.dic.users_bio WHERE id_user="+to_string(userId));
                    txn.exec("DELETE FROM billing.dic.users_cards WHERE id_user="+to_string(userId));
                    txn.commit();

                    Value json;
                    json["status"]="success";
                    json["message"]="user deleted successfully";
                    json["code"]=200;
                    auto resp = HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k200OK);
                    callback(resp);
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
                callback(resp);
            }
            catch(const out_of_range& e){
                Value json;
                json["error"] = "id out of range";
                json["message"] = e.what();
                json["code"]=400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
            }

            catch(const exception& e){
                Value json;
                json["error"] = "backend error";
                json["message"] = e.what();
                json["code"]=500;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
            }
        }

        void deleteFingerprint(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            auto idParam=req->getParameter("id");
            auto fpParam=req->getParameter("fp_id");
            if(idParam.empty()||fpParam.empty()){
                Value json;
                json["error"] = "missing id";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }

            int userId=stoi(idParam);
            int fingerId=stoi(fpParam);

            pqxx::connection c(databaseConnection);
            if(!c.is_open()){
                Value json;
                json["status"]="error";
                json["message"]="database error";
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }
            try{
                pqxx::work txn(c);
                string query = "DELETE FROM billing.dic.users_bio WHERE id_user = $1 AND finger_id = $2";
                string bioUpd=R"( INSERT INTO billing.dic.users_bio_upd (id_user, date_scan) VALUES ($1, now()) ON CONFLICT (id_user)  DO UPDATE SET date_scan = now() )";
                txn.exec_params(bioUpd, userId);
                txn.exec_params(query, userId, fingerId);
                txn.commit();
            }
            catch(const std::exception& e){
                Value json;
                json["status"]="error";
                json["message"]=e.what();
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }

            Value json;
            json["status"] = "success";
            json["message"] = "deleted successfully";
            json["code"] = 200;
            auto resp = HttpResponse::newHttpJsonResponse(json);
            resp->setStatusCode(k200OK);
            callback(resp);
        }

        void deleteKeycard(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            auto idParam = req->getParameter("id");
            auto kcParam = req->getParameter("kc_id");
            if(idParam.empty()||kcParam.empty()){
                Value json;
                json["error"] = "missing id";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }

            int userId=stoi(idParam);
            int keycardId=stoi(kcParam);

            pqxx::connection c(databaseConnection);
            if(!c.is_open()){
                Value json;
                json["status"]="error";
                json["message"]="database error";
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }
            try{
                pqxx::work txn(c);
                string query = "DELETE FROM billing.dic.users_cards WHERE id_user = $1 AND smartcard_id = $2";
                string bioUpd=R"( INSERT INTO billing.dic.users_bio_upd (id_user, date_scan) VALUES ($1, now()) ON CONFLICT (id_user)  DO UPDATE SET date_scan = now() )";
                txn.exec_params(bioUpd, userId);
                txn.exec_params(query, userId, keycardId);
                txn.commit();
            }
            catch(const std::exception& e){
                Value json;
                json["status"]="error";
                json["message"]=e.what();
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }

            Value json;
            json["status"] = "success";
            json["message"] = "deleted successfully";
            json["code"] = 200;
            auto resp = HttpResponse::newHttpJsonResponse(json);
            resp->setStatusCode(k200OK);
            callback(resp);
        }

        void scanNewUser(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            auto idParam = req->getParameter("id");
            if(idParam.empty()){
                Value json;
                json["error"] = "missing id";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }

            BS2Fingerprint finger={0};
            uint32_t outQuality=0;
            uint32_t imageWidth=0;
            uint32_t imageHeight=0;
            char* base64String=nullptr;
            {
                SemaphoreGuard bioGuard(bioStarSemaphore);
                SemaphoreGuard deviceGuard(deviceUsedSemaphore);

                uint32_t quality=50;
                uint8_t templateFormat=0;

                int scanFinger=BS_SDK_SUCCESS;
                for(uint32_t templateIndex=0; templateIndex<BS2_TEMPLATE_PER_FINGER; templateIndex++){
                    scanFinger=BS2_ScanFingerprintEx(context,deviceId,&finger,templateIndex,quality,templateFormat,&outQuality,OnReadyToScanCallback);
                    if(scanFinger!=BS_SDK_SUCCESS){
                        Value json;
                        json["error"] = "error while scanning finger";
                        json["code"] = 500;
                        auto resp = HttpResponse::newHttpJsonResponse(json);
                        resp->setStatusCode(k500InternalServerError);
                        callback(resp);
                        return;
                    }
                }
                int verifyFinger=BS2_VerifyFingerprint(context,deviceId,&finger);
                if(verifyFinger!=BS_SDK_SUCCESS){
                    printf("verify failed: %d\n", verifyFinger);
                    Value json;
                    json["error"] = "the two scans don't look like the same finger, please scan again";
                    json["code"] = 400;
                    auto resp = HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k400BadRequest);
                    callback(resp);
                    return;
                }

                uint8_t* imageObj=NULL;
                /*
                NOTE TO SELF
                sdk says it should be IN, but it's actually OUT. if it breaks (once again)
                then change values to 288 and 320
                */
                int getImage=BS2_GetLastFingerprintImage(context,deviceId,&imageObj,&imageWidth,&imageHeight);
                if(getImage!=BS_SDK_SUCCESS||imageObj==NULL){
                    Value json;
                    json["error"] = "error generating image";
                    json["code"] = 500;
                    auto resp = HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k500InternalServerError);
                    callback(resp);
                    return;
                }

                BS2ObjectGuard imageGuard(imageObj);

                base64String=grayscaleToJpegBase64(imageObj, imageWidth, imageHeight);
                if(!base64String){
                    Value json;
                    json["error"] = "error encoding fingerprint image to jpeg";
                    json["code"] = 500;
                    auto resp = HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k500InternalServerError);
                    callback(resp);
                    return;
                }
                printf("got an image!! jpeg size: %zu bytes (base64)\n", strlen(base64String));

            }

            CStringGuard base64Guard(base64String);

            CStringGuard t1Guard(fingerprintToBase64(finger.data[0], BS2_FINGER_TEMPLATE_SIZE));
            CStringGuard t2Guard(fingerprintToBase64(finger.data[1], BS2_FINGER_TEMPLATE_SIZE));
            const char* template1Base64=t1Guard.get();
            const char* template2Base64=t2Guard.get();

            printf("[DEBUG] template1 raw len: %zu, template2 raw len: %zu (expect 512 each)\n",template1Base64?strlen(template1Base64):0,template2Base64?strlen(template2Base64):0);
            if(!template1Base64||!template2Base64){
                Value json;
                json["error"] = "error encoding fingerprint templates";
                json["code"] = 500;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }

            pqxx::connection c(databaseConnection);
            if(!c.is_open()){
                Value json;
                json["status"]="error";
                json["message"]="database error";
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }

            int maxFingerId=0;
            try{
                pqxx::work txn(c);
                string query = "SELECT COALESCE(MAX(finger_id), 0) as max_finger_id FROM billing.dic.users_bio WHERE id_user=" + idParam;
                pqxx::result result = txn.exec(query);
                if(!result.empty()) {maxFingerId = result[0][0].as<int>(0);}
                txn.commit();
            }
            catch(const std::exception& e){
                Value json;
                json["status"]="error";
                json["message"]=e.what();
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }

            int newFingerId=maxFingerId+1;

            //in case there is a race condition
            int existingCount = 0;
            try{
                pqxx::work txn(c);
                string query="SELECT COUNT(*) FROM billing.dic.users_bio WHERE id_user=" + idParam + " AND finger_id=" + to_string(newFingerId);
                pqxx::result result=txn.exec(query);
                if(!result.empty()){existingCount=result[0][0].as<int>(0);}
                txn.commit();
            }
            catch(const std::exception& e){
                Value json;
                json["status"]="error";
                json["message"]=e.what();
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }

            printf("finished working with db\n");
            if(existingCount>0){
                Value json;
                json["status"] = "error";
                json["message"] = "finger_id collision, please try again";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }

            auto buildPrint = [&](int fingerPrintId, const char* templateBase64) -> Value{
                Value print = objectValue;
                print["id_user"] = idParam;
                print["finger_id"] = newFingerId;
                print["finger_print_id"] = fingerPrintId;
                print["fp_retcode"] = 1; //idk what this is
                print["fp_score"] = outQuality;
                print["fp_template"] = templateBase64;
                print["fp_image_width"] = imageWidth;
                print["fp_image_height"] = imageHeight;
                print["fp_image_format"] = "jpg";
                print["fp_image_data"] = base64String;
                return print;
            };

            Value prints = arrayValue;
            prints.append(buildPrint(1, template1Base64));
            prints.append(buildPrint(2, template2Base64));

            Value json;
            json["status"]="success";
            json["code"]=200;
            json["id_user"]=idParam;
            json["finger_id"]=newFingerId;
            json["prints"]=prints;

            auto resp=HttpResponse::newHttpJsonResponse(json);
            resp->setStatusCode(k200OK);
            callback(resp);
            return;
        }

        void scanNewCard(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback) {
            auto idParam=req->getParameter("id");
            if(idParam.empty()){
                Value json;
                json["error"] = "missing id";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }
            
            BS2Card card={0};
            int startScan;
            {
                SemaphoreGuard bioGuard(bioStarSemaphore);
                SemaphoreGuard deviceGuard(deviceUsedSemaphore);
                startScan=BS2_ScanCard(context, deviceId, &card, OnReadyToScanCallback);
            }
            printf("scan returned: %d\n", startScan);
            if(startScan!=BS_SDK_SUCCESS){
                printf("failed to start scan with code: %d\n", startScan);
                Value json;
                json["error"] = "failed to start scan";
                json["code"] = 500;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }
            
            if(card.isSmartCard==0){
                printf("card type: csn (0x%02X)\n", card.card.type);
                printf("card size: %d\n", card.card.size);

                bool hasData=false;
                int startIdx=-1;
                for(int i=0;i<card.card.size&&i<32;i++){if(card.card.data[i]!=0) {if(!hasData){startIdx=i;hasData=true;}}}
                if(!hasData) {
                    printf("card is all zeros\n");
                    Value json;
                    json["status"] = "error";
                    json["error"] = "card is empty";
                    json["code"] = 400;
                    auto resp = HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k400BadRequest);
                    callback(resp);
                    return;
                }

                int uidSize = card.card.size - startIdx;
                printf("uid size: %d bytes\n", uidSize);

                char uidStr[128] = {0};
                int offset = 0;

                for(int i = startIdx; i < card.card.size && i < 32 && offset < 120; i++){
                    offset+=snprintf(uidStr+offset,sizeof(uidStr)-offset,"%02X",card.card.data[i]);
                    if(i<card.card.size-1&&offset<120){offset+=snprintf(uidStr+offset,sizeof(uidStr)-offset,":");}
                }
                
                printf("uid: %s\n", uidStr);

                string cardTypeStr;
                //4 byte
                if(uidSize==4){cardTypeStr="mifare classic";printf("card is mifare classic\n");}
                //7 byte
                else if(uidSize==7){cardTypeStr="mifare ultralight";printf("card is mifare ultralight\n");}
                //8 byte
                else if(uidSize==8){cardTypeStr="mifare"; printf("card is mifare\n");}
                //??? 
                else{cardTypeStr = "unknown";printf("card is unknown (%d bytes)\n", uidSize);}

                printf("card scanned: %s\n", cardTypeStr.c_str());

                CStringGuard dataGuard(fingerprintToBase64(card.card.data, card.card.size));
                if(!dataGuard){
                    Value json;
                    json["status"] = "error";
                    json["error"] = "error encoding card data";
                    json["code"] = 500;
                    auto resp = HttpResponse::newHttpJsonResponse(json);
                    resp->setStatusCode(k500InternalServerError);
                    callback(resp);
                    return;
                }

                Value json;
                json["status"] = "success";
                json["code"] = 200;
                json["id_user"] = idParam;
                json["smartcard_type"] = static_cast<int>(card.card.type);
                json["smartcard_header"] = string(uidStr);
                json["smartcard_data_size"] = static_cast<int>(card.card.size);
                json["smartcard_data"] = dataGuard.get();

                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k200OK);
                callback(resp);
                return;
            } 
            else{
                Value json;
                json["status"] = "error";
                json["error"] = "smart cards not supported";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }
        }

        void scanToDb(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            auto json = req->getJsonObject();
            if(!json){
                Value result;
                result["status"] = "error";
                result["message"] = "invalid json body";
                result["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(result);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }

            const Json::Value& scans = (*json)["scans"];
            const Json::Value& cards = (*json)["cards"];
            bool hasScans = scans.isArray() && scans.size() > 0;
            bool hasCards = cards.isArray() && cards.size() > 0;
            if(!hasScans && !hasCards){
                Value result;
                result["status"] = "error";
                result["message"] = "at least one of scans/cards arrays is required";
                result["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(result);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }

            pqxx::connection c(databaseConnection);
            if(!c.is_open()){
                Value json;
                json["status"]="error";
                json["message"]="database error";
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }

            if (hasScans){
                for(Value::ArrayIndex i=0; i<scans.size(); ++i){
                    const Value& item = scans[i];
                    int id_user=0;
                    try{
                        string id_user_str = item["id_user"].asString();
                        if(id_user_str.empty()){
                            Value json;
                            json["status"]="error";
                            json["message"]="incorrect user id";
                            json["code"]=400;
                            auto resp=HttpResponse::newHttpJsonResponse(json);
                            resp->setStatusCode(k400BadRequest);
                            callback(resp);
                            return;
                        }
                        id_user = std::stoi(id_user_str);
                    }
                    catch (const exception& e) {
                        Value result;
                        result["status"] = "error";
                        result["message"] = "invalid user id format: " + std::string(e.what());
                        result["code"] = 400;
                        auto resp = HttpResponse::newHttpJsonResponse(result);
                        resp->setStatusCode(k400BadRequest);
                        callback(resp);
                        return;
                    }

                    int finger_id=item["finger_id"].asInt();
                    int finger_print_id=item["finger_print_id"].asInt();
                    int fp_retcode=item["fp_retcode"].asInt();
                    int fp_score=item["fp_score"].asInt();
                    string fp_template=item["fp_template"].asString();
                    printf("fp_template received in scanToDb, len=%zu (expect 512)\n", fp_template.length());
                    int fp_image_width=item["fp_image_width"].asInt();
                    int fp_image_height=item["fp_image_height"].asInt();
                    string fp_image_format=item["fp_image_format"].asString();
                    string fp_image_data=item["fp_image_data"].asString();

                    try{
                        pqxx::work txn(c);
                        std::string bioUpd=R"( INSERT INTO billing.dic.users_bio_upd (id_user, date_scan) VALUES ($1, now()) ON CONFLICT (id_user)  DO UPDATE SET date_scan = now() )";
                        string bioInsert=R"( INSERT INTO billing.dic.users_bio (id_user, finger_id, finger_print_id, fp_retcode, fp_score, fp_template, fp_image_width, fp_image_height, fp_image_format, fp_image_data) VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10); )";

                        txn.exec_params(bioUpd, id_user);
                        txn.exec_params(bioInsert,id_user,finger_id,finger_print_id,fp_retcode,fp_score,fp_template,fp_image_width,fp_image_height,fp_image_format,fp_image_data);
                        
                        txn.commit();
                    }
                    catch(const exception& e){
                        Value result;
                        result["status"] = "error";
                        result["message"] = e.what();
                        result["code"] = 500;
                        auto resp = HttpResponse::newHttpJsonResponse(result);
                        resp->setStatusCode(k500InternalServerError);
                        callback(resp);
                        return;
                    }
                }
            }

            if (hasCards){
                for(Value::ArrayIndex i=0; i<cards.size(); ++i){
                    const Value& item = cards[i];
                    int id_user=0;
                    try{
                        string id_user_str = item["id_user"].asString();
                        if(id_user_str.empty()){
                            Value json;
                            json["status"]="error";
                            json["message"]="incorrect user id";
                            json["code"]=400;
                            auto resp=HttpResponse::newHttpJsonResponse(json);
                            resp->setStatusCode(k400BadRequest);
                            callback(resp);
                            return;
                        }
                        id_user = std::stoi(id_user_str);
                    }
                    catch (const exception& e) {
                        Value result;
                        result["status"] = "error";
                        result["message"] = "invalid user id format: " + std::string(e.what());
                        result["code"] = 400;
                        auto resp = HttpResponse::newHttpJsonResponse(result);
                        resp->setStatusCode(k400BadRequest);
                        callback(resp);
                        return;
                    }

                    if(!item.isMember("smartcard_id")){
                        Value result;
                        result["status"] = "error";
                        result["message"] = "smartcard_id is required for each card";
                        result["code"] = 400;
                        auto resp = HttpResponse::newHttpJsonResponse(result);
                        resp->setStatusCode(k400BadRequest);
                        callback(resp);
                        return;
                    }
                    int smartcard_id=item["smartcard_id"].asInt();
                    int smartcard_type=item["smartcard_type"].asInt();
                    string smartcard_header=item["smartcard_header"].asString();
                    int smartcard_data_size=item["smartcard_data_size"].asInt();
                    string smartcard_data_b64=item["smartcard_data"].asString();
                    printf("smartcard_data received in scanToDb, base64 len=%zu\n", smartcard_data_b64.length());

                    vector<unsigned char> rawData=base64_decode(smartcard_data_b64);
                    pqxx::bytes smartcard_data(rawData.size());
                    memcpy(smartcard_data.data(), rawData.data(), rawData.size());

                    try{
                        pqxx::work txn(c);

                        pqxx::result existing=txn.exec_params("SELECT user_card_id FROM billing.dic.users_cards WHERE id_user=$1 AND smartcard_id=$2",id_user, smartcard_id);
                        if(!existing.empty()){txn.exec_params(R"(UPDATE billing.dic.users_cards SET smartcard_type=$3, smartcard_header=$4, smartcard_data_size=$5, smartcard_data=$6, updated_at=now() WHERE id_user=$1 AND smartcard_id=$2)",id_user, smartcard_id, smartcard_type, smartcard_header, smartcard_data_size, smartcard_data);}
                        else{txn.exec_params(R"(INSERT INTO billing.dic.users_cards (id_user, smartcard_id, smartcard_type, smartcard_header, smartcard_data_size, smartcard_data, created_at, updated_at, user_card_count) VALUES ($1, $2, $3, $4, $5, $6, now(), now(), 0))",id_user, smartcard_id, smartcard_type, smartcard_header, smartcard_data_size, smartcard_data);}
                        txn.exec_params(R"(UPDATE billing.dic.users_cards SET user_card_count=(SELECT COUNT(*) FROM billing.dic.users_cards uc WHERE uc.id_user=$1) WHERE id_user=$1)",id_user);
                        txn.exec_params("INSERT INTO billing.dic.users_bio_upd (id_user, date_scan) VALUES ($1, now()) ON CONFLICT (id_user) DO UPDATE SET date_scan = now()",id_user);
                        txn.commit();
                    }
                    catch(const exception& e){
                        Value result;
                        result["status"] = "error";
                        result["message"] = e.what();
                        result["code"] = 500;
                        auto resp = HttpResponse::newHttpJsonResponse(result);
                        resp->setStatusCode(k500InternalServerError);
                        callback(resp);
                        return;
                    }
                }
            }

            Value result;
            result["status"] = "success";
            result["message"] = "scans accepted";
            result["code"] = 200;
            result["userId"] = (*json)["userId"].asInt();
            result["savedScans"] = hasScans ? scans.size() : 0;
            result["savedCards"] = hasCards ? cards.size() : 0;

            auto resp = HttpResponse::newHttpJsonResponse(result);
            resp->setStatusCode(k200OK);
            callback(resp);
        }

        void getAllUsers(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            //if `is_group=true` its id will be converted to cpt in those fields where `is_group` is false
            //first we form groups by `is_group` and then populate them with people by `cpt`
            pqxx::connection c(databaseConnection);
            if(!c.is_open()){
                Value json;
                json["status"]="error";
                json["message"]="database error";
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }
            try{
                pqxx::work txn(c);
                string query = "SELECT id, pid, cid, cpt, is_group, title FROM billing.dic.f_get_users_tree()";
                pqxx::result r = txn.exec(query);
                txn.commit();

                Value resultArray = arrayValue;
                
                for(const auto& row : r){
                    Value item = objectValue;
                    item["id"]=row["id"].as<int>();
                    item["pid"]=row["pid"].as<int>();
                    item["cid"]=row["cid"].as<int>();
                    item["cpt"]=row["cpt"].as<int>();
                    item["is_group"]=row["is_group"].as<bool>();
                    item["title"]=row["title"].as<string>();
                    resultArray.append(item);
                }
                
                Value json;
                json["status"] = "success";
                json["data"] = resultArray;
                json["count"] = static_cast<int>(r.size());
                json["code"] = 200;
                
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k200OK);
                callback(resp);
            }
            catch(const std::exception& e){
                Value json;
                json["status"] = "error";
                json["message"] = e.what();
                json["code"] = 500;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
            }
        }

        void loadFP(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            auto idParam = req->getParameter("id");
            if(idParam.empty()){
                Value json;
                json["error"] = "missing id";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }
            pqxx::connection c(databaseConnection);
            if(!c.is_open()){
                Value json;
                json["status"]="error";
                json["message"]="database error";
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }
            try{
                long userId = stol(idParam);
                (void)userId;
                pqxx::work txn(c);
                string queryFingers = "SELECT DISTINCT finger_id FROM billing.dic.users_bio WHERE id_user ="+to_string(userId);
                pqxx::result fingers = txn.exec(queryFingers);
                Value resultArray=arrayValue;

                for(const auto& fingerRow : fingers){
                    int fingerId=fingerRow["finger_id"].as<int>();
                    string queryFps="SELECT * FROM billing.dic.users_bio WHERE id_user="+to_string(userId)+" AND finger_id="+to_string(fingerId);
                    pqxx::result fps = txn.exec(queryFps);

                    Value fpObject=objectValue;
                    fpObject["id"]=fingerId;
                    fpObject["userId"]=userId;
                    fpObject["accepted"]=false;

                    for(const auto& row : fps){
                        int fingerPrintId=row["finger_print_id"].as<int>();
                        Value fpData=objectValue;
                        fpData["retcode"]=row["fp_retcode"].as<int>();
                        fpData["score"]=row["fp_score"].as<int>();
                        fpData["template"]=row["fp_template"].as<string>();

                        Value image=objectValue;
                        image["width"]=row["fp_image_width"].as<int>();
                        image["height"]=row["fp_image_height"].as<int>();
                        image["format"]=row["fp_image_format"].as<string>();
                        image["data"]=row["fp_image_data"].as<string>();

                        fpData["image"] = image;

                        if(fingerPrintId==1){fpObject["fingerPrint1"]=fpData;}
                        else if(fingerPrintId==2){fpObject["fingerPrint2"]=fpData;}
                    }
                    resultArray.append(fpObject);
                }
                txn.commit();

                Value json;
                json["status"]="success";
                json["data"]=resultArray;
                json["count"]=static_cast<int>(resultArray.size());
                json["code"]=200;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k200OK);
                callback(resp);
            }
            catch(const std::exception& e){
                Value json;
                json["status"] = "error";
                json["message"] = e.what();
                json["code"] = 500;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
            }
        }

        void loadCards(const HttpRequestPtr &req, function<void(const HttpResponsePtr &)> &&callback){
            auto idParam = req->getParameter("id");
            if(idParam.empty()){
                Value json;
                json["error"] = "missing id";
                json["code"] = 400;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k400BadRequest);
                callback(resp);
                return;
            }
            pqxx::connection c(databaseConnection);
            if(!c.is_open()){
                Value json;
                json["status"]="error";
                json["message"]="database error";
                json["code"]=500;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
                return;
            }
            try{
                long userId = stol(idParam);
                pqxx::work txn(c);
                string query = "SELECT user_card_id, id_user, smartcard_id, smartcard_type, smartcard_header, smartcard_data_size, smartcard_data, created_at, updated_at, user_card_count FROM billing.dic.users_cards WHERE id_user="+to_string(userId)+" ORDER BY smartcard_id";
                pqxx::result r = txn.exec(query);
                txn.commit();

                Value resultArray = arrayValue;
                for(const auto& row : r){
                    pqxx::bytes raw=row["smartcard_data"].as<pqxx::bytes>();
                    CStringGuard dataGuard(fingerprintToBase64(reinterpret_cast<const uint8_t*>(raw.data()), static_cast<uint32_t>(raw.size())));

                    Value cardObject = objectValue;
                    cardObject["user_card_id"]=row["user_card_id"].as<int>();
                    cardObject["id_user"]=row["id_user"].as<int>();
                    cardObject["smartcard_id"]=row["smartcard_id"].as<int>();
                    cardObject["smartcard_type"]=row["smartcard_type"].as<int>();
                    cardObject["smartcard_header"]=row["smartcard_header"].as<string>();
                    cardObject["smartcard_data_size"]=row["smartcard_data_size"].as<int>();
                    cardObject["smartcard_data"]=dataGuard?string(dataGuard.get()):"";
                    cardObject["created_at"]=row["created_at"].as<string>();
                    cardObject["updated_at"]=row["updated_at"].as<string>();
                    cardObject["user_card_count"]=row["user_card_count"].as<int>();

                    resultArray.append(cardObject);
                }

                Value json;
                json["status"]="success";
                json["data"]=resultArray;
                json["count"]=static_cast<int>(resultArray.size());
                json["code"]=200;
                auto resp=HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k200OK);
                callback(resp);
            }
            catch(const std::exception& e){
                Value json;
                json["status"] = "error";
                json["message"] = e.what();
                json["code"] = 500;
                auto resp = HttpResponse::newHttpJsonResponse(json);
                resp->setStatusCode(k500InternalServerError);
                callback(resp);
            }
        }
};

Task<> fetchBioStarData(){
    auto loop = app().getLoop();
    while(true){
        {
            SemaphoreTryGuard deviceGuard(deviceUsedSemaphore);
            if(deviceGuard){
                try{
                    uint32_t maxId=0;
                    uint32_t defaultPageSize=1024; //this is about week's worth of logs
                    BS2Event* outEventLogObjs=nullptr;
                    uint32_t numLog=0;

                    std::time_t raw_time = std::time(nullptr);
                    char buffer[80];
                    strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", std::localtime(&raw_time));
                    printf("fetching data! timestamp: %s\n",buffer);

                    pqxx::connection c(databaseConnection);
                    if(!c.is_open()){
                        printf("db connection failed\n");
                    }
                    else{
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

                        {
                            SemaphoreGuard bioGuard(bioStarSemaphore);
                            try{
                                int getLog=BS2_GetLog(context, deviceId, maxId, defaultPageSize, &outEventLogObjs, &numLog);
                                if(getLog==BS_SDK_SUCCESS){
                                    BS2ObjectGuard logGuard;
                                    if(outEventLogObjs!=nullptr){
                                        logGuard.reset(outEventLogObjs);
                                    }

                                    if(numLog>0&&outEventLogObjs!=nullptr){
                                        printf("starting db transaction to insert %u entries\n", numLog);
                                        pqxx::work txn(c);
                                        uint32_t inserted = 0;
                                        for(uint32_t i=0;i<numLog;i++){
                                            BS2Event eventLog=outEventLogObjs[i];
                                            int64_t parsedUserId = 0;
                                            int logDeviceId=deviceId;
                                            string userIdStr(eventLog.userID, strnlen(eventLog.userID, BS2_USER_ID_SIZE));
                                            if (!userIdStr.empty()){try{parsedUserId=stoll(userIdStr);}catch(...){parsedUserId=0;}}
                                            time_t log_raw_time = static_cast<time_t>(eventLog.dateTime);
                                            char log_time_str[80];
                                            strftime(log_time_str, sizeof(log_time_str), "%Y-%m-%d %H:%M:%S", std::localtime(&log_raw_time));

                                            if (parsedUserId < 0 || parsedUserId > std::numeric_limits<int32_t>::max()) {
                                                printf("event id=%d has suspicious user_id=%lld, skipping\n", eventLog.id, (long long)parsedUserId);
                                                continue;
                                            }

                                            uint32_t eventCode=eventLog.code;
                                            if(eventCode == 4102){
                                                eventCode = 4865;
                                                logDeviceId=deviceId/2; //THIS IS ONLY FOR CARD AUTH
                                                printf("event id=%d: replaced code 4102 with 4865\n", eventLog.id);
                                            }
                                            txn.exec_prepared("insert_attendance",logDeviceId,eventLog.id,parsedUserId,log_time_str,eventCode);
                                            inserted++;
                                        }
                                        txn.commit();
                                        printf("inserted and committed %u entries successfully!\n", inserted);
                                    }
                                }
                                else{
                                    printf("fetching error occured!\n");
                                }
                            }
                            catch(...){throw;}
                        }
                    }
                }
                catch(const std::exception& e){
                    printf("[ERROR] ran into an exception!!!\n%s",e.what());
                }
                // deviceGuard releases deviceUsedSemaphore here, at end of scope,
                // no matter which path above was taken.
            }
            else{
                printf("device is being used, skipping\n");
            }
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

        {
            SemaphoreGuard guard(bioStarSemaphore);
            int deviceRebootScheduled=BS2_RebootDevice(context,deviceId);
            if(deviceRebootScheduled==BS_SDK_SUCCESS){printf("device was rebooted successfully!\n");}
            else{printf("there was an issue rebooting the device\n");}
        }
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
                            BS2ObjectGuard deviceListGuard;
                            if(deviceList!=nullptr){deviceListGuard.reset(deviceList);}
                            if(foundDevice==BS_SDK_SUCCESS && numDevice>0){
                                printf("devices found: %u\n",numDevice);
                                for(uint32_t i=0;i<numDevice;i++){printf("device %u: ID=%u\n",i+1,deviceList[i]);}
                                deviceId=deviceList[0];
                                printf("connecting to the device id: %u\n",deviceId);
                                int deviceConnection=BS2_ConnectDevice(context, deviceId);
                                if(deviceConnection==BS_SDK_SUCCESS){
                                    printf("the device was successfully connected!\n");
                                    int infoResult=BS2_GetDeviceInfo(context,deviceId,&deviceInfo);
                                    if(infoResult==BS_SDK_SUCCESS){
                                        printf("device info:\n");
                                        printf("ip: %d\nport:%d\nconnected ip:%d\nmax users:%d\n",deviceInfo.ipv4Address,deviceInfo.port,deviceInfo.connectedIP,deviceInfo.maxNumOfUser);
                                    }
                                }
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
            drogon::app().setDocumentRoot("../public"); 
            drogon::app().setStaticFilesCacheTime(0); 
            drogon::app().registerCustomExtensionMime("webp", "image/webp");
            drogon::app().setFileTypes({"html", "js", "css", "png", "jpg", "jpeg", "webp"});
            drogon::app().addListener("0.0.0.0", serverPort).run();
        }
        else{
            printf("sdk initialization failed: %d\n", result);
        }
    }
    else{printf("out of memory\n");}
    if(context != NULL){BS2_ReleaseContext(context);}
    return 0;
}