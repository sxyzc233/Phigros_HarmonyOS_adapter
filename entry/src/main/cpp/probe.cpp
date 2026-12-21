#include "player_platform.h"
/*
 * Translation probe: load the ORIGINAL Android Unity player on HarmonyOS and report exactly how
 * far it gets.
 *
 * Nothing here is game code. It answers one question with device evidence instead of guesswork:
 * with the three shims installed, does the Android libunity.so map, resolve and enter its own
 * initialisation on HarmonyOS?
 *
 * Reports go to hilog under the TransProbe tag and are also returned to ArkTS as a string.
 */
#include <dlfcn.h>
#include <string>
#include <cstdio>
#include <cstring>
#include "tap_sdk_bridge.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <hilog/log.h>
#include <napi/native_api.h>

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0000
#define LOG_TAG "TransProbe"

#define LOGI(fmt, ...) OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG, fmt, ##__VA_ARGS__)

#include "diagnostic_log.h"

// Process lifetime, like the HiLog callback. Never persist login, URL, save or SDK payloads.
static DiagnosticLog &diagnostics() {
    static auto *log = new DiagnosticLog;
    return *log;
}
extern "C" void ReaTraceLine(const char *line) { diagnostics().record(line); }
static void captureDiagnostic(LogType, LogLevel, unsigned, const char *tag, const char *msg) {
    if (!tag || !msg || std::strlen(msg) > 1024) return;
    if (std::strcmp(tag, "TransJni") && std::strcmp(tag, "TransProbe") &&
        std::strcmp(tag, "TransInput") && std::strcmp(tag, "TransAudio")) return;
    for (const char *prefix : {"JNI_TRACE ", "RENDER_ENTER ", "RENDER_RETURN ", "FRAME_",
                               "FMOD_", "AUDIO_CONFIG_",
                               "KEYBOARD_", "TOUCH_", "INJECT_STALL ", "INTERCEPT_", "CHORD_"}) {
        if (!std::strncmp(msg, prefix, std::strlen(prefix))) {
            diagnostics().record(msg);
            return;
        }
    }
}
static napi_value DiagnosticCommand(napi_env env, napi_callback_info info) {
    size_t count = 1, len = 0;
    napi_value arg, result;
    napi_get_cb_info(env, info, &count, &arg, nullptr, nullptr);
    char value[512] = {};
    bool ok = false;
    if (count && napi_get_value_string_utf8(env, arg, value, sizeof(value), &len) == napi_ok && len < 511) {
        std::string op(value, len);
        if (op.find("/data/storage/el2/") == 0 && op.find("..") == std::string::npos &&
            op.size() >= 6 && op.substr(op.size()-6) == "/files") {
            if (diagnostics().start(op + "/phigros-")) {
                OH_LOG_SetCallback(captureDiagnostic);
                std::thread([] {
                    for (;;) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(200));
                        diagnostics().command("flush");
                    }
                }).detach();
                ok = true;
            }
        } else ok = diagnostics().command(op);
    }
    napi_get_boolean(env, ok, &result);
    return result;
}


namespace {

std::string g_report;

void Append(const char *fmt, ...)
{
    char buffer[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    g_report += buffer;
    g_report += "\n";
    LOGI("%{public}s", buffer);
}

/* Load one library and report the loader's own error text when it fails. */
void *Load(const char *name, int flags, const char *why)
{
    dlerror();
    void *handle = dlopen(name, flags);
    if (!handle) {
        const char *error = dlerror();
        Append("LOAD_FAIL %s (%s): %s", name, why, error ? error : "(no dlerror text)");
        return nullptr;
    }
    Append("LOAD_OK   %s (%s) handle=%p", name, why, handle);
    return handle;
}

void ReportSymbol(void *handle, const char *library, const char *symbol)
{
    if (!handle) return;
    dlerror();
    void *address = dlsym(handle, symbol);
    const char *error = dlerror();
    if (address) {
        Append("  SYM %s :: %s = %p", library, symbol, address);
    } else {
        Append("  SYM_MISSING %s :: %s (%s)", library, symbol, error ? error : "?");
    }
}

std::string RunProbe()
{
    g_report.clear();
    Append("=== translation probe start ===");

    /* The Android libraries reference each other, so everything is RTLD_GLOBAL. */
    const int flags = RTLD_NOW | RTLD_GLOBAL;

    /* libil2cpp first: it has no dependency on the engine and proves the shim layer works. */
    void *il2cpp = Load("libil2cpp.so", flags, "il2cpp payload");

    void *main = Load("libmain.so", flags, "unity java bridge");
    void *unity = Load("libunity.so", flags, "unity engine");

    ReportSymbol(main, "libmain.so", "JNI_OnLoad");
    ReportSymbol(unity, "libunity.so", "JNI_OnLoad");

    if (unity) {
        /* A few entry points that only exist once the engine is really there. */
        ReportSymbol(unity, "libunity.so", "unity_init");
        ReportSymbol(unity, "libunity.so", "UnitySendMessage");
        ReportSymbol(unity, "libunity.so", "eglGetProcAddress");
    }
    if (il2cpp) {
        ReportSymbol(il2cpp, "libil2cpp.so", "il2cpp_init");
        ReportSymbol(il2cpp, "libil2cpp.so", "il2cpp_domain_get");
        ReportSymbol(il2cpp, "libil2cpp.so", "il2cpp_set_data_dir");
    }

    Append("RESULT summary il2cpp=%s main=%s unity=%s",
           il2cpp ? "ok" : "fail", main ? "ok" : "fail", unity ? "ok" : "fail");
    Append("=== translation probe end ===");
    return g_report;
}

napi_value Run(napi_env env, napi_callback_info info)
{
    std::string report = RunProbe();
    napi_value out = nullptr;
    napi_create_string_utf8(env, report.c_str(), report.size(), &out);
    return out;
}

/* Implemented in jni_emu.cpp: builds the fake JVM and calls libmain's JNI_OnLoad. */
extern "C" const char *ReaJniProbe();
/* Implemented in jni_emu.cpp: also drives NativeLoader.load so libunity registers its natives. */
extern "C" const char *ReaUnityProbe();
/* Implemented in jni_emu.cpp: finds the installed HAP's rawfile root. */
extern "C" const char *ReaPathProbe();
/* Implemented in jni_emu.cpp: reads the engine's own tombstone from the previous run. */
extern "C" const char *ReaDumpTombstone();
extern "C" const char *ReaIl2CppProbe();
extern "C" const char *ReaRunTracedGfx();
extern "C" const char *ReaBreakpointTrace();
extern "C" const char *ReaAbiSelfTest();
extern "C" void ReaQueueTouch(int,int,double,double,double);
extern "C" void ReaQueueTouchSnapshot(int,int,double,double,const int*,const double*,const double*,int,double);
extern "C" bool ReaNativeTouchAvailable();
extern "C" void ReaBindNativeTouch(napi_env,napi_value);
/* Touch options owned by jni_emu.cpp; the options sheet flips them live. */
extern "C" void ReaSetTouchOption(const char *,bool);
extern "C" bool ReaTouchOption(const char *);
extern "C" void ReaSetSystemLocale(const char *);
extern "C" void ReaSetNetworkType(int);
extern "C" void ReaSetSystemProxy(const char *);
extern "C" void ReaAddSystemTrustRoot(const unsigned char *,size_t);
extern "C" void ReaSetSdkAuthState(int,int,const char *,bool);
napi_value SetSdkAuthState(napi_env env,napi_callback_info info){
    size_t count=4;napi_value args[4];napi_get_cb_info(env,info,&count,args,nullptr,nullptr);
    int age=-1,remaining=0;bool allowed=false;size_t size=0;
    if(count==4&&napi_get_value_int32(env,args[0],&age)==napi_ok&&napi_get_value_int32(env,args[1],&remaining)==napi_ok&&
       napi_get_value_bool(env,args[3],&allowed)==napi_ok&&napi_get_value_string_utf8(env,args[2],nullptr,0,&size)==napi_ok&&size<=32768){
        std::vector<char> token(size+1);napi_get_value_string_utf8(env,args[2],token.data(),token.size(),&size);
        ReaSetSdkAuthState(age,remaining,token.data(),allowed);
    }
    napi_value out;napi_get_undefined(env,&out);return out;
}
napi_value BridgeRequests(napi_env env,napi_callback_info){
    auto batch=ReaSdkTakeRequests();napi_value array;napi_create_array_with_length(env,batch.size(),&array);
    for(size_t i=0;i<batch.size();++i){napi_value object,id,command;napi_create_object(env,&object);
        napi_create_uint32(env,batch[i].id,&id);napi_create_string_utf8(env,batch[i].command.c_str(),batch[i].command.size(),&command);
        napi_set_named_property(env,object,"id",id);napi_set_named_property(env,object,"command",command);napi_set_element(env,array,i,object);
    }return array;
}
napi_value ReleaseBridge(napi_env env,napi_callback_info info){
    size_t count=1;napi_value arg;napi_get_cb_info(env,info,&count,&arg,nullptr,nullptr);uint32_t id=0;
    if(count==1&&napi_get_value_uint32(env,arg,&id)==napi_ok)ReaSdkRelease(id);
    napi_value out;napi_get_undefined(env,&out);return out;
}
napi_value PublishCrashReport(napi_env env,napi_callback_info info){
    size_t count=1;napi_value argument;napi_get_cb_info(env,info,&count,&argument,nullptr,nullptr);
    char buffer[512]{};size_t length=0;bool okay=false;
    if(count==1&&napi_get_value_string_utf8(env,argument,buffer,sizeof(buffer),&length)==napi_ok&&length<sizeof(buffer)){
        std::string path(buffer,length);
        const std::string prefix="/data/storage/el2/base/haps/entry/files/rea-crash-diagnostics/report-";
        bool valid=path.rfind(prefix,0)==0&&path.size()>prefix.size()+4&&path.substr(path.size()-4)==".txt";
        for(size_t i=prefix.size();valid&&i<path.size()-4;++i)if(path[i]<'0'||path[i]>'9')valid=false;
        if(valid){int fd=open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);if(fd>=0){struct stat status{};
            okay=fstat(fd,&status)==0&&S_ISREG(status.st_mode)&&status.st_size<=4*1024*1024&&fchmod(fd,0644)==0;close(fd);}}
    }
    napi_value out;napi_get_boolean(env,okay,&out);return out;
}
napi_value ReplyBridge(napi_env env,napi_callback_info info){
    size_t count=3;napi_value args[3];napi_get_cb_info(env,info,&count,args,nullptr,nullptr);
    uint32_t id=0;bool finished=false,accepted=false;size_t size=0;
    if(count==3&&napi_get_value_uint32(env,args[0],&id)==napi_ok&&napi_get_value_bool(env,args[2],&finished)==napi_ok&&
       napi_get_value_string_utf8(env,args[1],nullptr,0,&size)==napi_ok&&size>0&&size<=262144){
        std::vector<char> buffer(size+1);napi_get_value_string_utf8(env,args[1],buffer.data(),buffer.size(),&size);
        accepted=ReaSdkReply(id,std::string(buffer.data(),size),finished);
    }
    napi_value out;napi_get_boolean(env,accepted,&out);return out;
}
napi_value SetSystemProxy(napi_env env,napi_callback_info info){
    size_t count=1;napi_value argument;napi_get_cb_info(env,info,&count,&argument,nullptr,nullptr);
    char text[4096]{};size_t length=0;
    if(count==1&&napi_get_value_string_utf8(env,argument,text,sizeof(text),&length)==napi_ok)ReaSetSystemProxy(text);
    napi_value out;napi_get_undefined(env,&out);return out;
}
napi_value AddSystemTrustRoot(napi_env env,napi_callback_info info){
    size_t count=1;napi_value argument;napi_get_cb_info(env,info,&count,&argument,nullptr,nullptr);
    napi_typedarray_type type;size_t length=0,offset=0;void *data=nullptr;napi_value arraybuffer;
    if(count==1&&napi_get_typedarray_info(env,argument,&type,&length,&data,&arraybuffer,&offset)==napi_ok&&type==napi_uint8_array)
        ReaAddSystemTrustRoot(static_cast<unsigned char *>(data),length);
    napi_value out;napi_get_undefined(env,&out);return out;
}
napi_value SetNetworkType(napi_env env,napi_callback_info info){
    size_t count=1;napi_value argument;napi_get_cb_info(env,info,&count,&argument,nullptr,nullptr);int type=0;
    if(count==1&&napi_get_value_int32(env,argument,&type)==napi_ok)ReaSetNetworkType(type);
    napi_value out;napi_get_undefined(env,&out);return out;
}
napi_value SetSystemLocale(napi_env env,napi_callback_info info){
    size_t count=1;napi_value argument;napi_get_cb_info(env,info,&count,&argument,nullptr,nullptr);
    char text[96]{};size_t length=0;
    if(count==1&&napi_get_value_string_utf8(env,argument,text,sizeof(text),&length)==napi_ok)ReaSetSystemLocale(text);
    napi_value out;napi_get_undefined(env,&out);return out;
}
napi_value NativeTouchAvailable(napi_env env,napi_callback_info)
{
    napi_value out;napi_get_boolean(env,ReaNativeTouchAvailable(),&out);return out;
}

napi_value Touch(napi_env env,napi_callback_info info)
{
    size_t count=5;napi_value args[5];
    napi_get_cb_info(env,info,&count,args,nullptr,nullptr);
    int action=0,id=0;double x=0,y=0,timestamp=0;
    if(count==5 && napi_get_value_int32(env,args[0],&action)==napi_ok &&
        napi_get_value_int32(env,args[1],&id)==napi_ok && napi_get_value_double(env,args[2],&x)==napi_ok &&
        napi_get_value_double(env,args[3],&y)==napi_ok && napi_get_value_double(env,args[4],&timestamp)==napi_ok)ReaQueueTouch(action,id,x,y,timestamp);
    napi_value result;napi_get_undefined(env,&result);return result;
}

napi_value TouchSnapshot(napi_env env,napi_callback_info info)
{
    /*
     * touchSnapshot(type, changedId, changedX, changedY, ids[], xs[], ys[], timestamp)
     *
     * The ArkTS fallback path has the same problem as the native callback: one onTouch per frame means
     * only the frame's last touch event arrives, so changedTouches cannot describe a frame in which
     * two fingers changed. event.touches carries the whole pressed set, and the native side reconciles
     * it against what the engine holds.
     */
    size_t count=8;napi_value args[8]{};
    napi_get_cb_info(env,info,&count,args,nullptr,nullptr);
    if(count<8){napi_value out;napi_get_undefined(env,&out);return out;}
    int32_t action=2,changedId=-1;double changedX=0,changedY=0,timestamp=0;
    napi_get_value_int32(env,args[0],&action);
    napi_get_value_int32(env,args[1],&changedId);
    napi_get_value_double(env,args[2],&changedX);
    napi_get_value_double(env,args[3],&changedY);
    napi_get_value_double(env,args[7],&timestamp);
    const size_t kMax=10;
    uint32_t length=0;
    if(napi_get_array_length(env,args[4],&length)!=napi_ok)length=0;
    if(length>kMax)length=(uint32_t)kMax;
    int ids[kMax]{};
    double xs[kMax]{},ys[kMax]{};
    int n=0;
    for(uint32_t i=0;i<length;++i){
        napi_value value;int32_t id=0;double x=0,y=0;
        if(napi_get_element(env,args[4],i,&value)!=napi_ok || napi_get_value_int32(env,value,&id)!=napi_ok)continue;
        if(napi_get_element(env,args[5],i,&value)!=napi_ok || napi_get_value_double(env,value,&x)!=napi_ok)continue;
        if(napi_get_element(env,args[6],i,&value)!=napi_ok || napi_get_value_double(env,value,&y)!=napi_ok)continue;
        if(id<0)continue;
        ids[n]=id;xs[n]=x;ys[n]=y;++n;
    }
    ReaQueueTouchSnapshot(action,changedId,changedX,changedY,ids,xs,ys,n,timestamp);
    napi_value result;napi_get_undefined(env,&result);return result;
}

napi_value RunTombstone(napi_env env, napi_callback_info info)
{
    const char *report = ReaDumpTombstone();
    napi_value out = nullptr;
    napi_create_string_utf8(env, report, NAPI_AUTO_LENGTH, &out);
    return out;
}

napi_value RunPaths(napi_env env, napi_callback_info info)
{
    const char *report = ReaPathProbe();
    napi_value out = nullptr;
    napi_create_string_utf8(env, report, NAPI_AUTO_LENGTH, &out);
    return out;
}

napi_value RunJni(napi_env env, napi_callback_info info)
{
    const char *report = ReaJniProbe();
    napi_value out = nullptr;
    napi_create_string_utf8(env, report, NAPI_AUTO_LENGTH, &out);
    return out;
}

napi_value RunUnity(napi_env env, napi_callback_info info)
{
    const char *report = ReaUnityProbe();
    napi_value out = nullptr;
    napi_create_string_utf8(env, report, NAPI_AUTO_LENGTH, &out);
    return out;
}

/* Implemented in surface.cpp: turns an ArkUI surface id into an OHNativeWindow for EGL. */
extern "C" int32_t ReaSetSurfaceId(const char *surfaceIdText);

napi_value SetSurface(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    char text[64] = {0};
    size_t length = 0;
    if (argc > 0 && napi_get_value_string_utf8(env, argv[0], text, sizeof(text), &length) == napi_ok) {
        ReaSetSurfaceId(text);
    }
    napi_value out = nullptr;
    napi_get_boolean(env, true, &out);
    return out;
}

napi_value RunIl2Cpp(napi_env env, napi_callback_info info)
{
    const char *report = ReaIl2CppProbe();
    napi_value out = nullptr;
    napi_create_string_utf8(env, report, NAPI_AUTO_LENGTH, &out);
    return out;
}

/* Implemented in jni_emu.cpp: deliberate, instrumented crash for layout calibration. */
extern "C" void ReaCalibrateCrash(void);

napi_value RunCalibrate(napi_env env, napi_callback_info info)
{
    ReaCalibrateCrash();
    napi_value out = nullptr;
    napi_get_boolean(env, false, &out);
    return out;
}

napi_value RunTraced(napi_env env, napi_callback_info info)
{
    const char *report = ReaRunTracedGfx();
    napi_value out = nullptr;
    napi_create_string_utf8(env, report, NAPI_AUTO_LENGTH, &out);
    return out;
}

napi_value RunBreakpoint(napi_env env, napi_callback_info info)
{
    const char *report = ReaBreakpointTrace();
    napi_value out = nullptr;
    napi_create_string_utf8(env, report, NAPI_AUTO_LENGTH, &out);
    return out;
}

napi_value RunAbiTest(napi_env env, napi_callback_info info)
{
    const char *report = ReaAbiSelfTest();
    napi_value out = nullptr;
    napi_create_string_utf8(env, report, NAPI_AUTO_LENGTH, &out);
    return out;
}

/*
 * Implemented in asset_zip.cpp: the imported Android APK is the asset source now, so ArkTS must say
 * where the cache lives and confirm the archive is readable before the engine is handed a surface.
 */
extern "C" bool ReaConfigureAssetCache(const char *directory);
extern "C" bool ReaPrepareImportedAssets();
/* Implemented in asset_zip.cpp: extraction progress, lock free so polling never blocks it. */
extern "C" void ReaAssetPreparationStatus(uint64_t *done, uint64_t *total, uint64_t *bytes,
                                          uint64_t *bytesTotal, int *active);

struct AssetPreparation {
    napi_deferred deferred = nullptr;
    napi_async_work work = nullptr;
    bool okay = false;
};

/* Runs off the JS thread: the first pass reads the APK's central directory. */
void PrepareAssets(napi_env env, void *data)
{
    AssetPreparation *preparation = static_cast<AssetPreparation *>(data);
    preparation->okay = ReaPrepareImportedAssets();
}

void AssetsPrepared(napi_env env, napi_status status, void *data)
{
    AssetPreparation *preparation = static_cast<AssetPreparation *>(data);
    napi_value result = nullptr;
    napi_get_boolean(env, status == napi_ok && preparation->okay, &result);
    napi_resolve_deferred(env, preparation->deferred, result);
    napi_delete_async_work(env, preparation->work);
    delete preparation;
}

napi_value ConfigureAssetCache(napi_env env, napi_callback_info info)
{
    size_t count = 1;
    napi_value argument = nullptr;
    napi_get_cb_info(env, info, &count, &argument, nullptr, nullptr);
    char text[512] = {0};
    size_t length = 0;
    bool okay = false;
    if (count == 1 && napi_get_value_string_utf8(env, argument, text, sizeof(text), &length) == napi_ok) {
        okay = ReaConfigureAssetCache(text);
    }
    napi_value out = nullptr;
    napi_get_boolean(env, okay, &out);
    return out;
}

napi_value PrepareImportedAssets(napi_env env, napi_callback_info info)
{
    napi_deferred deferred = nullptr;
    napi_value promise = nullptr;
    AssetPreparation *preparation = nullptr;
    napi_value name = nullptr;

    if (napi_create_promise(env, &deferred, &promise) == napi_ok) {
        preparation = new AssetPreparation();
        preparation->deferred = deferred;
        napi_create_string_utf8(env, "prepareImportedAssets", NAPI_AUTO_LENGTH, &name);
        if (napi_create_async_work(env, nullptr, name, PrepareAssets, AssetsPrepared, preparation,
                                   &preparation->work) == napi_ok) {
            if (napi_queue_async_work(env, preparation->work) == napi_ok) return promise;
            napi_delete_async_work(env, preparation->work);
        }
        delete preparation;
    }

    napi_value out = nullptr;
    napi_get_boolean(env, false, &out);
    return out;
}

/*
 * Progress of the up-front extraction, for the import screen. Polled from ArkTS while the worker
 * runs, so it only reads the counters and never touches the asset locks.
 */
napi_value AssetPreparationStatus(napi_env env, napi_callback_info info)
{
    uint64_t done = 0, total = 0, bytes = 0, bytesTotal = 0;
    int active = 0;
    ReaAssetPreparationStatus(&done, &total, &bytes, &bytesTotal, &active);

    napi_value out = nullptr;
    napi_value value = nullptr;
    napi_create_object(env, &out);
    napi_get_boolean(env, active != 0, &value);
    napi_set_named_property(env, out, "active", value);
    napi_create_int64(env, (int64_t)done, &value);
    napi_set_named_property(env, out, "done", value);
    napi_create_int64(env, (int64_t)total, &value);
    napi_set_named_property(env, out, "total", value);
    napi_create_int64(env, (int64_t)bytes, &value);
    napi_set_named_property(env, out, "bytes", value);
    napi_create_int64(env, (int64_t)bytesTotal, &value);
    napi_set_named_property(env, out, "bytesTotal", value);
    return out;
}

/*
 * Implemented in input_intercept.cpp: exclusive touch through INTERCEPT_INPUT_EVENT. While it is
 * installed the window stops receiving input, so the interceptor is what feeds the engine.
 */
extern "C" bool ReaInputInterceptStart(int *outResult);
extern "C" bool ReaInputInterceptStop();
extern "C" void ReaInputInterceptState(int *active, int *lastResult, unsigned long long *events);

napi_value StartInputIntercept(napi_env env, napi_callback_info info)
{
    int result = -1;
    const bool okay = ReaInputInterceptStart(&result);
    napi_value out = nullptr;
    napi_value value = nullptr;
    napi_create_object(env, &out);
    napi_get_boolean(env, okay, &value);
    napi_set_named_property(env, out, "ok", value);
    napi_create_int32(env, result, &value);
    napi_set_named_property(env, out, "result", value);
    return out;
}

napi_value StopInputIntercept(napi_env env, napi_callback_info info)
{
    napi_value out = nullptr;
    napi_get_boolean(env, ReaInputInterceptStop(), &out);
    return out;
}

napi_value InputInterceptState(napi_env env, napi_callback_info info)
{
    int active = 0, lastResult = -1;
    unsigned long long events = 0;
    ReaInputInterceptState(&active, &lastResult, &events);

    napi_value out = nullptr;
    napi_value value = nullptr;
    napi_create_object(env, &out);
    napi_get_boolean(env, active != 0, &value);
    napi_set_named_property(env, out, "active", value);
    napi_create_int32(env, lastResult, &value);
    napi_set_named_property(env, out, "result", value);
    napi_create_int64(env, (int64_t)events, &value);
    napi_set_named_property(env, out, "events", value);
    return out;
}

/*
 * Implemented in jni_emu.cpp: the engine render loop reports its own frame rate. This is the rate at
 * which nativeRender actually returns, not the display's refresh capability.
 */
extern "C" void ReaFrameStats(uint32_t *fps, unsigned long long *frames);

napi_value FrameStats(napi_env env, napi_callback_info info)
{
    uint32_t fps = 0;
    unsigned long long frames = 0;
    ReaFrameStats(&fps, &frames);

    napi_value out = nullptr;
    napi_value value = nullptr;
    napi_create_object(env, &out);
    napi_create_uint32(env, fps, &value);
    napi_set_named_property(env, out, "fps", value);
    napi_create_int64(env, (int64_t)frames, &value);
    napi_set_named_property(env, out, "frames", value);
    return out;
}

/*
 * Runtime frame-rate request from the options sheet. 0 means the compositor accepted the range;
 * a negative value means the request was refused or deferred (no surface yet).
 */
extern "C" int ReaRequestFrameRate(int hz);

napi_value RequestFrameRate(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    int32_t hz = 0;
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1 || napi_get_value_int32(env, argv[0], &hz) != napi_ok) {
        napi_value failed = nullptr;
        napi_create_int32(env, -1, &failed);
        return failed;
    }
    napi_value out = nullptr;
    napi_create_int32(env, ReaRequestFrameRate(hz), &out);
    return out;
}

/*
 * Implemented in jni_emu.cpp. Detailed tracing is what pins down a hang, and it is heavy: every
 * framework call plus both edges of nativeRender lands in hilog. Off unless the debug switch is on.
 */
extern "C" void ReaSetJniTrace(bool on);
extern "C" bool ReaJniTraceState();

napi_value SetJniTrace(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value args[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    bool on = false;
    if (argc >= 1) napi_get_value_bool(env, args[0], &on);
    ReaSetJniTrace(on);
    napi_value out = nullptr;
    napi_get_boolean(env, ReaJniTraceState(), &out);
    return out;
}

/*
 * Frame health. stuckMs is 0 whenever no frame is in flight, so a pause, a lost surface or a
 * not-yet-started engine can never look like a hang.
 */
extern "C" void ReaFrameHealth(unsigned long long *serial, unsigned int *stuckMs, unsigned long long *frames);
extern "C" bool ReaExplicitRestartStuck(unsigned long long);

napi_value FrameHealth(napi_env env, napi_callback_info info)
{
    unsigned long long serial = 0;
    unsigned int stuckMs = 0;
    unsigned long long frames = 0;
    ReaFrameHealth(&serial, &stuckMs, &frames);

    napi_value out = nullptr;
    napi_value value = nullptr;
    napi_create_object(env, &out);
    napi_create_int64(env, (int64_t)serial, &value);
    napi_set_named_property(env, out, "serial", value);
    napi_create_uint32(env, stuckMs, &value);
    napi_set_named_property(env, out, "stuckMs", value);
    napi_create_int64(env, (int64_t)frames, &value);
    napi_set_named_property(env, out, "frames", value);
    napi_get_boolean(env, ReaExplicitRestartStuck(serial), &value);
    napi_set_named_property(env, out, "explicitRestartStuck", value);
    return out;
}

/*
 * Links the engine asked the platform to open (Application.OpenURL). Empty string means nothing is
 * pending; the page drains this on its tick and hands the URL to the system handler.
 */
extern "C" int ReaTakeExternalOpen(char *out, int capacity);

napi_value TakeExternalOpen(napi_env env, napi_callback_info info)
{
    char buffer[2048];
    const int length = ReaTakeExternalOpen(buffer, (int)sizeof(buffer));
    napi_value out = nullptr;
    napi_create_string_utf8(env, length > 0 ? buffer : "", (size_t)(length > 0 ? length : 0), &out);
    return out;
}

napi_value SetTouchOption(napi_env env,napi_callback_info info)
{
    size_t count=2;napi_value args[2];napi_get_cb_info(env,info,&count,args,nullptr,nullptr);
    char name[64]={0};size_t length=0;bool on=false;
    if(count==2 && napi_get_value_string_utf8(env,args[0],name,sizeof(name),&length)==napi_ok &&
       napi_get_value_bool(env,args[1],&on)==napi_ok){
        ReaSetTouchOption(name,on);
    }
    return nullptr;
}

napi_value Init(napi_env env, napi_value exports){
    napi_property_descriptor descriptors[] = {
        {"run", nullptr, Run, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"jni", nullptr, RunJni, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"unity", nullptr, RunUnity, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"paths", nullptr, RunPaths, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSurface", nullptr, SetSurface, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"tombstone", nullptr, RunTombstone, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"il2cpp", nullptr, RunIl2Cpp, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"calibrate", nullptr, RunCalibrate, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"traced", nullptr, RunTraced, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"breakpoint", nullptr, RunBreakpoint, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"abitest", nullptr, RunAbiTest, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"touch", nullptr, Touch, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"touchSnapshot", nullptr, TouchSnapshot, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"nativeTouchAvailable", nullptr, NativeTouchAvailable, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSystemLocale", nullptr, SetSystemLocale, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setNetworkType", nullptr, SetNetworkType, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSystemProxy", nullptr, SetSystemProxy, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"addSystemTrustRoot", nullptr, AddSystemTrustRoot, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"bridgeRequests", nullptr, BridgeRequests, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"replyBridge", nullptr, ReplyBridge, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSdkAuthState", nullptr, SetSdkAuthState, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"releaseBridge", nullptr, ReleaseBridge, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"publishCrashReport", nullptr, PublishCrashReport, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"configureAssetCache", nullptr, ConfigureAssetCache, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"prepareImportedAssets", nullptr, PrepareImportedAssets, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"assetPreparationStatus", nullptr, AssetPreparationStatus, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"startInputIntercept", nullptr, StartInputIntercept, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stopInputIntercept", nullptr, StopInputIntercept, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"inputInterceptState", nullptr, InputInterceptState, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"frameStats", nullptr, FrameStats, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"requestFrameRate", nullptr, RequestFrameRate, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"diagnosticCommand", nullptr, DiagnosticCommand, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setJniTrace", nullptr, SetJniTrace, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"frameHealth", nullptr, FrameHealth, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"takeExternalOpen", nullptr, TakeExternalOpen, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setTouchOption", nullptr, SetTouchOption, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    /*
     * Build identity. Which file the loader actually mapped - and how many bytes it has - is the only
     * way to prove from a log that a freshly installed package is really the one running; a stale
     * process or a stale package both look identical to "the new trace is silent".
     */
    {
        Dl_info info{};
        const char *path = (dladdr((void *)&Init, &info) && info.dli_fname) ? info.dli_fname : "(unnamed)";
        struct stat st{};
        const long size = stat(path, &st) == 0 ? (long)st.st_size : -1;
        LOGI("TOUCH_BUILD v13 so=%{public}s size=%{public}ld", path, size);
        LOGI("SYNC_DEADLOCK_FIX on=1 table_reentrant=1 wait_unmasked=1 reclaim_ms=250");
    }
    /*
     * Which shaping switches are live. The defaults changed in v11, and "the new package is still
     * stuttering" is impossible to judge without knowing whether the old switches are still on.
     */
    LOGI("TOUCH_OPTIONS predict=%{public}d jitter=%{public}d coalesce=%{public}d dupe=%{public}d tool=%{public}d",
         (int)ReaTouchOption("predict"), (int)ReaTouchOption("jitter"), (int)ReaTouchOption("coalesce"),
         (int)ReaTouchOption("dupeRecover"), (int)ReaTouchOption("toolFilter"));
    napi_define_properties(env, exports, sizeof(descriptors)/sizeof(descriptors[0]), descriptors);
    ReaExportPlatform(env,exports);
    ReaBindNativeTouch(env,exports);
    return exports;
}

} // namespace

static napi_module g_module = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = nullptr,
    .nm_register_func = Init,
    .nm_modname = "transprobe",
    .nm_priv = nullptr,
    .reserved = {0},
};

extern "C" __attribute__((constructor)) void RegisterTransProbe(void)
{
    napi_module_register(&g_module);
}
