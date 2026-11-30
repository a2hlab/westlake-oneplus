/*
 * larry-btohtest: asks OpenHarmony's Bluetooth service (not the controller) what it sees, through
 * the framework's inner API (libbtframework.z.so): the same calls Settings makes.
 *
 *   larry-btohtest state                 adapter state, local address and name
 *   larry-btohtest discovery SECONDS     classic device discovery (HCI inquiry)
 *   larry-btohtest lescan SECONDS        BLE scan
 *   options: --list   also list what was found; addresses are cut to the manufacturer part
 *
 * Test tool, run from a root hdc shell (the service grants native and shell callers every
 * Bluetooth permission).  Built outside the OpenHarmony tree by build_ohtest.py.
 */
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "bluetooth_ble_central_manager.h"
#include "bluetooth_def.h"
#include "bluetooth_errorcode.h"
#include "bluetooth_host.h"

using namespace OHOS::Bluetooth;

namespace {
std::mutex g_lock;
std::condition_variable g_cond;

struct Seen {
    int reports = 0;
    int rssi = 0;
    bool named = false;
};
std::map<std::string, Seen> g_seen;
int g_reports = 0;
bool g_discoveryStarted = false;
bool g_discoveryStopped = false;
int g_scanStartResult = -1;
bool g_scanStartSeen = false;

void Note(const std::string &addr, int rssi, bool named)
{
    std::lock_guard<std::mutex> guard(g_lock);
    g_reports++;
    Seen &s = g_seen[addr];
    s.reports++;
    s.rssi = rssi;
    s.named = s.named || named;
}

/* other people's devices: only the manufacturer part of the address is ever printed */
std::string Shorten(const std::string &addr)
{
    return addr.size() >= 8 ? addr.substr(0, 8) + ":xx:xx:xx" : std::string("??");
}

void ListSeen(const char *what)
{
    std::lock_guard<std::mutex> guard(g_lock);
    for (const auto &it : g_seen) {
        printf("  %s %s rssi %d reports %d%s\n", what, Shorten(it.first).c_str(), it.second.rssi, it.second.reports,
               it.second.named ? " (has a name)" : "");
    }
}

const char *StateName(int state)
{
    switch (state) {
        case BTStateID::STATE_TURNING_ON: return "TURNING_ON";
        case BTStateID::STATE_TURN_ON: return "ON";
        case BTStateID::STATE_TURNING_OFF: return "TURNING_OFF";
        case BTStateID::STATE_TURN_OFF: return "OFF";
        default: return "?";
    }
}

class HostObserver : public BluetoothHostObserver {
public:
    void OnStateChanged(const int transport, const int status) override
    {
        printf("  [event] adapter %s state %s\n", transport == BT_TRANSPORT_BREDR ? "BR/EDR" : "LE", StateName(status));
    }
    void OnDiscoveryStateChanged(int status) override
    {
        printf("  [event] discovery state %s\n", status == DISCOVERY_STARTED ? "STARTED" :
               (status == DISCOVERYING ? "DISCOVERING" : (status == DISCOVERY_STOPED ? "STOPPED" : "?")));
        std::lock_guard<std::mutex> guard(g_lock);
        if (status == DISCOVERY_STARTED) {
            g_discoveryStarted = true;
        } else if (status == DISCOVERY_STOPED) {
            g_discoveryStopped = true;
        }
        g_cond.notify_all();
    }
    void OnDiscoveryResult(const BluetoothRemoteDevice &device, int rssi, const std::string deviceName,
                           int deviceClass) override
    {
        (void)deviceClass;
        Note(device.GetDeviceAddr(), rssi, !deviceName.empty());
    }
    void OnPairRequested(const BluetoothRemoteDevice &device) override { (void)device; }
    void OnPairConfirmed(const BluetoothRemoteDevice &device, int reqType, int number) override
    {
        (void)device;
        (void)reqType;
        (void)number;
    }
    void OnScanModeChanged(int mode) override { (void)mode; }
    void OnDeviceNameChanged(const std::string &deviceName) override { (void)deviceName; }
    void OnDeviceAddrChanged(const std::string &address) override { (void)address; }
};

class ScanCallback : public BleCentralManagerCallback {
public:
    void OnScanCallback(const BleScanResult &result) override
    {
        BleScanResult copy = result;
        Note(result.GetPeripheralDevice().GetDeviceAddr(), result.GetRssi(), !copy.GetName().empty());
    }
    void OnFoundOrLostCallback(const BleScanResult &result, uint8_t callbackType) override
    {
        (void)result;
        (void)callbackType;
    }
    void OnBleBatchScanResultsEvent(const std::vector<BleScanResult> &results) override
    {
        for (const auto &r : results) {
            OnScanCallback(r);
        }
    }
    void OnStartOrStopScanEvent(int resultCode, bool isStartScan) override
    {
        printf("  [event] scan %s, result %d\n", isStartScan ? "started" : "stopped", resultCode);
        std::lock_guard<std::mutex> guard(g_lock);
        if (isStartScan) {
            g_scanStartResult = resultCode;
            g_scanStartSeen = true;
            g_cond.notify_all();
        }
    }
};

int CmdState()
{
    BluetoothHost &host = BluetoothHost::GetDefaultHost();
    int state = host.GetBtState();
    printf("adapter state: %s (classic %s, BLE %s)\n", StateName(state), host.IsBrEnabled() ? "enabled" : "disabled",
           host.IsBleEnabled() ? "enabled" : "disabled");
    std::string addr;
    int rc = host.GetLocalAddress(addr);
    printf("local address: %s (GetLocalAddress returned %d)\n", addr.c_str(), rc);
    std::string name;
    rc = host.GetLocalName(name);
    printf("local name: \"%s\" (GetLocalName returned %d)\n", name.c_str(), rc);
    return state == BTStateID::STATE_TURN_ON ? 0 : 1;
}

int CmdDiscovery(int seconds, bool list)
{
    BluetoothHost &host = BluetoothHost::GetDefaultHost();
    auto observer = std::make_shared<HostObserver>();
    host.RegisterObserver(observer);
    /* the registration reaches the service asynchronously: without this pause the STARTED event
     * is sent before the service knows the observer */
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    auto begin = std::chrono::steady_clock::now();
    int rc = host.StartBtDiscovery();
    printf("StartBtDiscovery returned %d\n", rc);
    if (rc != BT_NO_ERROR) {
        host.DeregisterObserver(observer);
        return 1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    bool discovering = false;
    rc = host.IsBtDiscovering(discovering, BT_TRANSPORT_BREDR);
    printf("IsBtDiscovering after 0.5 s: %s (returned %d)\n", discovering ? "yes" : "no", rc);
    bool stopped;
    {
        std::unique_lock<std::mutex> guard(g_lock);
        g_cond.wait_for(guard, std::chrono::seconds(seconds), [] { return g_discoveryStopped; });
        stopped = g_discoveryStopped;
    }
    if (!stopped) {
        rc = host.CancelBtDiscovery();
        printf("CancelBtDiscovery returned %d\n", rc);
        std::unique_lock<std::mutex> guard(g_lock);
        g_cond.wait_for(guard, std::chrono::seconds(5), [] { return g_discoveryStopped; });
    }
    double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    host.DeregisterObserver(observer);
    printf("classic discovery: started %s, stopped %s after %.1f s, %d results, %zu different devices\n",
           g_discoveryStarted ? "yes" : "NO", g_discoveryStopped ? "yes" : "NO", took, g_reports, g_seen.size());
    if (list) {
        ListSeen("classic");
    }
    return g_discoveryStarted && g_discoveryStopped ? 0 : 1;
}

int CmdLeScan(int seconds, bool list)
{
    auto callback = std::make_shared<ScanCallback>();
    BleCentralManager manager(callback);
    BleScanSettings settings;
    settings.SetScanMode(SCAN_MODE_LOW_LATENCY);
    std::vector<BleScanFilter> filters;
    int rc = manager.StartScan(settings, filters);
    printf("BleCentralManager::StartScan returned %d\n", rc);
    if (rc != BT_NO_ERROR) {
        return 1;
    }
    {
        std::unique_lock<std::mutex> guard(g_lock);
        g_cond.wait_for(guard, std::chrono::seconds(3), [] { return g_scanStartSeen; });
    }
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    rc = manager.StopScan();
    printf("BleCentralManager::StopScan returned %d\n", rc);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    printf("BLE scan (%d s): %d scan results, %zu different addresses\n", seconds, g_reports, g_seen.size());
    if (list) {
        ListSeen("le");
    }
    return g_reports > 0 ? 0 : 1;
}
}  // namespace

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    bool list = false;
    std::vector<std::string> args;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--list") == 0) {
            list = true;
        } else {
            args.emplace_back(argv[i]);
        }
    }
    if (args.size() == 1 && args[0] == "state") {
        return CmdState();
    }
    if (args.size() == 2 && args[0] == "discovery") {
        return CmdDiscovery(atoi(args[1].c_str()), list);
    }
    if (args.size() == 2 && args[0] == "lescan") {
        return CmdLeScan(atoi(args[1].c_str()), list);
    }
    fprintf(stderr, "usage: %s state | discovery SECONDS | lescan SECONDS  [--list]\n", argv[0]);
    return 2;
}
