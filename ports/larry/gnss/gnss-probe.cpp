// gnss-probe: load OpenHarmony's GNSS vendor library the way the location HDI host does
// (dlopen, symbol "GnssVendorInterface"), run the receiver for a while and say what it
// reports: working status, satellites seen, NMEA sentence types, and whether a position
// arrived.  Positions themselves are never printed.
//
// usage: gnss-probe [SECONDS] [LIBRARY]      (default 60 s, /vendor/lib64/vendorGnssAdapter.so)
#include "location_vendor_lib.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <unistd.h>

using namespace OHOS::HDI::Location;

static time_t g_start;
static int g_fixes, g_nmea, g_svReports, g_maxSeen, g_maxSignal;
static char g_types[64][8];
static int g_typeCount[64], g_typeNum;

static long Elapsed() { return static_cast<long>(time(nullptr) - g_start); }

static void OnLocation(GnssLocation *loc)
{
    g_fixes++;
    if (g_fixes <= 3 || g_fixes % 10 == 0) {
        printf("[%3ld s] position #%d: validity 0x%x, horizontal accuracy %.0f m\n", Elapsed(), g_fixes,
            loc->fieldValidity, loc->horizontalAccuracy);
    }
}

static void OnStatus(uint16_t *status)
{
    static const char *names[] = { "null", "navigating begin", "navigating end", "power on", "power off" };
    printf("[%3ld s] working status: %s\n", Elapsed(), *status < 5 ? names[*status] : "?");
}

static void OnSatellites(GnssSatelliteStatus *st)
{
    int signal = 0;
    float best = 0;
    for (uint32_t i = 0; i < st->satellitesNum && i < SATELLITE_NUM_MAXIMUM; i++) {
        if (st->satellitesList[i].cn0 > 0) {
            signal++;
        }
        if (st->satellitesList[i].cn0 > best) {
            best = st->satellitesList[i].cn0;
        }
    }
    g_svReports++;
    bool more = static_cast<int>(st->satellitesNum) > g_maxSeen || signal > g_maxSignal;
    if (static_cast<int>(st->satellitesNum) > g_maxSeen) {
        g_maxSeen = st->satellitesNum;
    }
    if (signal > g_maxSignal) {
        g_maxSignal = signal;
    }
    if (more || g_svReports % 20 == 1) {
        printf("[%3ld s] satellites: %u listed, %d with signal, best C/N0 %.0f dB-Hz\n", Elapsed(),
            st->satellitesNum, signal, best);
    }
}

static void OnNmea(int64_t, const char *nmea, int length)
{
    char type[8] = "?";
    if (length > 6 && nmea[0] == '$') {
        memcpy(type, nmea + 1, 5);
        type[5] = 0;
    }
    g_nmea++;
    for (int i = 0; i < g_typeNum; i++) {
        if (!strcmp(g_types[i], type)) {
            g_typeCount[i]++;
            return;
        }
    }
    if (g_typeNum < 64) {
        strcpy(g_types[g_typeNum], type);
        g_typeCount[g_typeNum++] = 1;
    }
}

static void OnCapabilities(uint32_t caps) { printf("[%3ld s] capabilities 0x%x\n", Elapsed(), caps); }
static void OnRefInfo(int category) { printf("[%3ld s] receiver asks for reference info %d\n", Elapsed(), category); }
static void OnEphemeris() { printf("[%3ld s] receiver asks for extended ephemeris\n", Elapsed()); }
static void OnCached(const GnssLocation **, size_t n) { printf("[%3ld s] %zu cached positions\n", Elapsed(), n); }

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 60;
    const char *lib = argc > 2 ? argv[2] : "/vendor/lib64/vendorGnssAdapter.so";
    setvbuf(stdout, nullptr, _IOLBF, 0);

    void *handle = dlopen(lib, RTLD_NOW);
    if (!handle) {
        printf("dlopen %s: %s\n", lib, dlerror());
        return 1;
    }
    auto *device = static_cast<const GnssVendorDevice *>(dlsym(handle, "GnssVendorInterface"));
    if (!device || !device->getGnssInterface) {
        printf("no GnssVendorInterface in %s\n", lib);
        return 1;
    }
    const GnssVendorInterface *gnss = device->getGnssInterface();
    if (!gnss) {
        printf("getGnssInterface returned nothing\n");
        return 1;
    }

    static GnssCallbackStruct cb;
    cb.size = sizeof(cb);
    cb.gnssCallback.size = sizeof(cb.gnssCallback);
    cb.gnssCallback.locationUpdate = OnLocation;
    cb.gnssCallback.gnssWorkingStatusUpdate = OnStatus;
    cb.gnssCallback.satelliteStatusUpdate = OnSatellites;
    cb.gnssCallback.nmeaUpdate = OnNmea;
    cb.gnssCallback.capabilitiesUpdate = OnCapabilities;
    cb.gnssCallback.requestRefInfo = OnRefInfo;
    cb.gnssCallback.requestExtendedEphemeris = OnEphemeris;
    cb.gnssCacheCallback.size = sizeof(cb.gnssCacheCallback);
    cb.gnssCacheCallback.cachedLocationUpdate = OnCached;

    g_start = time(nullptr);
    int ret = gnss->enableGnss(&cb);
    printf("enableGnss -> %d\n", ret);
    if (ret != 0) {
        return 2;
    }
    ret = gnss->startGnss(static_cast<uint32_t>(GnssStartCategory::GNSS_START_CATEGORY_NORMAL));
    printf("startGnss -> %d\n", ret);
    sleep(seconds);
    ret = gnss->stopGnss(static_cast<uint32_t>(GnssStartCategory::GNSS_START_CATEGORY_NORMAL));
    printf("stopGnss -> %d\n", ret);
    gnss->disableGnss();

    printf("in %d s: %d positions, %d satellite reports (at most %d listed, %d with signal), %d NMEA sentences:",
        seconds, g_fixes, g_svReports, g_maxSeen, g_maxSignal, g_nmea);
    for (int i = 0; i < g_typeNum; i++) {
        printf(" %s x%d", g_types[i], g_typeCount[i]);
    }
    printf("\n");
    return 0;
}
