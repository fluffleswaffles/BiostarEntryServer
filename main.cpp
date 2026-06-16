#include <BS_API.h>
#include <BS_Errno.h>
#include <stdio.h>

using namespace std;

int main(int argc, char* argv[]){
    printf("starting bioentry control center\n");
    void* context = NULL;
    context = BS2_AllocateContext();
    printf("context: %p\n", context);
    if(context != NULL){
        printf("context allocated\n");
        int result = BS2_Initialize(context);
        if(result == BS_SDK_SUCCESS){
            printf("sdk initialized with result: %d\n", result);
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