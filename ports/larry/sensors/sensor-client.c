// SPDX-License-Identifier: BSD-3-Clause
/*
 * sensor-client: read sensors through OpenHarmony's sensor service, the way an
 * application does (public NDK interface, libohsensor.so).  Test tool.
 *
 *   sensor-client                    list the sensors the service offers
 *   sensor-client SECONDS TYPE[:MS]...   subscribe to these sensor types (numbers as in
 *                                    the list; MS is the sampling interval, default 200)
 *                                    and print the first events and how many came
 *                                    (every event when the environment has ALL=1)
 *
 * Some types need a permission that the shell does not have (accelerometer, gyroscope,
 * pedometer); run it under a service's access token for those (../misc as-token).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sensors/oh_sensor.h>

#define MAX_TYPES 16
static int g_types[MAX_TYPES], g_count[MAX_TYPES], g_n;
static char g_last[MAX_TYPES][160];
static int g_all;

static void on_event(Sensor_Event *event)
{
    Sensor_Type type = 0;
    float *data = NULL;
    uint32_t len = 0;
    int64_t ts = 0;
    char text[160];
    int n = 0;

    OH_SensorEvent_GetType(event, &type);
    OH_SensorEvent_GetData(event, &data, &len);
    OH_SensorEvent_GetTimestamp(event, &ts);
    text[0] = 0;
    for (uint32_t i = 0; data && i < len && i < 8 && n < 140; i++)
        n += snprintf(text + n, sizeof(text) - n, " %.4f", data[i]);
    for (int i = 0; i < g_n; i++) {
        if (g_types[i] != (int)type)
            continue;
        if (++g_count[i] <= 3 || g_all)
            printf("  type %3d  t=%lld ms %s\n", (int)type, (long long)(ts / 1000000), text);
        strcpy(g_last[i], text);
    }
}

int main(int argc, char **argv)
{
    g_all = getenv("ALL") != NULL;
    setvbuf(stdout, NULL, _IOLBF, 0);
    uint32_t count = 0;
    Sensor_Info **infos;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (OH_Sensor_GetInfos(NULL, &count) != SENSOR_SUCCESS) {
        printf("the sensor service gave no sensor count\n");
        return 1;
    }
    infos = OH_Sensor_CreateInfos(count);
    if (!infos || OH_Sensor_GetInfos(infos, &count) != SENSOR_SUCCESS) {
        printf("the sensor service gave no sensor list\n");
        return 1;
    }
    printf("%u sensors\n", count);
    for (uint32_t i = 0; i < count; i++) {
        char name[128] = "", vendor[128] = "";
        uint32_t len = sizeof(name);
        Sensor_Type type = 0;
        float resolution = 0;
        int64_t lo = 0, hi = 0;

        OH_SensorInfo_GetName(infos[i], name, &len);
        len = sizeof(vendor);
        OH_SensorInfo_GetVendorName(infos[i], vendor, &len);
        OH_SensorInfo_GetType(infos[i], &type);
        OH_SensorInfo_GetResolution(infos[i], &resolution);
        OH_SensorInfo_GetMinSamplingInterval(infos[i], &lo);
        OH_SensorInfo_GetMaxSamplingInterval(infos[i], &hi);
        printf("  type %3d  %-40s %-30s resolution %.4g, interval %lld..%lld ms\n", (int)type, name, vendor,
               resolution, (long long)(lo / 1000000), (long long)(hi / 1000000));
    }
    if (argc < 3)
        return 0;

    Sensor_Subscriber *subscriber = OH_Sensor_CreateSubscriber();
    OH_SensorSubscriber_SetCallback(subscriber, on_event);
    Sensor_SubscriptionId *ids[MAX_TYPES];
    Sensor_SubscriptionAttribute *attrs[MAX_TYPES];
    for (int i = 2; i < argc && g_n < MAX_TYPES; i++) {
        const char *colon = strchr(argv[i], ':');
        int k = g_n++;
        int ret;

        g_types[k] = atoi(argv[i]);
        ids[k] = OH_Sensor_CreateSubscriptionId();
        attrs[k] = OH_Sensor_CreateSubscriptionAttribute();
        OH_SensorSubscriptionId_SetType(ids[k], (Sensor_Type)g_types[k]);
        OH_SensorSubscriptionAttribute_SetSamplingInterval(attrs[k], (colon ? atoll(colon + 1) : 200) * 1000000);
        ret = OH_Sensor_Subscribe(ids[k], attrs[k], subscriber);
        if (ret != SENSOR_SUCCESS)
            printf("type %d: subscribing failed, error %d\n", g_types[k], ret);
    }
    sleep(atoi(argv[1]));
    for (int k = 0; k < g_n; k++)
        OH_Sensor_Unsubscribe(ids[k], subscriber);
    printf("in %d s:\n", atoi(argv[1]));
    for (int k = 0; k < g_n; k++)
        printf("  type %3d  %5d events; last:%s\n", g_types[k], g_count[k], g_last[k]);
    return 0;
}
