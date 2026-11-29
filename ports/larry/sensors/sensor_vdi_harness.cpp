/*
 * sensor-vdi-harness: load the sensor VDI library outside the HDF driver host and use it
 * as the sensor service would.  Test tool; not for the image.
 *
 * usage: sensor-vdi-harness LIBRARY SECONDS [TYPE[:MS]...]
 *   prints the sensor list, switches on the given OpenHarmony sensor types (all listed
 *   ones without arguments; MS is the sampling interval, default 200), prints the first
 *   events of each and how many came.  With HARNESS_WAIT=N it waits N seconds between
 *   Init() and asking for the list.
 */
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

#include "isensor_interface_vdi.h"

using namespace OHOS;
using namespace OHOS::HDI::Sensor::V1_1;

namespace {
std::mutex g_mutex;
std::map<int32_t, int> g_count;
std::map<int32_t, std::string> g_last;
int g_show = 3;

class Callback : public ISensorCallbackVdi {
public:
    int32_t OnDataEventVdi(const HdfSensorEventsVdi &event) override
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        char text[256];
        int n = snprintf(text, sizeof(text), "mode %d, %u bytes:", event.mode, event.dataLen);
        for (size_t i = 0; i + 4 <= event.data.size() && n < 200; i += 4) {
            float v;
            memcpy(&v, event.data.data() + i, 4);
            n += snprintf(text + n, sizeof(text) - n, " %.4f", v);
        }
        g_last[event.sensorId] = text;
        if (++g_count[event.sensorId] <= g_show) {
            printf("  type %3d  t=%" PRId64 " ms  %s\n", event.sensorId, event.timestamp / 1000000, text);
        }
        return 0;
    }
    int32_t OnDataEvent(const OHOS::HDI::Sensor::V3_0::HdfSensorEvents &event) override
    {
        (void)event;
        return 0;
    }
    sptr<IRemoteObject> HandleCallbackDeath() override
    {
        return nullptr;
    }
};
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc < 3) {
        fprintf(stderr, "usage: sensor-vdi-harness LIBRARY SECONDS [TYPE[:MS]...]\n");
        return 2;
    }
    void *lib = dlopen(argv[1], RTLD_NOW);
    if (lib == nullptr) {
        fprintf(stderr, "dlopen %s: %s\n", argv[1], dlerror());
        return 1;
    }
    struct HdfVdiBase **desc = static_cast<struct HdfVdiBase **>(dlsym(lib, "hdfVdiDesc"));
    if (desc == nullptr || *desc == nullptr || (*desc)->CreateVdiInstance(*desc) != 0) {
        fprintf(stderr, "no VDI in %s\n", argv[1]);
        return 1;
    }
    ISensorInterfaceVdi *vdi = reinterpret_cast<WrapperSensorVdi *>(*desc)->sensorModule;
    printf("Init() = %d\n", vdi->Init());
    if (getenv("HARNESS_WAIT") != nullptr) {
        sleep(atoi(getenv("HARNESS_WAIT")));
    }
    std::vector<HdfSensorInformationVdi> info;
    printf("GetAllSensorInfo() = %d, %zu sensors\n", vdi->GetAllSensorInfo(info), info.size());
    std::map<int32_t, std::string> names;
    for (const auto &s : info) {
        printf("  type %3d  %-40s range %.4g, resolution %.4g, %.2f mA, interval %" PRId64 "..%" PRId64 " ms\n",
            s.sensorId, s.sensorName.c_str(), s.maxRange, s.accuracy, s.power, s.minDelay / 1000000,
            s.maxDelay / 1000000);
        names[s.sensorId] = s.sensorName;
    }
    sptr<ISensorCallbackVdi> callback = new Callback();
    printf("Register() = %d\n", vdi->Register(0, callback));

    std::vector<std::pair<int32_t, int64_t>> use;
    for (int i = 3; i < argc; i++) {
        const char *colon = strchr(argv[i], ':');
        use.push_back({atoi(argv[i]), colon != nullptr ? atoll(colon + 1) : 200});
    }
    if (use.empty()) {
        for (const auto &s : info) {
            use.push_back({s.sensorId, 200});
        }
    }
    for (const auto &u : use) {
        int32_t a = vdi->SetBatch(u.first, u.second * 1000000, 0);
        int32_t b = vdi->Enable(u.first);
        if (a != 0 || b != 0) {
            printf("type %d: SetBatch() = %d, Enable() = %d\n", u.first, a, b);
        }
    }
    int seconds = atoi(argv[2]);
    sleep(seconds);
    for (const auto &u : use) {
        vdi->Disable(u.first);
    }
    usleep(300 * 1000);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_show = 0;
        printf("in %d s:\n", seconds);
        for (const auto &u : use) {
            printf("  type %3d  %-40s %5d events; last: %s\n", u.first, names[u.first].c_str(), g_count[u.first],
                g_last[u.first].c_str());
        }
    }
    int before = 0, after = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (const auto &c : g_count) {
            before += c.second;
        }
    }
    sleep(2);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (const auto &c : g_count) {
            after += c.second;
        }
    }
    printf("events in the 2 s after Disable(): %d\n", after - before);
    printf("Unregister() = %d\n", vdi->Unregister(0, callback));
    (*desc)->DestoryVdiInstance(*desc);
    return 0;
}
